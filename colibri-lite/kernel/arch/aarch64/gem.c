/* Colibri Lite -- the Raspberry Pi 5's network socket (Ethernet cable).

   It sits in RP1 like USB (rp1.c finds RP1): a Cadence "GEM" network controller
   at RP1 + 0x100000, joined to a Broadcom BCM54213PE PHY (the chip that drives
   the cable) over RGMII; the PHY is reached through the GEM's MDIO lines.
   Register layout and order of steps: Linux drivers/net/ethernet/cadence/macb.h
   and macb_main.c. Polled like USB: no interrupts.

   Memory: descriptor rings and buffers come from dma_alloc (RP1 does not see
   our caches); every address the GEM is told is a BUS() address (+64 GB).
   With 64-bit descriptors each one is 16 bytes: address low, control/status,
   address high, unused. */
#include "kernel.h"

#define GEM_NCR      0x000                  /* bit 2 receive, 3 transmit, 4 MDIO on, 9 start sending */
#define GEM_NCFGR    0x004                  /* speed, duplex, bus width, MDIO clock */
#define GEM_NSR      0x008                  /* bit 2: MDIO idle */
#define GEM_USRIO    0x00C                  /* bit 0: RGMII */
#define GEM_DMACFG   0x010
#define GEM_TSR      0x014
#define GEM_RBQP     0x018
#define GEM_TBQP     0x01C
#define GEM_RSR      0x020
#define GEM_IDR      0x02C
#define GEM_MAN      0x034
#define GEM_SA1B     0x088
#define GEM_SA1T     0x08C
#define GEM_MID      0x0FC
#define GEM_DCFG1    0x280
#define GEM_DCFG6    0x294                  /* bits 1..15: which extra queues exist */
#define GEM_TBQP_Q(q) (0x440 + ((q) - 1) * 4)
#define GEM_RBQP_Q(q) (0x480 + ((q) - 1) * 4)
#define GEM_TBQPH    0x4C8
#define GEM_RBQPH    0x4D4

#define RX_N   32
#define TX_N   16
#define BUF    2048

typedef struct { volatile u32 addr, ctrl, addr_hi, pad; } Desc;

static u64 g;                               /* the GEM's registers */
static Desc *rx, *tx, *dummy;
static u8 *rx_buf, *tx_buf;
static int rx_next, tx_next;
static int phy_addr = 1;
static u32 speed_set;                       /* NCFGR bits for the link we set up last */

#define R(o)    mmio_read32(g + (o))
#define W(o, v) mmio_write32(g + (o), (v))
#define BUS(p)  ((u64)(p) + dma_bus_offset)

/* --- the PHY, over MDIO (clause 22) ------------------------------------------ */
static int mdio_wait(void) {
    for (int i = 0; i < 100000; i++) if (R(GEM_NSR) & 4) return 1;
    return 0;
}
static int mdio_read(int reg) {
    if (!mdio_wait()) return -1;
    W(GEM_MAN, 0x40000000u | 0x20000000u | (u32)phy_addr << 23 | (u32)reg << 18 | 0x20000u);
    if (!mdio_wait()) return -1;
    return (int)(R(GEM_MAN) & 0xFFFF);
}
static void mdio_write(int reg, u16 v) {
    if (!mdio_wait()) return;
    W(GEM_MAN, 0x40000000u | 0x10000000u | (u32)phy_addr << 23 | (u32)reg << 18 | 0x20000u | v);
    mdio_wait();
}

/* the PHY's reset line: RP1 GPIO 32, low = reset (phy-reset-gpios). Linux pinctrl-rp1.c:
   bank 1 (GPIO 28..33) at gpio +0x4000, rio +0x4000, pads +0x4004. */
static void phy_reset(u64 rp1) {
    u64 ctrl = rp1 + 0xD0000 + 0x4000 + 4 * 8 + 4, pad = rp1 + 0xF0000 + 0x4004 + 4 * 4;
    u64 rio = rp1 + 0xE0000 + 0x4000;
    mmio_write32(pad, (mmio_read32(pad) & ~0x80u) | 0x40);      /* output allowed, input on */
    mmio_write32(ctrl, (mmio_read32(ctrl) & ~0x1Fu) | 5);       /* function: plain GPIO (SYS_RIO) */
    mmio_write32(rio + 0x2000 + 0x04, 1u << 4);                 /* drive it */
    mmio_write32(rio + 0x3000 + 0x00, 1u << 4);                 /* low: reset */
    delay_ms(5);
    mmio_write32(rio + 0x2000 + 0x00, 1u << 4);                 /* high: run */
    delay_ms(50);
}

/* --- the link: what did the PHY agree with the other end? ------------------ */
static int gem_link(void) {
    int bmsr, ctrl1000, stat1000, adv, lpa;
    u32 cfg;
    mdio_read(1);                                               /* the link bit latches low: read twice */
    bmsr = mdio_read(1);
    if (bmsr < 0 || !(bmsr & 4) || !(bmsr & 0x20)) return 0;
    ctrl1000 = mdio_read(9); stat1000 = mdio_read(10);
    adv = mdio_read(4); lpa = mdio_read(5);
    cfg = R(GEM_NCFGR) & ~(1u | 2u | 0x400u);
    if ((ctrl1000 & 0x200) && (stat1000 & 0x800)) cfg |= 0x400 | 2;      /* 1000 full */
    else if ((adv & lpa) & 0x100) cfg |= 1 | 2;                          /* 100 full */
    else if ((adv & lpa) & 0x80) cfg |= 1;                               /* 100 half */
    else if ((adv & lpa) & 0x40) cfg |= 2;                               /* 10 full */
    if (cfg != R(GEM_NCFGR) || !speed_set) {
        W(GEM_NCFGR, cfg);
        speed_set = cfg | 0x80000000u;
        klog("Ethernet: link up, %s, %s duplex", cfg & 0x400 ? "1000 Mbit/s" : cfg & 1 ? "100 Mbit/s" : "10 Mbit/s",
             cfg & 2 ? "full" : "half");
    }
    return 1;
}

/* --- sending and receiving ---------------------------------------------------- */
static int gem_send(const void *frame, int len) {
    Desc *d = &tx[tx_next];
    if (len > BUF || len < 14) return 0;
    if (!(d->ctrl & 0x80000000u)) return 0;                     /* still ours to send: the ring is full */
    memcpy(tx_buf + tx_next * BUF, frame, (u64)len);
    arch_mb();
    d->ctrl = (u32)len | 0x8000u | (tx_next == TX_N - 1 ? 0x40000000u : 0);   /* last part; wrap */
    arch_mb();
    W(GEM_NCR, R(GEM_NCR) | 0x200);                             /* start sending */
    tx_next = (tx_next + 1) % TX_N;
    return 1;
}

static int gem_recv(u8 *out) {
    Desc *d = &rx[rx_next];
    int len;
    if (!(d->addr & 1)) return 0;                               /* nothing new */
    arch_mb();
    len = (int)(d->ctrl & 0x1FFF);
    if ((d->ctrl & 0xC000) != 0xC000 || len > BUF) len = 0;     /* one frame in one buffer, or drop it */
    if (len) memcpy(out, rx_buf + rx_next * BUF, (u64)len);
    d->ctrl = 0;
    arch_mb();
    d->addr &= ~1u;                                             /* the GEM's again */
    rx_next = (rx_next + 1) % RX_N;
    if (R(GEM_RSR)) W(GEM_RSR, R(GEM_RSR));                     /* clear "no buffer" / overrun */
    return len;
}

/* --- start ----------------------------------------------------------------------- */
void gem_start(int node, u64 base, u64 rp1) {
    u32 id, dbw, queues, ncfgr;
    int len, phy_id1, phy_id2;
    const u8 *m;
    u8 mac[6];
    g = base;
    id = R(GEM_MID);
    if (!id || id == 0xFFFFFFFF || id == 0xDEADDEAD) { klog("Ethernet: no answer from the GEM at %p (%08x)", base, id); return; }

    W(GEM_NCR, 0);                                              /* everything off */
    W(GEM_IDR, 0xFFFFFFFF);                                     /* no interrupts: we poll */
    W(GEM_TSR, 0xFFFFFFFF); W(GEM_RSR, 0xFFFFFFFF);

    /* MDIO on: the slowest clock divider (/224) is safe for any bus clock */
    dbw = (R(GEM_DCFG1) >> 25) & 7;                             /* bus width: 1 = 32, 2 = 64, 4 = 128 bits */
    ncfgr = 7u << 18 | (dbw >= 4 ? 2u : dbw >= 2 ? 1u : 0u) << 21;
    ncfgr |= 0x100 | 0x20000;                                   /* 1536-byte frames; drop the checksum (FCS) */
    W(GEM_NCFGR, ncfgr);
    W(GEM_USRIO, 1);                                            /* RGMII */
    W(GEM_NCR, 0x10);                                           /* MDIO on */

    phy_id1 = mdio_read(2); phy_id2 = mdio_read(3);
    if (phy_id1 <= 0 || phy_id1 == 0xFFFF) {                    /* the PHY sleeps in reset: wake it */
        phy_reset(rp1);
        phy_id1 = mdio_read(2); phy_id2 = mdio_read(3);
    }
    klog("Ethernet: GEM %08x, PHY %04x:%04x at %d", id, phy_id1 & 0xFFFF, phy_id2 & 0xFFFF, phy_addr);
    if (phy_id1 <= 0 || phy_id1 == 0xFFFF) { klog("Ethernet: the PHY does not answer"); return; }
    mdio_write(9, 0x300);                                       /* offer 1000 Mbit/s full and half */
    mdio_write(4, 0x1E1);                                       /* offer 10/100, half and full */
    mdio_write(0, 0x1200);                                      /* negotiate (again) */

    /* rings and buffers */
    rx = dma_alloc(1); tx = dma_alloc(1); dummy = dma_alloc(1);
    rx_buf = dma_alloc(RX_N * BUF / PAGE_SIZE); tx_buf = dma_alloc(TX_N * BUF / PAGE_SIZE);
    if (!rx || !tx || !dummy || !rx_buf || !tx_buf) { klog("Ethernet: no device memory"); return; }
    for (int i = 0; i < RX_N; i++) {
        u64 a = BUS(rx_buf + i * BUF);
        rx[i].addr = (u32)a | (i == RX_N - 1 ? 2u : 0);         /* bit 1: wrap */
        rx[i].addr_hi = (u32)(a >> 32);
        rx[i].ctrl = 0;
    }
    for (int i = 0; i < TX_N; i++) {
        u64 a = BUS(tx_buf + i * BUF);
        tx[i].addr = (u32)a;
        tx[i].addr_hi = (u32)(a >> 32);
        tx[i].ctrl = 0x80000000u | (i == TX_N - 1 ? 0x40000000u : 0);   /* ours (used), wrap */
    }
    dummy[0].addr = 3; dummy[0].ctrl = 0xC0000000u;             /* for queues we do not use: nothing to do */
    arch_mb();
    W(GEM_DMACFG, 0x40000000u | (BUF / 64) << 16 | 3u << 8 | 1u << 10 | 0x10);   /* 64-bit, 2 KB buffers, full packet memory, burst 16 */
    W(GEM_RBQPH, (u32)(BUS(rx) >> 32)); W(GEM_TBQPH, (u32)(BUS(tx) >> 32));
    W(GEM_RBQP, (u32)BUS(rx)); W(GEM_TBQP, (u32)BUS(tx));
    queues = R(GEM_DCFG6) & 0xFFFE;
    for (int q = 1; q < 16; q++)
        if (queues & (1u << q)) { W(GEM_RBQP_Q(q), (u32)BUS(dummy)); W(GEM_TBQP_Q(q), (u32)BUS(dummy)); }

    /* our address: the firmware writes the Pi's MAC into the device tree */
    m = fdt_prop(node, "local-mac-address", &len);
    if (m && len == 6 && (m[0] | m[1] | m[2] | m[3] | m[4] | m[5])) memcpy(mac, m, 6);
    else { random_bytes(mac, 6); mac[0] = (u8)((mac[0] & 0xFE) | 0x02); }   /* local, not multicast */
    W(GEM_SA1B, (u32)mac[0] | (u32)mac[1] << 8 | (u32)mac[2] << 16 | (u32)mac[3] << 24);
    W(GEM_SA1T, (u32)mac[4] | (u32)mac[5] << 8);

    W(GEM_NCR, 0x10 | 4 | 8);                                   /* MDIO, receive, transmit */
    net_add_cable("Raspberry Pi 5 Ethernet (RP1)", mac, gem_send, gem_recv, gem_link);
}
