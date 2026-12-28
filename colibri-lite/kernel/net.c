/* Colibri Lite -- network: card drivers and a small TCP/IP stack (IPv4).

   No interrupts: the card is asked ("polled"). net_service() runs from the
   desktop loop and while a program waits for the network.

   Parts, bottom to top:
     card driver    Intel e1000 / e1000e family, Realtek RTL8111/8168/8125
     Ethernet + ARP who has which IP address in the local network
     IPv4 + ICMP    packets to other computers, ping
     UDP: DHCP, DNS get an address from the router, turn names into addresses
     TCP            reliable connections (web pages, ...)                     */
#include "kernel.h"

#define ETH_MTU   1500
#define FRAME_MAX 1536

static u16 get16(const u8 *p) { return (u16)(p[0] << 8 | p[1]); }
static u32 get32(const u8 *p) { return (u32)p[0] << 24 | (u32)p[1] << 16 | (u32)p[2] << 8 | p[3]; }
static void put16(u8 *p, u16 v) { p[0] = (u8)(v >> 8); p[1] = (u8)v; }
static void put32(u8 *p, u32 v) { p[0] = (u8)(v >> 24); p[1] = (u8)(v >> 16); p[2] = (u8)(v >> 8); p[3] = (u8)v; }

/* ========================================================================
   Card drivers
   ======================================================================== */
typedef struct {
    char name[42];
    u8 mac[6];
    int (*send)(const void *frame, int len);
    int (*recv)(u8 *out);                   /* one frame (length) or 0 */
    int (*link)(void);                      /* cable in and connected? */
} Nic;
static Nic nic;
static int have_nic;
static int nic_is_wifi;                     /* the card in use is the WiFi (net_use_wifi) */
static u64 rx_count, tx_count;

static u64 pci_bar(int bus, int dev, int fn, int idx) {
    u32 lo = pci_read(bus, dev, fn, 0x10 + idx * 4);
    u64 a;
    if (lo & 1) return 0;                               /* I/O port BAR: not used */
    a = lo & ~0xFull;
    if ((lo & 6) == 4) a |= (u64)pci_read(bus, dev, fn, 0x14 + idx * 4) << 32;
    return a;
}

#define R32(base, off) (*(volatile u32 *)((base) + (off)))
#define R16(base, off) (*(volatile u16 *)((base) + (off)))
#define R8(base, off)  (*(volatile u8 *)((base) + (off)))

/* --- Intel e1000 / e1000e (82540, 82545, 82574, I217/I218/I219) ------------ */
#define E_RING 64
typedef struct { u64 addr; u16 len, csum; u8 status, errors; u16 special; } ERxDesc;
typedef struct { u64 addr; u16 len; u8 cso, cmd, status, css; u16 special; } ETxDesc;
static u64 e_base;
static ERxDesc *e_rx;
static ETxDesc *e_tx;
static u8 *e_rxbuf, *e_txbuf;
static int e_rx_next, e_tx_next;

static int e1000_send(const void *frame, int len) {
    ETxDesc *d = &e_tx[e_tx_next];
    if (d->cmd && !(d->status & 1)) return 0;          /* ring full */
    memcpy(e_txbuf + e_tx_next * 2048, frame, len);
    d->len = (u16)len;
    d->status = 0;
    d->cmd = 1 | 2 | 8;                                /* end of packet, add CRC, report */
    e_tx_next = (e_tx_next + 1) % E_RING;
    arch_wmb();
    R32(e_base, 0x3818) = e_tx_next;                   /* TDT */
    return 1;
}
static int e1000_recv(u8 *out) {
    ERxDesc *d = &e_rx[e_rx_next];
    int len;
    if (!(d->status & 1)) return 0;                    /* nothing new */
    len = d->len;
    if (!(d->status & 2) || d->errors || len > FRAME_MAX) len = -1;   /* broken or split: skip */
    else memcpy(out, e_rxbuf + e_rx_next * 2048, len);
    d->status = 0;
    R32(e_base, 0x2818) = e_rx_next;                   /* RDT: give it back */
    e_rx_next = (e_rx_next + 1) % E_RING;
    return len < 0 ? -1 : len;
}
static int e1000_link(void) { return (R32(e_base, 0x0008) & 2) != 0; }

static int e1000_start(int bus, int dev, int fn, u32 did) {
    u32 ral, rah;
    int i;
    e_base = pci_bar(bus, dev, fn, 0);
    if (!e_base) return 0;
    map_range(e_base, 0x20000, 2);
    pci_write(bus, dev, fn, 4, pci_read(bus, dev, fn, 4) | 6 | (1 << 10));   /* memory + bus master, no INTx */
    R32(e_base, 0x00D8) = 0xFFFFFFFF;                  /* IMC: no interrupts */
    R32(e_base, 0x0000) |= 1u << 26;                   /* CTRL.RST */
    for (i = 0; i < 100 && (R32(e_base, 0x0000) & (1u << 26)); i++) delay_ms(1);
    delay_ms(10);
    R32(e_base, 0x00D8) = 0xFFFFFFFF;
    R32(e_base, 0x0000) = (R32(e_base, 0x0000) | (1 << 6) | (1 << 5)) & ~((1u << 31) | (1 << 3));  /* link up, auto speed */
    ral = R32(e_base, 0x5400); rah = R32(e_base, 0x5404);
    if (!ral && !(rah & 0xFFFF)) {                     /* firmware left no address: read the EEPROM */
        for (i = 0; i < 3; i++) {
            u32 v = 0;
            int w;
            R32(e_base, 0x0014) = 1 | ((u32)i << 8);
            for (w = 0; w < 100000 && !((v = R32(e_base, 0x0014)) & 0x10); w++) arch_relax();
            nic.mac[i * 2] = (u8)(v >> 16); nic.mac[i * 2 + 1] = (u8)(v >> 24);
        }
        R32(e_base, 0x5400) = nic.mac[0] | nic.mac[1] << 8 | nic.mac[2] << 16 | (u32)nic.mac[3] << 24;
        R32(e_base, 0x5404) = nic.mac[4] | nic.mac[5] << 8 | (1u << 31);
    } else {
        for (i = 0; i < 4; i++) nic.mac[i] = (u8)(ral >> (i * 8));
        nic.mac[4] = (u8)rah; nic.mac[5] = (u8)(rah >> 8);
    }
    for (i = 0; i < 128; i++) R32(e_base, 0x5200 + i * 4) = 0;   /* multicast table */

    e_rx = (ERxDesc *)pages_alloc(1); memset(e_rx, 0, 4096);
    e_tx = (ETxDesc *)pages_alloc(1); memset(e_tx, 0, 4096);
    e_rxbuf = (u8 *)pages_alloc(E_RING * 2048 / 4096);
    e_txbuf = (u8 *)pages_alloc(E_RING * 2048 / 4096);
    for (i = 0; i < E_RING; i++) { e_rx[i].addr = (u64)(e_rxbuf + i * 2048); e_tx[i].addr = (u64)(e_txbuf + i * 2048); }
    R32(e_base, 0x2800) = (u32)(u64)e_rx; R32(e_base, 0x2804) = (u32)((u64)e_rx >> 32);
    R32(e_base, 0x2808) = E_RING * 16;
    R32(e_base, 0x2810) = 0; R32(e_base, 0x2818) = E_RING - 1;
    R32(e_base, 0x0100) = (1 << 1) | (1 << 15) | (1 << 26);     /* RCTL: on, broadcast, strip CRC, 2 KB */
    R32(e_base, 0x3800) = (u32)(u64)e_tx; R32(e_base, 0x3804) = (u32)((u64)e_tx >> 32);
    R32(e_base, 0x3808) = E_RING * 16;
    R32(e_base, 0x3810) = 0; R32(e_base, 0x3818) = 0;
    R32(e_base, 0x0410) = 0x0060200A;                           /* TIPG */
    R32(e_base, 0x0400) = (1 << 1) | (1 << 3) | (0x0F << 4) | (0x40 << 12);   /* TCTL: on, pad */
    e_rx_next = e_tx_next = 0;
    format(nic.name, sizeof(nic.name), "Intel Ethernet (%04x)", did);
    nic.send = e1000_send; nic.recv = e1000_recv; nic.link = e1000_link;
    return 1;
}

static int e1000_supported(u32 did) {
    static const u16 ids[] = {
        0x100E, 0x100F, 0x1004, 0x100C, 0x1015, 0x1019, 0x101E, 0x1026, 0x1075, 0x1076, 0x107C,  /* 8254x */
        0x10D3, 0x10F6, 0x150C,                                          /* 82574 / 82583 */
        0x153A, 0x153B, 0x155A, 0x1559, 0x15A0, 0x15A1, 0x15A2, 0x15A3,  /* I217 / I218 */
        0x156F, 0x1570, 0x15B7, 0x15B8, 0x15B9, 0x15BB, 0x15BC, 0x15BD, 0x15BE,   /* I219 */
        0x15D6, 0x15D7, 0x15D8, 0x15E3, 0x15F9, 0x15FA, 0x15FB, 0x15FC, 0x0D4C, 0x0D4D, 0x0D4E,
        0x0D4F, 0x0D53, 0x0D55, 0x1A1C, 0x1A1D, 0x1A1E, 0x1A1F, 0x0DC5, 0x0DC6, 0x0DC7, 0x0DC8,
        0x550A, 0x550B, 0x550C, 0x550D, 0x550E, 0x550F, 0x5510, 0x5511, 0 };
    for (int i = 0; ids[i]; i++) if (ids[i] == did) return 1;
    return 0;
}

/* --- Realtek RTL8111 / 8168 / 8125 (most mainboards) ---------------------- */
#define RT_RING 64
typedef struct { u32 opts1, opts2; u64 addr; } RtDesc;
static u64 rt_base;
static RtDesc *rt_rx, *rt_tx;
static u8 *rt_rxbuf, *rt_txbuf;
static int rt_rx_next, rt_tx_next, rt_8125;

static int rtl_send(const void *frame, int len) {
    RtDesc *d = &rt_tx[rt_tx_next];
    if (d->opts1 & (1u << 31)) return 0;               /* still the card's */
    if (len < 60) { memset(rt_txbuf + rt_tx_next * 2048 + len, 0, 60 - len); }
    memcpy(rt_txbuf + rt_tx_next * 2048, frame, len);
    if (len < 60) len = 60;
    d->opts2 = 0;
    arch_wmb();
    d->opts1 = (1u << 31) | (1u << 29) | (1u << 28) | (rt_tx_next == RT_RING - 1 ? 1u << 30 : 0) | (u32)len;
    rt_tx_next = (rt_tx_next + 1) % RT_RING;
    arch_wmb();
    if (rt_8125) R16(rt_base, 0x90) = 1;               /* TxPoll (8125) */
    else R8(rt_base, 0x38) = 0x40;                     /* TxPoll: normal queue */
    return 1;
}
static int rtl_recv(u8 *out) {
    RtDesc *d = &rt_rx[rt_rx_next];
    u32 o = d->opts1;
    int len;
    if (o & (1u << 31)) return 0;                      /* card still owns it */
    len = (int)(o & 0x3FFF) - 4;                       /* without the CRC */
    if ((o & (3u << 28)) != (3u << 28) || (o & (1u << 21)) || len <= 0 || len > FRAME_MAX) len = -1;
    else memcpy(out, rt_rxbuf + rt_rx_next * 2048, len);
    d->opts2 = 0;
    arch_wmb();
    d->opts1 = (1u << 31) | (rt_rx_next == RT_RING - 1 ? 1u << 30 : 0) | 2048;
    rt_rx_next = (rt_rx_next + 1) % RT_RING;
    return len;
}
static int rtl_link(void) { return (R8(rt_base, 0x6C) & 2) != 0; }

static int rtl_start(int bus, int dev, int fn, u32 did) {
    int i;
    u32 ver;
    rt_base = pci_bar(bus, dev, fn, 2);                /* 8168/8125: registers in BAR 2 */
    if (!rt_base) rt_base = pci_bar(bus, dev, fn, 1);
    if (!rt_base) return 0;
    map_range(rt_base, 0x10000, 2);
    pci_write(bus, dev, fn, 4, pci_read(bus, dev, fn, 4) | 6 | (1 << 10));
    rt_8125 = did == 0x8125 || did == 0x8126 || did == 0x3000 || did == 0x5000;
    ver = R32(rt_base, 0x40) & 0x7CF00000;             /* chip version bits of TxConfig */
    if (rt_8125) R32(rt_base, 0x38) = 0; else R16(rt_base, 0x3C) = 0;   /* no interrupts */
    R8(rt_base, 0x37) = 0x10;                          /* reset */
    for (i = 0; i < 100 && (R8(rt_base, 0x37) & 0x10); i++) delay_ms(1);
    for (i = 0; i < 6; i++) nic.mac[i] = R8(rt_base, i);
    R8(rt_base, 0x50) = 0xC0;                          /* unlock config registers */
    rt_rx = (RtDesc *)pages_alloc(1); memset(rt_rx, 0, 4096);
    rt_tx = (RtDesc *)pages_alloc(1); memset(rt_tx, 0, 4096);
    rt_rxbuf = (u8 *)pages_alloc(RT_RING * 2048 / 4096);
    rt_txbuf = (u8 *)pages_alloc(RT_RING * 2048 / 4096);
    for (i = 0; i < RT_RING; i++) {
        rt_rx[i].addr = (u64)(rt_rxbuf + i * 2048);
        rt_rx[i].opts1 = (1u << 31) | (i == RT_RING - 1 ? 1u << 30 : 0) | 2048;
        rt_tx[i].addr = (u64)(rt_txbuf + i * 2048);
    }
    R16(rt_base, 0xDA) = 2048;                         /* biggest packet we take */
    R8(rt_base, 0xEC) = 0x3F;                          /* biggest packet we send (x128) */
    R16(rt_base, 0xE0) = (R16(rt_base, 0xE0) & ~0x0060) | 0x0008;   /* C+ mode: PCI DAC... keep it simple */
    R32(rt_base, 0x20) = (u32)(u64)rt_tx; R32(rt_base, 0x24) = (u32)((u64)rt_tx >> 32);
    R32(rt_base, 0xE4) = (u32)(u64)rt_rx; R32(rt_base, 0xE8) = (u32)((u64)rt_rx >> 32);
    R8(rt_base, 0x37) = 0x0C;                          /* receive + send on */
    R32(rt_base, 0x40) = (7u << 8) | (3u << 24);       /* TxConfig: DMA burst, gap */
    if (rt_8125) R32(rt_base, 0x44) = (8u << 27) | (7u << 8) | 0x0E;           /* RxConfig 8125 */
    else R32(rt_base, 0x44) = (1u << 15) | (1u << 14) | (7u << 8) | (1u << 11) | 0x0E;
    R32(rt_base, 0x08) = 0xFFFFFFFF; R32(rt_base, 0x0C) = 0xFFFFFFFF;   /* all multicast (harmless) */
    R8(rt_base, 0x50) = 0x00;                          /* lock again */
    rt_rx_next = rt_tx_next = 0;
    format(nic.name, sizeof(nic.name), "Realtek RTL%04x", did == 0x8168 ? 0x8111 : did);
    nic.send = rtl_send; nic.recv = rtl_recv; nic.link = rtl_link;
    klog("Net: Realtek chip version %08x", ver);
    return 1;
}
static int rtl_supported(u32 did) {
    return did == 0x8168 || did == 0x8161 || did == 0x8169 || did == 0x8125 || did == 0x8126 ||
           did == 0x3000 || did == 0x5000 || did == 0x2502 || did == 0x2600;
}

/* ========================================================================
   The stack
   ======================================================================== */
enum { NET_NONE, NET_NOLINK, NET_DHCP, NET_UP };
static int net_state;
static u32 my_ip, my_mask, my_gw, my_dns;
static u64 dbg_dns_out, dbg_dns_in, dbg_ip_in, dbg_ip_mine, dbg_arp_in, dbg_icmp_in, dbg_tcp_in;
static u8 frame_in[FRAME_MAX + 64];
static u8 frame_out[FRAME_MAX + 64];
static const u8 BCAST[6] = { 255, 255, 255, 255, 255, 255 };
static u8 ip_ttl = 64;                      /* for the next packet only (traceroute) */

/* --- Settings and the firewall (netd sets them from /system/net.conf) ------- */
static CNetConf conf = { C_ZONE_LOCAL, C_ZONE_OUTSIDE, C_ZONE_OUTSIDE, 1, 0, 0, 1, 0, 0, 0, 0, 0 };
#define FW_RULES 64
static CFwRule fw_rules[FW_RULES];
static int fw_count;
static CFwEvent fw_log[64];
static int fw_log_next;
static u64 fw_blocked, fw_logged_at;

static int on_tun;                          /* the connection goes over the mobile network (see below) */
static int fw_zone(void) { return on_tun ? conf.zone_lte : nic_is_wifi ? conf.zone_wifi : conf.zone_cable; }
static int fw_stealth(void) { return fw_zone() == C_ZONE_OUTSIDE ? conf.stealth_outside : conf.stealth_local; }
/* new traffic from src: 1 = let it in */
static int fw_allows(u32 src, int proto, int port) {
    int z = fw_zone();
    for (int i = 0; i < fw_count; i++) {
        CFwRule *r = &fw_rules[i];
        if (r->zone != C_ZONE_BOTH && r->zone != z) continue;
        if (r->proto && r->proto != proto) continue;
        if (r->mask && (src & r->mask) != (r->ip & r->mask)) continue;
        if (r->port_hi && (port < r->port_lo || port > r->port_hi)) continue;
        return r->allow;
    }
    return z == C_ZONE_OUTSIDE ? conf.allow_outside : conf.allow_local;
}
/* every new thing that tried to come in, kept and blocked, goes into the log */
static void fw_note(u32 src, int proto, int port, int allowed) {
    CFwEvent *e = &fw_log[fw_log_next++ % 64];
    e->when_ms = ticks; e->ip = src; e->port = (u16)port; e->proto = (u8)proto;
    e->zone = (u8)fw_zone(); e->allowed = (u8)allowed;
    if (!allowed) {
        fw_blocked++;
        if (ticks - fw_logged_at > 10000) {             /* the log file gets at most one line per 10 s */
            fw_logged_at = ticks;
            klog("Firewall: kept out %s %u.%u.%u.%u port %d (%s side)", proto == 1 ? "ping from" : proto == 6 ? "TCP from" : "UDP from",
                 src >> 24, (src >> 16) & 255, (src >> 8) & 255, src & 255, port, fw_zone() ? "outside" : "local");
        }
    }
}

static u16 csum_add(u32 sum, const u8 *p, int len) {
    while (len > 1) { sum += (u32)(p[0] << 8 | p[1]); p += 2; len -= 2; }
    if (len) sum += (u32)(p[0] << 8);
    while (sum >> 16) sum = (sum & 0xFFFF) + (sum >> 16);
    return (u16)sum;
}
static u16 csum(const u8 *p, int len) { return (u16)~csum_add(0, p, len); }
/* TCP/UDP checksum over the pseudo header + segment */
static u16 csum_l4(u32 src, u32 dst, int proto, const u8 *p, int len) {
    u32 s = (src >> 16) + (src & 0xFFFF) + (dst >> 16) + (dst & 0xFFFF) + (u32)proto + (u32)len;
    return (u16)~csum_add(s, p, len);
}

/* --- capture: a copy of every frame for "capture" (like tcpdump) -------------- */
#define CAP_N 512
static CCapture *cap_ring;
static int cap_head, cap_tail, cap_pid;
static u64 cap_lost, cap_last_read;
static void cap_add(const u8 *frame, int len, int out) {
    CCapture *c;
    int next;
    if (!cap_ring) return;
    if (ticks - cap_last_read > 10000) {                     /* nobody reads any more: stop */
        pages_free((u64)cap_ring, (sizeof(CCapture) * CAP_N + PAGE_SIZE - 1) / PAGE_SIZE);
        cap_ring = 0; cap_pid = 0;
        klog("Net: capture stopped (nobody read it for 10 s)");
        return;
    }
    next = (cap_head + 1) % CAP_N;
    if (next == cap_tail) { cap_lost++; return; }
    c = &cap_ring[cap_head];
    c->ms = ticks;
    c->len = (unsigned short)len;
    c->caplen = (unsigned short)(len < 256 ? len : 256);
    c->out = (u8)out;
    c->lte = (u8)on_tun;
    memcpy(c->data, frame, c->caplen);
    cap_head = next;
}
int net_capture_syscall(int pid, int op, u8 *buf, int max) {
    if (op == 1) {
        if (cap_ring && cap_pid != pid && ticks - cap_last_read <= 10000) return -C_EBUSY;
        if (!cap_ring && !(cap_ring = (CCapture *)pages_alloc((sizeof(CCapture) * CAP_N + PAGE_SIZE - 1) / PAGE_SIZE))) return -C_ENOMEM;
        cap_head = cap_tail = 0; cap_lost = 0; cap_pid = pid; cap_last_read = ticks;
        klog("Net: capture started (pid %d)", pid);
        return 0;
    }
    if (!cap_ring || cap_pid != pid) return -C_ENOENT;
    if (op == 2) {
        int n = 0;
        u64 f = irq_save();
        cap_last_read = ticks;
        while (cap_tail != cap_head && (n + 1) * (int)sizeof(CCapture) <= max) {
            memcpy(buf + n * sizeof(CCapture), &cap_ring[cap_tail], sizeof(CCapture));
            cap_tail = (cap_tail + 1) % CAP_N;
            n++;
        }
        irq_restore(f);
        return n * (int)sizeof(CCapture);
    }
    if (op == 0) {
        pages_free((u64)cap_ring, (sizeof(CCapture) * CAP_N + PAGE_SIZE - 1) / PAGE_SIZE);
        cap_ring = 0; cap_pid = 0;
        if (cap_lost) klog("Net: capture stopped -- %lu frames lost (the reader was too slow)", cap_lost); else klog("Net: capture stopped");
        return 0;
    }
    return -C_EINVAL;
}
static int nic_send(const void *frame, int len) {
    int r = nic.send(frame, len);
    if (r) { tx_count++; cap_add((const u8 *)frame, len, 1); }
    return r;
}

static void eth_send(const u8 *dst_mac, u16 type, u8 *frame, int payload) {
    memcpy(frame, dst_mac, 6);
    memcpy(frame + 6, nic.mac, 6);
    put16(frame + 12, type);
    nic_send(frame, 14 + payload);
}

/* --- ARP ----------------------------------------------------------------- */
typedef struct { u32 ip; u8 mac[6]; u64 when; } ArpEntry;
static ArpEntry arp_tab[16];
typedef struct { u32 hop; int len; u64 when; u8 data[FRAME_MAX]; } Waiting;   /* packets waiting for an answer */
static Waiting *waiting;
#define WAITING 8
static u64 arp_asked[16]; static u32 arp_asked_ip[16];

static ArpEntry *arp_find(u32 ip) {
    for (int i = 0; i < 16; i++) if (arp_tab[i].when && arp_tab[i].ip == ip) return &arp_tab[i];
    return 0;
}
static void arp_learn(u32 ip, const u8 *mac) {
    ArpEntry *e = arp_find(ip);
    int i;
    if (!e) { e = &arp_tab[0]; for (i = 1; i < 16; i++) if (arp_tab[i].when < e->when) e = &arp_tab[i]; }
    e->ip = ip; memcpy(e->mac, mac, 6); e->when = ticks;
    for (i = 0; i < WAITING; i++)                      /* send what waited for this address */
        if (waiting[i].len && waiting[i].hop == ip) {
            memcpy(waiting[i].data, mac, 6);
            nic_send(waiting[i].data, waiting[i].len);
            waiting[i].len = 0;
        }
}
static void arp_send(int op, const u8 *mac, u32 ip) {
    u8 *a = frame_out + 14;
    put16(a, 1); put16(a + 2, 0x0800); a[4] = 6; a[5] = 4; put16(a + 6, (u16)op);
    memcpy(a + 8, nic.mac, 6); put32(a + 14, my_ip);
    memcpy(a + 18, op == 1 ? (const u8 *)"\0\0\0\0\0\0" : mac, 6); put32(a + 24, ip);
    eth_send(op == 1 ? BCAST : mac, 0x0806, frame_out, 28);
}
static void arp_ask(u32 ip) {
    int slot = ip & 15;
    if (arp_asked_ip[slot] == ip && ticks - arp_asked[slot] < 300) return;
    arp_asked_ip[slot] = ip; arp_asked[slot] = ticks;
    arp_send(1, 0, ip);
}
static void arp_in(const u8 *a, int len) {
    u32 sip, tip;
    dbg_arp_in++;
    if (len < 28 || get16(a) != 1 || get16(a + 2) != 0x0800) return;
    sip = get32(a + 14); tip = get32(a + 24);
    /* learn only what we asked for (an answer within 5 s of our question), or a new neighbour
       that asks us -- never let any packet overwrite what we know (the router's address!) */
    if (sip && get16(a + 6) == 2 && tip == my_ip) {
        int slot = sip & 15;
        if (arp_asked_ip[slot] == sip && ticks - arp_asked[slot] < 5000) { arp_learn(sip, a + 8); arp_asked_ip[slot] = 0; }
    } else if (sip && get16(a + 6) == 1 && my_ip && tip == my_ip && !arp_find(sip)) arp_learn(sip, a + 8);
    if (get16(a + 6) == 1 && my_ip && tip == my_ip) arp_send(2, a + 8, sip);
}

/* --- IPv4 ------------------------------------------------------------------ */
static u16 ip_id;
/* payload already at frame_out + 34; returns 1 = sent or queued */
static int ip_send(u32 dst, int proto, int len) {
    u8 *h = frame_out + 14;
    u32 hop;
    ArpEntry *e;
    h[0] = 0x45; h[1] = 0; put16(h + 2, (u16)(20 + len)); put16(h + 4, ip_id++);
    put16(h + 6, 0x4000); h[8] = ip_ttl; h[9] = (u8)proto; put16(h + 10, 0);
    ip_ttl = 64;
    put32(h + 12, my_ip); put32(h + 16, dst);
    put16(h + 10, csum(h, 20));
    if (dst == 0xFFFFFFFF || on_tun) { eth_send(BCAST, 0x0800, frame_out, 20 + len); return 1; }   /* the modem: no neighbours to ask */
    hop = (my_mask && (dst & my_mask) == (my_ip & my_mask)) ? dst : my_gw;
    if (!hop) return 0;
    e = arp_find(hop);
    if (e) { eth_send(e->mac, 0x0800, frame_out, 20 + len); return 1; }
    for (int i = 0; i < WAITING; i++)                  /* park it until the answer comes */
        if (!waiting[i].len || ticks - waiting[i].when > 2000) {
            memcpy(frame_out + 6, nic.mac, 6); put16(frame_out + 12, 0x0800);
            memcpy(waiting[i].data, frame_out, 34 + len);
            waiting[i].len = 34 + len; waiting[i].hop = hop; waiting[i].when = ticks;
            break;
        }
    arp_ask(hop);
    return 1;
}

/* --- Ping (ICMP echo) ---------------------------------------------------- */
static struct { u16 seq; u32 ip, from; int kind; u64 sent, got; } pings[16];
static u16 ping_seq;
static void probe_alive(u32 src, int slot);
static void icmp_in(u32 src, u8 *p, int len) {
    if (len < 8) return;
    if ((p[0] == 11 || p[0] == 3) && len >= 8 + 20 + 8) {     /* a router on the way: TTL ran out / cannot reach */
        u8 *in = p + 8, *ic;
        int ohl = (in[0] & 15) * 4;
        if (ohl < 20 || len < 8 + ohl + 8 || in[9] != 1) return;
        ic = in + ohl;
        if (ic[0] == 8 && get16(ic + 4) == 0xC01B) {
            u16 seq = get16(ic + 6);
            int i = seq & 15;
            if (pings[i].seq == seq && !pings[i].got) { pings[i].got = ticks; pings[i].from = src; pings[i].kind = p[0]; }
        }
        return;
    }
    if (p[0] == 0 && get16(p + 4) == 0xC01C) { probe_alive(src, get16(p + 6)); return; }
    if (p[0] == 8) {                                   /* someone pings us: answer, if the firewall agrees */
        u8 *o = frame_out + 34;
        int ok = fw_allows(src, 1, 0);
        fw_note(src, 1, 0, ok);
        if (!ok || len > ETH_MTU - 20) return;
        memcpy(o, p, len);
        o[0] = 0; put16(o + 2, 0); put16(o + 2, csum(o, len));
        ip_send(src, 1, len);
    } else if (p[0] == 0 && get16(p + 4) == 0xC01B) {  /* answer to our ping */
        u16 seq = get16(p + 6);
        int i = seq & 15;
        if (pings[i].seq == seq && pings[i].ip == src && !pings[i].got) { pings[i].got = ticks; pings[i].from = src; pings[i].kind = 0; }
    }
}
int net_ping_start(u32 ip, int ttl) {
    u8 *o = frame_out + 34;
    int i;
    if (net_state != NET_UP) return -1;
    i = ++ping_seq & 15;
    pings[i].seq = ping_seq; pings[i].ip = ip; pings[i].sent = ticks; pings[i].got = 0; pings[i].from = 0; pings[i].kind = 0;
    o[0] = 8; o[1] = 0; put16(o + 2, 0); put16(o + 4, 0xC01B); put16(o + 6, ping_seq);
    for (int k = 0; k < 32; k++) o[8 + k] = (u8)('a' + k % 26);
    put16(o + 2, csum(o, 40));
    if (ttl > 0 && ttl < 256) ip_ttl = (u8)ttl;
    ip_send(ip, 1, 40);
    return ping_seq;
}
int net_ping_result(int seq, u32 *from, int *kind) {           /* round trip in ms, or -1 = not yet */
    int i = seq & 15;
    if (pings[i].seq != (u16)seq || !pings[i].got) return -1;
    if (from) *from = pings[i].from;
    if (kind) *kind = pings[i].kind;
    return (int)(pings[i].got - pings[i].sent);
}

/* --- UDP --------------------------------------------------------------------- */
static void udp_send(u32 dst, u16 sport, u16 dport, int len) {    /* data at frame_out + 42 */
    u8 *u = frame_out + 34;
    put16(u, sport); put16(u + 2, dport); put16(u + 4, (u16)(8 + len)); put16(u + 6, 0);
    {
        u16 c = csum_l4(my_ip, dst, 17, u, 8 + len);
        put16(u + 6, c ? c : 0xFFFF);
    }
    ip_send(dst, 17, 8 + len);
}

/* --- DHCP: get an address from the router ----------------------------------- */
static u32 dhcp_xid, dhcp_offer, dhcp_server;
static int dhcp_phase, dhcp_tries;           /* 0 idle, 1 discover sent, 2 request sent, 3 bound */
static u64 dhcp_next, dhcp_renew;

static void dhcp_send(int type) {
    u8 *d = frame_out + 42, *o;
    memset(d, 0, 240);
    d[0] = 1; d[1] = 1; d[2] = 6;
    put32(d + 4, dhcp_xid);
    put16(d + 10, 0x8000);                              /* please answer by broadcast */
    if (dhcp_phase == 3) put32(d + 12, my_ip);
    memcpy(d + 28, nic.mac, 6);
    put32(d + 236, 0x63825363);
    o = d + 240;
    *o++ = 53; *o++ = 1; *o++ = (u8)type;
    *o++ = 61; *o++ = 7; *o++ = 1; memcpy(o, nic.mac, 6); o += 6;
    if (type == 3 && dhcp_phase != 3) {
        *o++ = 50; *o++ = 4; put32(o, dhcp_offer); o += 4;
        *o++ = 54; *o++ = 4; put32(o, dhcp_server); o += 4;
    }
    *o++ = 12; *o++ = 7; memcpy(o, "colibri", 7); o += 7;
    *o++ = 55; *o++ = 3; *o++ = 1; *o++ = 3; *o++ = 6;  /* want: mask, router, DNS */
    *o++ = 255;
    {
        u32 keep = my_ip;
        if (dhcp_phase != 3) my_ip = 0;
        udp_send(0xFFFFFFFF, 68, 67, (int)(o - d));
        my_ip = keep;
    }
}
static void dhcp_start(void) {
    random_bytes(&dhcp_xid, 4);                         /* unguessable: nobody can answer in the router's place */
    dhcp_phase = 1; dhcp_tries = 0;
    dhcp_send(1);
    dhcp_next = ticks + 2000;
    net_state = NET_DHCP;
}
static void dhcp_in(const u8 *d, int len) {
    const u8 *o, *end = d + len;
    int type = 0;
    u32 mask = 0, router = 0, dns = 0, server = 0, lease = 3600;
    if (len < 240 || d[0] != 2 || get32(d + 4) != dhcp_xid || get32(d + 236) != 0x63825363) return;
    for (o = d + 240; o < end && *o != 255; ) {
        int t = *o++, l;
        if (t == 0) continue;
        if (o >= end) break;
        l = *o++;
        if (o + l > end) break;
        if (t == 53 && l >= 1) type = o[0];
        if (t == 1 && l >= 4) mask = get32(o);
        if (t == 3 && l >= 4) router = get32(o);
        if (t == 6 && l >= 4) dns = get32(o);
        if (t == 54 && l >= 4) server = get32(o);
        if (t == 51 && l >= 4) lease = get32(o);
        o += l;
    }
    if (type == 2 && dhcp_phase == 1) {                 /* offer: ask for it */
        dhcp_offer = get32(d + 16); dhcp_server = server;
        dhcp_phase = 2; dhcp_tries = 0;
        dhcp_send(3);
        dhcp_next = ticks + 2000;
    } else if (type == 5 && (dhcp_phase == 2 || dhcp_phase == 3) && (!dhcp_server || server == dhcp_server)) {   /* ack: we have it (only from the server we chose) */
        int fresh = my_ip != get32(d + 16) || net_state != NET_UP;
        my_ip = get32(d + 16); my_mask = mask; my_gw = router; my_dns = conf.dns ? conf.dns : dns ? dns : router;
        dhcp_phase = 3;
        if (lease < 60) lease = 60;
        dhcp_renew = ticks + (u64)lease * 500;          /* half the lease time */
        net_state = NET_UP;
        if (fresh) {
            klog("Net: address %u.%u.%u.%u, router %u.%u.%u.%u, DNS %u.%u.%u.%u", my_ip >> 24, (my_ip >> 16) & 255,
                 (my_ip >> 8) & 255, my_ip & 255, my_gw >> 24, (my_gw >> 16) & 255, (my_gw >> 8) & 255, my_gw & 255,
                 my_dns >> 24, (my_dns >> 16) & 255, (my_dns >> 8) & 255, my_dns & 255);
            toast(nic_is_wifi ? "Connected to the internet (WiFi)" : "Connected to the internet (cable)");
            arp_ask(my_gw);
        }
    } else if (type == 6 && dhcp_phase >= 2 && (!dhcp_server || server == dhcp_server)) {   /* nak: start over */
        my_ip = 0; dhcp_start();
    }
}
static void dhcp_tick(void) {
    if (dhcp_phase == 3) {
        if (ticks >= dhcp_renew) { dhcp_send(3); dhcp_renew = ticks + 60000; }
        return;
    }
    if (!dhcp_phase || ticks < dhcp_next) return;
    if (++dhcp_tries > 4) { dhcp_start(); dhcp_next = ticks + 8000; return; }
    dhcp_send(dhcp_phase == 1 ? 1 : 3);
    dhcp_next = ticks + 2000u * (u64)(dhcp_tries + 1);
}

/* --- DNS: names into addresses ------------------------------------------------ */
typedef struct { char name[128]; u32 ip; u16 id, port; int state; int tries; u64 sent, expires; } DnsEntry;
enum { DNS_FREE, DNS_ASKING, DNS_DONE, DNS_FAILED };
static DnsEntry dns_tab[16];
static u16 dns_id = 0x3A00;

static int name_eq(const char *a, const char *b) {
    for (; *a && *b; a++, b++) {
        char x = *a, y = *b;
        if (x >= 'A' && x <= 'Z') x += 32;
        if (y >= 'A' && y <= 'Z') y += 32;
        if (x != y) return 0;
    }
    return *a == *b;
}
static void dns_ask(DnsEntry *e) {
    u8 *q = frame_out + 42, *p;
    const char *s = e->name;
    memset(q, 0, 12);
    put16(q, e->id); put16(q + 2, 0x0100); put16(q + 4, 1);
    p = q + 12;
    while (*s) {                                        /* www.example.com -> 3www7example3com0 */
        u8 *lenp = p++;
        int n = 0;
        while (*s && *s != '.' && n < 63) { *p++ = (u8)*s++; n++; }
        *lenp = (u8)n;
        if (*s == '.') s++;
    }
    *p++ = 0;
    put16(p, 1); put16(p + 2, 1); p += 4;
    udp_send(my_dns, e->port, 53, (int)(p - q));
    dbg_dns_out++;
    e->sent = ticks; e->tries++;
}
static const u8 *dns_skip_name(const u8 *p, const u8 *end) {
    while (p < end) {
        if (*p == 0) return p + 1;
        if ((*p & 0xC0) == 0xC0) return p + 2;
        p += *p + 1;
    }
    return 0;
}
/* is this the question we asked? (the name in the answer, as 3www7example3com0, any case) */
static int dns_same_question(const DnsEntry *e, const u8 *q, const u8 *end) {
    const char *s = e->name;
    while (*s) {
        int n = 0;
        const char *t = s;
        while (*t && *t != '.') t++, n++;
        if (q >= end || *q != n || q + 1 + n > end) return 0;
        for (int i = 0; i < n; i++) {
            char x = (char)q[1 + i], y = s[i];
            if (x >= 'A' && x <= 'Z') x += 32;
            if (y >= 'A' && y <= 'Z') y += 32;
            if (x != y) return 0;
        }
        q += 1 + n;
        s = *t == '.' ? t + 1 : t;
    }
    return q + 5 <= end && *q == 0 && get16(q + 1) == 1 && get16(q + 3) == 1;
}
static int dns_port_asking(u16 port) {
    for (int i = 0; i < 16; i++) if (dns_tab[i].state == DNS_ASKING && dns_tab[i].port == port) return 1;
    return 0;
}
static void dns_in(u16 port, const u8 *d, int len) {
    const u8 *p, *end = d + len;
    int an, i;
    DnsEntry *e = 0;
    if (len < 12) return;
    /* an answer counts only on the port and with the number we asked with, to the question we asked */
    for (i = 0; i < 16; i++) if (dns_tab[i].state == DNS_ASKING && dns_tab[i].id == get16(d) && dns_tab[i].port == port) e = &dns_tab[i];
    if (!e || !(d[2] & 0x80) || get16(d + 4) != 1 || !dns_same_question(e, d + 12, end)) return;
    if ((d[3] & 15) != 0) { e->state = DNS_FAILED; e->expires = ticks + 10000; return; }   /* name unknown */
    an = get16(d + 6);
    p = dns_skip_name(d + 12, end);
    if (!p) return;
    p += 4;
    for (i = 0; i < an && p && p + 10 <= end; i++) {
        u16 type, cls, rl;
        u32 ttl;
        p = dns_skip_name(p, end);
        if (!p || p + 10 > end) break;
        type = get16(p); cls = get16(p + 2); ttl = get32(p + 4); rl = get16(p + 8);
        p += 10;
        if (p + rl > end) break;
        if (type == 1 && cls == 1 && rl == 4) {
            e->ip = get32(p); e->state = DNS_DONE;
            if (ttl < 30) ttl = 30;
            if (ttl > 3600) ttl = 3600;
            e->expires = ticks + (u64)ttl * 1000;
            return;
        }
        p += rl;
    }
    e->state = DNS_FAILED; e->expires = ticks + 10000;
}
static int parse_ip(const char *s, u32 *ip) {
    u32 v = 0, part = 0;
    int dots = 0, digits = 0;
    for (; *s; s++) {
        if (*s >= '0' && *s <= '9') { part = part * 10 + (u32)(*s - '0'); if (part > 255 || ++digits > 3) return 0; }
        else if (*s == '.' && digits) { v = v << 8 | part; part = 0; digits = 0; dots++; }
        else return 0;
    }
    if (dots != 3 || !digits) return 0;
    *ip = v << 8 | part;
    return 1;
}
/* 1 = done (ip set), 0 = still asking, <0 = error */
int net_dns(const char *name, u32 *ip) {
    DnsEntry *e = 0, *old;
    int i;
    if (parse_ip(name, ip)) return 1;
    if (strlen(name) >= 128 || !name[0]) return -C_EINVAL;
    if (net_state != NET_UP) return -C_ENETUNREACH;
    for (i = 0; i < 16; i++) if (dns_tab[i].state && name_eq(dns_tab[i].name, name)) e = &dns_tab[i];
    if (e && e->state != DNS_ASKING && ticks > e->expires) e->state = DNS_FREE, e = 0;
    if (e) {
        if (e->state == DNS_DONE) { *ip = e->ip; return 1; }
        if (e->state == DNS_FAILED) return -C_ENOENT;
        return 0;
    }
    old = &dns_tab[0];
    for (i = 0; i < 16; i++) {
        if (!dns_tab[i].state) { old = &dns_tab[i]; break; }
        if (dns_tab[i].state != DNS_ASKING && dns_tab[i].expires < old->expires) old = &dns_tab[i];
    }
    memset(old, 0, sizeof(*old));
    memcpy(old->name, name, strlen(name) + 1);
    random_bytes(&old->id, 2);                          /* unguessable: makes faked answers much harder */
    random_bytes(&old->port, 2);                        /* ... and so does a new port each time (32 bits to guess) */
    old->port = (u16)(49152 + old->port % 16000);
    (void)dns_id;
    old->state = DNS_ASKING;
    dns_ask(old);
    return 0;
}
static void dns_tick(void) {
    for (int i = 0; i < 16; i++) {
        DnsEntry *e = &dns_tab[i];
        if (e->state != DNS_ASKING || ticks - e->sent < 1500) continue;
        if (e->tries >= 4) { e->state = DNS_FAILED; e->expires = ticks + 5000; }
        else dns_ask(e);
    }
}

/* --- TCP ---------------------------------------------------------------------- */
#define TCP_MAX 48
#define TCP_HALF_MAX 16             /* connections still being opened by others: never all places */
#define TCP_HALF_PER_SRC 4
#define TCP_BUF 65536
enum { T_FREE, T_SYN_SENT, T_OPEN, T_CLOSED, T_RESET, T_SYN_RCVD };
typedef struct {
    int state, pid, closing;           /* closing: the program is done, finish politely */
    int listener;                      /* came in on a listening port: its number + 1, until accepted */
    u64 bytes_in, bytes_out;
    u32 rip; u16 rport, lport;
    u32 iss, una, nxt, rcv_nxt;
    u32 peer_wnd; u16 mss;
    u8 *sbuf; u32 slen;                /* bytes from "una" on: sent but not acked, then unsent */
    u8 *rbuf; u32 rhead, rlen;         /* received, not read yet (ring) */
    int fin_in, fin_out, fin_acked;
    u64 rto_at; u32 rto; int tries;
    u64 born, quiet_since;
    u32 last_wnd;
} Tcp;
static Tcp tcps[TCP_MAX];
static u16 next_port = 49152;

static void tcp_seg(Tcp *c, int flags, u32 seq, const u8 *data, int len) {
    u8 *t = frame_out + 34;
    int hl = flags & 0x02 ? 24 : 20;
    u32 free = TCP_BUF - c->rlen;
    if (free > 65535) free = 65535;
    put16(t, c->lport); put16(t + 2, c->rport);
    put32(t + 4, seq); put32(t + 8, (flags & 0x10) ? c->rcv_nxt : 0);
    t[12] = (u8)((hl / 4) << 4); t[13] = (u8)flags;
    put16(t + 14, (u16)free); put16(t + 16, 0); put16(t + 18, 0);
    if (hl == 24) { t[20] = 2; t[21] = 4; put16(t + 22, 1460); }   /* MSS */
    if (len) memcpy(t + hl, data, len);
    put16(t + 16, csum_l4(my_ip, c->rip, 6, t, hl + len));
    c->last_wnd = free;
    ip_send(c->rip, 6, hl + len);
}
static void tcp_ack(Tcp *c) { tcp_seg(c, 0x10, c->nxt, 0, 0); }

/* send what the window allows */
static void tcp_output(Tcp *c) {
    u32 inflight, wnd;
    if (c->state != T_OPEN && c->state != T_CLOSED) return;
    inflight = c->nxt - c->una;
    if (c->fin_out) return;                             /* FIN sent: nothing after it */
    wnd = c->peer_wnd ? c->peer_wnd : 1;
    while (inflight < c->slen && inflight < wnd) {
        u32 n = c->slen - inflight;
        if (n > c->mss) n = c->mss;
        if (n > wnd - inflight) n = wnd - inflight;
        if (!n) break;
        tcp_seg(c, 0x18, c->nxt, c->sbuf + inflight, (int)n);
        if (c->una == c->nxt) c->rto_at = ticks + c->rto;
        c->nxt += n; inflight += n;
    }
    if (c->closing && !c->fin_out && c->slen == inflight && c->state == T_OPEN) {
        tcp_seg(c, 0x11, c->nxt, 0, 0);                 /* FIN */
        c->nxt++; c->fin_out = 1;
        if (c->rto_at == 0 || c->una + 1 == c->nxt) c->rto_at = ticks + c->rto;
    }
}
static void tcp_free(Tcp *c) {
    u8 *s = c->sbuf, *r = c->rbuf;
    memset(c, 0, sizeof(*c));
    c->sbuf = s; c->rbuf = r;                           /* buffers stay for the next one */
}
static void tcp_unmatched(u32 src, const u8 *t, int hl, u16 sport, u16 dport, u32 seq, u32 ack, int flags, int dlen);
static int listen_queue(Tcp *c);
static u16 tcp_mss_of(const u8 *t, int hl) {        /* the MSS option of a SYN */
    u16 mss = 536;
    for (int o = 20; o + 1 < hl; ) {
        int k = t[o];
        if (k == 0) break;
        if (k == 1) { o++; continue; }
        if (t[o + 1] < 2) break;
        if (k == 2 && t[o + 1] == 4) mss = get16(t + o + 2);
        o += t[o + 1];
    }
    return mss > 1460 ? 1460 : mss < 64 ? 536 : mss;
}
static void tcp_in(u32 src, u8 *t, int len) {
    u16 sport, dport;
    u32 seq, ack;
    int hl, flags, dlen;
    Tcp *c = 0;
    if (len < 20) return;
    sport = get16(t); dport = get16(t + 2); seq = get32(t + 4); ack = get32(t + 8);
    hl = (t[12] >> 4) * 4; flags = t[13];
    if (hl < 20 || hl > len) return;
    dlen = len - hl;
    for (int i = 0; i < TCP_MAX; i++)
        if (tcps[i].state && tcps[i].rip == src && tcps[i].rport == sport && tcps[i].lport == dport) c = &tcps[i];
    if (!c) { tcp_unmatched(src, t, hl, sport, dport, seq, ack, flags, dlen); return; }
    c->quiet_since = ticks;
    if (flags & 0x04) {                                 /* RST: only with the right numbers (a guessed one is ignored) */
        if (c->state == T_SYN_SENT ? ((flags & 0x10) && ack == c->nxt) : seq == c->rcv_nxt) c->state = T_RESET;
        else if (c->state != T_SYN_SENT && seq - c->rcv_nxt < TCP_BUF) tcp_ack(c);   /* close: tell them where we are */
        return;
    }
    if (c->state == T_SYN_RCVD) {                       /* someone connects to us: the 3rd step */
        if ((flags & 0x12) == 0x02) { tcp_seg(c, 0x12, c->iss, 0, 0); return; }   /* their SYN again: answer again */
        if (!(flags & 0x10) || ack != c->iss + 1) return;
        c->una = ack; c->state = T_OPEN; c->tries = 0; c->rto = 1000; c->rto_at = 0;
        if (!listen_queue(c)) { tcp_seg(c, 0x14, c->nxt, 0, 0); tcp_free(c); return; }
    }
    if (c->state == T_SYN_SENT) {
        if ((flags & 0x12) != 0x12 || ack != c->iss + 1) return;
        c->una = c->nxt = ack;
        c->rcv_nxt = seq + 1;
        c->peer_wnd = get16(t + 14);
        c->mss = 536;
        for (int o = 20; o + 1 < hl; ) {                /* options: MSS */
            int k = t[o];
            if (k == 0) break;
            if (k == 1) { o++; continue; }
            if (t[o + 1] < 2 || o + t[o + 1] > hl) break;       /* (it must end inside the header) */
            if (k == 2 && t[o + 1] == 4) c->mss = get16(t + o + 2);
            o += t[o + 1];
        }
        if (c->mss > 1460) c->mss = 1460;
        if (c->mss < 64) c->mss = 536;                  /* 0 would make tcp_output loop for ever */
        c->state = T_OPEN; c->tries = 0; c->rto = 1000; c->rto_at = 0;
        tcp_ack(c);
        tcp_output(c);
        return;
    }
    if (flags & 0x10) {                                 /* ACK: drop what arrived */
        u32 acked = ack - c->una, sent = c->nxt - c->una;
        if (acked && acked <= sent) {
            u32 data = acked;
            if (c->fin_out && ack == c->nxt) { data--; c->fin_acked = 1; }
            if (data > c->slen) data = c->slen;
            memmove(c->sbuf, c->sbuf + data, c->slen - data);
            c->slen -= data;
            c->una = ack;
            c->tries = 0; c->rto = 1000;
            c->rto_at = c->una == c->nxt ? 0 : ticks + c->rto;
        }
        c->peer_wnd = get16(t + 14);
    }
    if (dlen > 0 || (flags & 0x01)) {
        if (seq == c->rcv_nxt && !c->fin_in) {
            u32 room = TCP_BUF - c->rlen, n = (u32)dlen;
            if (n > room) n = room;
            for (u32 k = 0; k < n; k++) c->rbuf[(c->rhead + c->rlen + k) % TCP_BUF] = t[hl + k];
            c->rlen += n; c->rcv_nxt += n; c->bytes_in += n;
            if ((flags & 0x01) && n == (u32)dlen) { c->rcv_nxt++; c->fin_in = 1; }
        }
        tcp_ack(c);                                     /* (also repeats the ack for out-of-order) */
    }
    tcp_output(c);
}
static void tcp_tick(void) {
    for (int i = 0; i < TCP_MAX; i++) {
        Tcp *c = &tcps[i];
        if (!c->state) continue;
        if (c->state == T_SYN_RCVD) {                   /* half open: send the answer again, give up after 4 */
            if (ticks >= c->rto_at) {
                if (++c->tries > 4) { tcp_free(c); continue; }
                tcp_seg(c, 0x12, c->iss, 0, 0);
                c->rto_at = ticks + 1000u * (u64)(1 << c->tries);
            }
            continue;
        }
        if (c->listener) {                              /* waits to be accepted */
            if (ticks - c->quiet_since > 30000) { tcp_seg(c, 0x14, c->nxt, 0, 0); tcp_free(c); }
            continue;
        }
        if (!c->pid) {                                  /* program is gone: free when finished */
            if ((c->fin_acked && (c->fin_in || ticks - c->quiet_since > 2000)) || c->state == T_RESET ||
                ticks - c->quiet_since > 15000) { tcp_free(c); continue; }
        }
        if (c->state == T_RESET) continue;
        if (c->rto_at && ticks >= c->rto_at) {
            if (++c->tries > 8) { c->state = T_RESET; klog("Net: connection to port %u timed out", c->rport); continue; }
            c->rto = c->rto < 8000 ? c->rto * 2 : 16000;
            c->rto_at = ticks + c->rto;
            if (c->state == T_SYN_SENT) { tcp_seg(c, 0x02, c->iss, 0, 0); continue; }
            /* go back: send again from the first unacked byte */
            if (c->fin_out && c->slen == 0) { tcp_seg(c, 0x11, c->una, 0, 0); continue; }
            c->nxt = c->una; c->fin_out = 0;
            tcp_output(c);
        }
        if (c->state == T_OPEN && c->last_wnd < 4096 && TCP_BUF - c->rlen >= 16384) tcp_ack(c);   /* window opened again */
    }
}

int net_tcp_open(int pid, u32 ip, int port) {
    Tcp *c = 0;
    if (net_state != NET_UP) return -C_ENETUNREACH;
    if (port <= 0 || port > 65535 || !ip) return -C_EINVAL;
    for (int i = 0; i < TCP_MAX; i++) if (!tcps[i].state) { c = &tcps[i]; break; }
    if (!c) return -C_EMFILE;
    if (!c->sbuf) { c->sbuf = kmalloc(TCP_BUF); c->rbuf = kmalloc(TCP_BUF); }
    c->state = T_SYN_SENT; c->pid = pid;
    c->rip = ip; c->rport = (u16)port; c->lport = next_port;
    next_port = next_port >= 65000 ? 49152 : next_port + 1;
    random_bytes(&c->iss, 4);                           /* unguessable start number */
    c->una = c->iss; c->nxt = c->iss + 1;
    c->rto = 1000; c->rto_at = ticks + 1000; c->tries = 0;
    c->born = c->quiet_since = ticks;
    c->mss = 536;
    tcp_seg(c, 0x02, c->iss, 0, 0);                     /* SYN */
    return (int)(c - tcps);
}
static Tcp *tcp_get(int pid, int h) {
    if (h < 0 || h >= TCP_MAX || !tcps[h].state || tcps[h].pid != pid) return 0;
    return &tcps[h];
}
/* 0 connecting, 1 open, <0 failed */
int net_tcp_status(int pid, int h) {
    Tcp *c = tcp_get(pid, h);
    if (!c) return -C_EBADF;
    if (c->state == T_SYN_SENT) return 0;
    if (c->state == T_RESET) return c->una == c->iss ? -C_ECONNREFUSED : -C_ECONNRESET;
    return 1;
}
/* bytes taken (0 = buffer full, wait), <0 error */
int net_tcp_send(int pid, int h, const u8 *data, int len) {
    Tcp *c = tcp_get(pid, h);
    u32 room;
    if (!c) return -C_EBADF;
    if (c->state == T_RESET) return -C_ECONNRESET;
    if (c->state != T_OPEN || c->closing) return -C_ENOTCONN;
    room = TCP_BUF - c->slen;
    if ((u32)len > room) len = (int)room;
    memcpy(c->sbuf + c->slen, data, len);
    c->slen += len; c->bytes_out += (u64)len;
    tcp_output(c);
    return len;
}
/* bytes read, 0 = nothing yet, -1 = other side finished, <-1 error */
int net_tcp_recv(int pid, int h, u8 *out, int max) {
    Tcp *c = tcp_get(pid, h);
    int n;
    if (!c) return -C_EBADF;
    if (c->rlen == 0) {
        if (c->fin_in) return -1;
        if (c->state == T_RESET) return -C_ECONNRESET;
        return 0;
    }
    n = (int)c->rlen < max ? (int)c->rlen : max;
    for (int k = 0; k < n; k++) out[k] = c->rbuf[(c->rhead + k) % TCP_BUF];
    c->rhead = (c->rhead + n) % TCP_BUF; c->rlen -= n;
    if (c->last_wnd < 8192 && TCP_BUF - c->rlen >= 16384) tcp_ack(c);   /* tell: room again */
    return n;
}
void net_tcp_close(int pid, int h) {
    Tcp *c = tcp_get(pid, h);
    if (!c) return;
    c->pid = 0; c->quiet_since = ticks;
    if (c->state == T_OPEN) { c->closing = 1; tcp_output(c); }
    else if (c->state != T_RESET) { c->state = T_RESET; }
}
static void listen_gone(int pid);
static void udp_gone(int pid);
void net_process_gone(int pid) {
    listen_gone(pid);
    udp_gone(pid);
    for (int i = 0; i < TCP_MAX; i++)
        if (tcps[i].state && tcps[i].pid == pid) {
            Tcp *c = &tcps[i];
            if (c->state == T_OPEN || c->state == T_SYN_SENT) tcp_seg(c, 0x14, c->nxt, 0, 0);   /* RST */
            c->pid = 0; c->state = T_RESET;
        }
}

/* --- A TCP segment without a connection (answers to strays, scan probes) ---- */
static void tcp_raw(u32 dst, u16 sport, u16 dport, u32 seq, u32 ack, int flags) {
    u8 *t = frame_out + 34;
    int hl = flags & 0x02 ? 24 : 20;
    put16(t, sport); put16(t + 2, dport); put32(t + 4, seq); put32(t + 8, ack);
    t[12] = (u8)((hl / 4) << 4); t[13] = (u8)flags;
    put16(t + 14, flags & 0x02 ? 1024 : 0); put16(t + 16, 0); put16(t + 18, 0);
    if (hl == 24) { t[20] = 2; t[21] = 4; put16(t + 22, 1460); }
    put16(t + 16, csum_l4(my_ip, dst, 6, t, hl));
    ip_send(dst, 6, hl);
}

/* --- Port scan probes ("SYN scan"): knock, see who answers, hang up --------- */
#define PROBES 256
#define PROBE_PORT 65100                    /* probe n answers come back to port 65100 + n */
static struct { u32 ip, seq; u16 port; u8 state; int pid; u64 at; } probes[PROBES];
static int probe_next;
enum { PR_FREE, PR_WAIT, PR_OPEN, PR_CLOSED };
int net_probe_start(int pid, u32 ip, int port) {
    int n = -1;
    if (net_state != NET_UP) return -C_ENETUNREACH;
    if (port < 0 || port > 65535 || !ip) return -C_EINVAL;
    for (int k = 0; k < PROBES; k++) {                 /* a free one, or one older than 10 s */
        int i = (probe_next + k) % PROBES;
        if (probes[i].state == PR_FREE || ticks - probes[i].at > 10000) { n = i; break; }
    }
    if (n < 0) return -C_EAGAIN;
    probe_next = (n + 1) % PROBES;
    probes[n].ip = ip; probes[n].port = (u16)port; probes[n].state = PR_WAIT; probes[n].pid = pid; probes[n].at = ticks;
    random_bytes(&probes[n].seq, 4);
    if (port == 0) {                                    /* is the computer there at all? (ping) */
        u8 *o = frame_out + 34;
        o[0] = 8; o[1] = 0; put16(o + 2, 0); put16(o + 4, 0xC01C); put16(o + 6, (u16)n);
        memset(o + 8, 0, 24);
        put16(o + 2, csum(o, 32));
        ip_send(ip, 1, 32);
    } else tcp_raw(ip, (u16)(PROBE_PORT + n), (u16)port, probes[n].seq, 0, 0x02);
    return n;
}
int net_probe_result(int pid, int n) {
    if (n < 0 || n >= PROBES || probes[n].pid != pid) return -C_EINVAL;
    return probes[n].state == PR_OPEN ? 1 : probes[n].state == PR_CLOSED ? 2 : 0;
}
static void probe_alive(u32 src, int n) {
    if (n >= 0 && n < PROBES && probes[n].state == PR_WAIT && probes[n].port == 0 && probes[n].ip == src) probes[n].state = PR_OPEN;
}

/* --- Listening ports: other computers connect to this one ------------------- */
#define LISTEN_MAX 8
static struct { int pid; u16 port; int queue[8]; int qn; } listens[LISTEN_MAX];

static int listen_queue(Tcp *c) {
    int l = c->listener - 1;
    if (l < 0 || !listens[l].pid || listens[l].qn >= 8) return 0;
    listens[l].queue[listens[l].qn++] = (int)(c - tcps);
    return 1;
}
int net_tcp_listen(int pid, int port) {
    int free = -1;
    if (port <= 0 || port > 65535) return -C_EINVAL;
    for (int i = 0; i < LISTEN_MAX; i++) {
        if (listens[i].pid && listens[i].port == port) return -C_EBUSY;
        if (!listens[i].pid && free < 0) free = i;
    }
    if (free < 0) return -C_EMFILE;
    listens[free].pid = pid; listens[free].port = (u16)port; listens[free].qn = 0;
    klog("Net: program %d listens on TCP port %d", pid, port);
    return free;
}
/* handle >= 0, -C_EAGAIN = nobody yet */
int net_tcp_accept(int pid, int l, u32 *ip, int *port) {
    int h;
    Tcp *c;
    if (l < 0 || l >= LISTEN_MAX || listens[l].pid != pid) return -C_EBADF;
    if (!listens[l].qn) return -C_EAGAIN;
    h = listens[l].queue[0];
    memmove(listens[l].queue, listens[l].queue + 1, sizeof(int) * 7);
    listens[l].qn--;
    c = &tcps[h];
    c->listener = 0; c->pid = pid; c->quiet_since = ticks;
    if (!c->sbuf) { c->sbuf = kmalloc(TCP_BUF); c->rbuf = kmalloc(TCP_BUF); }
    *ip = c->rip; *port = c->rport;
    return h;
}
void net_tcp_unlisten(int pid, int l) {
    if (l < 0 || l >= LISTEN_MAX || listens[l].pid != pid) return;
    for (int i = 0; i < TCP_MAX; i++)                   /* connections nobody took: hang up */
        if (tcps[i].state && tcps[i].listener == l + 1) { tcp_seg(&tcps[i], 0x14, tcps[i].nxt, 0, 0); tcp_free(&tcps[i]); }
    listens[l].pid = 0; listens[l].qn = 0;
}
static void listen_gone(int pid) {
    for (int l = 0; l < LISTEN_MAX; l++) if (listens[l].pid == pid) net_tcp_unlisten(pid, l);
}

/* a TCP packet that belongs to no connection */
static void tcp_unmatched(u32 src, const u8 *t, int hl, u16 sport, u16 dport, u32 seq, u32 ack, int flags, int dlen) {
    if (dport >= PROBE_PORT && dport < PROBE_PORT + PROBES) {          /* an answer to a scan probe */
        int n = dport - PROBE_PORT;
        if (probes[n].state == PR_WAIT && probes[n].ip == src && probes[n].port == sport) {
            if ((flags & 0x12) == 0x12 && ack == probes[n].seq + 1) { probes[n].state = PR_OPEN; tcp_raw(src, dport, sport, ack, 0, 0x04); }
            else if (flags & 0x04) probes[n].state = PR_CLOSED;
        }
        return;
    }
    if (flags & 0x04) return;                           /* a hang-up for nothing: ignore */
    if ((flags & 0x12) == 0x02) {                       /* SYN: someone wants to connect */
        int l = -1, ok = fw_allows(src, 6, dport);
        fw_note(src, 6, dport, ok);
        for (int i = 0; i < LISTEN_MAX; i++) if (listens[i].pid && listens[i].port == dport) l = i;
        if (ok && l >= 0) {
            Tcp *c = 0, *oldest = 0;
            int half = 0, from_src = 0;
            for (int i = 0; i < TCP_MAX; i++) {
                if (tcps[i].state != T_SYN_RCVD) continue;
                half++;
                if (tcps[i].rip == src) from_src++;
                if (!oldest || tcps[i].born < oldest->born) oldest = &tcps[i];
            }
            if (from_src >= TCP_HALF_PER_SRC) return;   /* one sender may not take all the places */
            if (half < TCP_HALF_MAX) { for (int i = 0; i < TCP_MAX; i++) if (!tcps[i].state) { c = &tcps[i]; break; } }
            else c = oldest;                            /* full of half-open ones: the oldest goes */
            if (c) {
                if (!c->sbuf) { c->sbuf = kmalloc(TCP_BUF); c->rbuf = kmalloc(TCP_BUF); }
                c->state = T_SYN_RCVD; c->pid = 0; c->listener = l + 1;
                c->rip = src; c->rport = sport; c->lport = dport;
                random_bytes(&c->iss, 4);
                c->una = c->iss; c->nxt = c->iss + 1; c->rcv_nxt = seq + 1;
                c->peer_wnd = get16(t + 14); c->mss = tcp_mss_of(t, hl);
                c->rto = 1000; c->rto_at = ticks + 1000; c->tries = 0;
                c->born = c->quiet_since = ticks;
                tcp_seg(c, 0x12, c->iss, 0, 0);         /* SYN + ACK */
                return;
            }
        }
        if ((!ok || l < 0) && fw_stealth()) return;    /* not allowed / nobody listens: as if nobody were here */
    } else if (fw_stealth()) return;
    /* "closed": tell the other side, so it does not wait */
    if (flags & 0x10) tcp_raw(src, dport, sport, ack, 0, 0x04);
    else tcp_raw(src, dport, sport, 0, seq + (u32)dlen + ((flags & 0x02) ? 1 : 0) + ((flags & 0x01) ? 1 : 0), 0x14);
}

/* --- UDP for programs ----------------------------------------------------------- */
#define UDP_MAX 16
#define UDP_QUEUE 16
typedef struct {
    int pid; u16 port;
    u32 peer[4]; u16 peer_port[4]; u64 peer_at[4];   /* who we sent to lately: their answers may come in */
    CUdpPacket *q; int qhead, qn;
} UdpSock;
static UdpSock udps[UDP_MAX];

int net_udp_open(int pid, int port) {
    int free = -1;
    if (port < 0 || port > 65535 || port == 68 || port == 0xC0DE || (port >= PROBE_PORT && port < PROBE_PORT + PROBES)) return -C_EINVAL;
    if (!port) port = next_port, next_port = next_port >= 65000 ? 49152 : next_port + 1;
    for (int i = 0; i < UDP_MAX; i++) {
        if (udps[i].pid && udps[i].port == port) return -C_EBUSY;
        if (!udps[i].pid && free < 0) free = i;
    }
    if (free < 0) return -C_EMFILE;
    if (!udps[free].q) udps[free].q = kmalloc(sizeof(CUdpPacket) * UDP_QUEUE);
    if (!udps[free].q) return -C_ENOMEM;
    udps[free].pid = pid; udps[free].port = (u16)port; udps[free].qhead = udps[free].qn = 0;
    memset(udps[free].peer_at, 0, sizeof(udps[free].peer_at));
    return free;
}
static UdpSock *udp_get(int pid, int h) { return h >= 0 && h < UDP_MAX && udps[h].pid == pid ? &udps[h] : 0; }
int net_udp_send(int pid, int h, u32 ip, int port, const u8 *data, int len) {
    UdpSock *s = udp_get(pid, h);
    int k = 0;
    if (!s) return -C_EBADF;
    if (net_state != NET_UP) return -C_ENETUNREACH;
    if (len < 0 || len > 1472 || port <= 0 || port > 65535) return -C_EINVAL;
    for (int i = 1; i < 4; i++) if (s->peer_at[i] < s->peer_at[k]) k = i;   /* remember: answers from there may come in */
    for (int i = 0; i < 4; i++) if (s->peer[i] == ip && s->peer_port[i] == port) k = i;
    s->peer[k] = ip; s->peer_port[k] = (u16)port; s->peer_at[k] = ticks;
    memcpy(frame_out + 42, data, len);
    udp_send(ip, s->port, (u16)port, len);
    return len;
}
/* length, -C_EAGAIN = nothing */
int net_udp_recv(int pid, int h, CUdpPacket *out) {
    UdpSock *s = udp_get(pid, h);
    if (!s) return -C_EBADF;
    if (!s->qn) return -C_EAGAIN;
    memcpy(out, &s->q[s->qhead], sizeof(CUdpPacket));
    s->qhead = (s->qhead + 1) % UDP_QUEUE; s->qn--;
    return out->len;
}
void net_udp_close(int pid, int h) { UdpSock *s = udp_get(pid, h); if (s) s->pid = 0; }
static void udp_gone(int pid) { for (int i = 0; i < UDP_MAX; i++) if (udps[i].pid == pid) udps[i].pid = 0; }
static void udp_in(u32 src, u16 sport, u16 dport, const u8 *d, int len) {
    UdpSock *s = 0;
    int answer = 0;
    CUdpPacket *pk;
    for (int i = 0; i < UDP_MAX; i++) if (udps[i].pid && udps[i].port == dport) s = &udps[i];
    if (s)
        for (int i = 0; i < 4; i++)
            if (s->peer_at[i] && s->peer[i] == src && s->peer_port[i] == sport && ticks - s->peer_at[i] < 60000) answer = 1;
    if (!answer) {
        int ok = fw_allows(src, 17, dport);
        fw_note(src, 17, dport, ok);
        if (!ok) return;
    }
    if (!s || s->qn >= UDP_QUEUE || len > 1472) return;
    pk = &s->q[(s->qhead + s->qn) % UDP_QUEUE];
    pk->ip = src; pk->port = sport; pk->len = (u16)len;
    memcpy(pk->data, d, len);
    s->qn++;
}

/* --- What programs may read: tables (ip, conns, fw) ---------------------------- */
int net_table(int what, void *buf, int max) {
    int n = 0;
    if (what == C_NT_CONNS) {
        CNetConn *o = buf;
        for (int i = 0; i < LISTEN_MAX && n < max; i++)
            if (listens[i].pid) { memset(&o[n], 0, sizeof(*o)); o[n].kind = 2; o[n].lport = listens[i].port; o[n].pid = listens[i].pid; n++; }
        for (int i = 0; i < UDP_MAX && n < max; i++)
            if (udps[i].pid) { memset(&o[n], 0, sizeof(*o)); o[n].kind = 3; o[n].lport = udps[i].port; o[n].pid = udps[i].pid; n++; }
        for (int i = 0; i < TCP_MAX && n < max; i++) {
            Tcp *c = &tcps[i];
            if (!c->state) continue;
            memset(&o[n], 0, sizeof(*o));
            o[n].kind = 1;
            o[n].state = c->state == T_SYN_SENT ? 1 : c->state == T_SYN_RCVD || c->listener ? 5 :
                         c->state == T_RESET ? 4 : c->closing || c->fin_in ? 3 : 2;
            o[n].lport = c->lport; o[n].rport = c->rport; o[n].rip = c->rip; o[n].pid = c->pid;
            o[n].rx = c->bytes_in; o[n].tx = c->bytes_out;
            n++;
        }
    } else if (what == C_NT_NEIGH) {
        CNetNeigh *o = buf;
        for (int i = 0; i < 16 && n < max; i++)
            if (arp_tab[i].when) {
                o[n].ip = arp_tab[i].ip; memcpy(o[n].mac, arp_tab[i].mac, 6); o[n].pad = 0;
                o[n].age_ms = (unsigned)(ticks - arp_tab[i].when);
                n++;
            }
    } else if (what == C_NT_RULES) {
        for (; n < fw_count && n < max; n++) ((CFwRule *)buf)[n] = fw_rules[n];
    } else if (what == C_NT_LOG) {
        CFwEvent *o = buf;
        int have = fw_log_next < 64 ? fw_log_next : 64;
        for (int k = 0; k < have && n < max; k++) o[n++] = fw_log[(fw_log_next - have + k) % 64];   /* oldest first */
    } else if (what == C_NT_CONF) {
        if (max >= 1) { *(CNetConf *)buf = conf; n = 1; }
    } else return -C_EINVAL;
    return n;
}

static int link_was;
static void net_address_start(void);
/* netd (or sudo) sets the rules / the settings */
int net_config(int what, const void *buf, int count) {
    u64 f = irq_save();
    int ret = 0;
    if (what == 1) {
        if (count < 0 || count > FW_RULES) ret = -C_EINVAL;
        else { memcpy(fw_rules, buf, sizeof(CFwRule) * count); fw_count = count; klog("Firewall: %d rules", count); }
    } else if (what == 2) {
        const CNetConf *c = buf;
        int addr_changed = c->static_addr != conf.static_addr || (c->static_addr &&
                           (c->ip != conf.ip || c->mask != conf.mask || c->gateway != conf.gateway));
        if (c->zone_cable > 1 || c->zone_wifi > 1 || c->zone_lte > 1) ret = -C_EINVAL;
        else {
            conf = *c;
            if (conf.dns && net_state == NET_UP) my_dns = conf.dns;
            if (addr_changed && have_nic && link_was) net_address_start();
            klog("Net: settings applied (cable %s, WiFi %s; outside: %s by default%s)",
                 conf.zone_cable ? "outside" : "local", conf.zone_wifi ? "outside" : "local",
                 conf.allow_outside ? "open" : "closed", conf.stealth_outside ? ", invisible" : "");
        }
    } else ret = -C_EINVAL;
    irq_restore(f);
    return ret;
}

/* ========================================================================
   Receiving + the regular work
   ======================================================================== */
static void udp_in(u32 src, u16 sport, u16 dport, const u8 *d, int len);
static void ip_in(u8 *h, int len) {
    int hl, tot, proto;
    u32 src, dst;
    if (len < 20 || (h[0] >> 4) != 4) return;
    hl = (h[0] & 15) * 4; tot = get16(h + 2);
    if (hl < 20 || tot > len || tot < hl) return;
    if (get16(h + 6) & 0x3FFF) return;                  /* pieces of a split packet: not supported */
    proto = h[9]; src = get32(h + 12); dst = get32(h + 16);
    dbg_ip_in++;
    if (dst != my_ip && dst != 0xFFFFFFFF && my_ip && (dst | my_mask) != 0xFFFFFFFF) return;
    dbg_ip_mine++;
    if (proto == 1) dbg_icmp_in++;
    if (proto == 6) dbg_tcp_in++;
    if (proto == 1) icmp_in(src, h + hl, tot - hl);
    else if (proto == 6 && my_ip && dst == my_ip) tcp_in(src, h + hl, tot - hl);
    else if (proto == 17 && tot - hl >= 8) {
        u8 *u = h + hl;
        int ul = get16(u + 4);
        if (ul < 8 || ul > tot - hl) return;
        if (get16(u + 2) == 68 && get16(u) == 67) dhcp_in(u + 8, ul - 8);
        else if (get16(u) == 53 && src == my_dns && dns_port_asking(get16(u + 2))) { dbg_dns_in++; dns_in(get16(u + 2), u + 8, ul - 8); }   /* only the DNS server we asked */
        else if (my_ip && dst == my_ip) udp_in(src, get16(u), get16(u + 2), u + 8, ul - 8);
    }
}

/* the link came up (or the settings changed): fixed address or ask the router */
static void net_address_start(void) {
    if (!conf.static_addr) { my_ip = 0; dhcp_start(); return; }
    dhcp_phase = 0;
    my_ip = conf.ip; my_mask = conf.mask; my_gw = conf.gateway; my_dns = conf.dns ? conf.dns : conf.gateway;
    net_state = NET_UP;
    klog("Net: fixed address %u.%u.%u.%u", my_ip >> 24, (my_ip >> 16) & 255, (my_ip >> 8) & 255, my_ip & 255);
    if (my_gw) arp_ask(my_gw);
}

/* ========================================================================
   The mobile network: the modem service (bin/modemd.c) speaks PPP with the
   modem and hands the IP packets over. It is used when the cable (or WiFi)
   is not there or not connected; when the cable comes back, it takes over again.
   ======================================================================== */
#define TUN_Q 32
typedef struct { int len; u8 data[1500]; } TunPacket;
static TunPacket *tun_in_q, *tun_out_q;        /* in: from the modem; out: to the modem */
static int tun_in_h, tun_in_t, tun_out_h, tun_out_t;
static int tun_pid, tun_up;
static u32 tun_ip, tun_peer, tun_dns;
static Nic base_nic;                        /* the cable / WiFi card while the modem is in use */
static int have_base;

static int tun_send(const void *frame, int len) {
    int next = (tun_out_h + 1) % TUN_Q;
    if (len <= 14 || len - 14 > 1500 || next == tun_out_t) return 0;
    tun_out_q[tun_out_h].len = len - 14;
    memcpy(tun_out_q[tun_out_h].data, (const u8 *)frame + 14, (u64)(len - 14));
    tun_out_h = next;
    return 1;
}
static int tun_recv(u8 *out) {
    int n;
    if (tun_in_t == tun_in_h) return 0;
    n = tun_in_q[tun_in_t].len;
    memset(out, 0, 12);
    put16(out + 12, 0x0800);
    memcpy(out + 14, tun_in_q[tun_in_t].data, (u64)n);
    tun_in_t = (tun_in_t + 1) % TUN_Q;
    return 14 + n;
}
static int tun_link(void) { return tun_up && process_alive(tun_pid); }

/* op 1: (a ip, b peer, c dns); op 3 and 4: (a buffer, b length) */
i64 net_tun_syscall(int pid, int op, u64 a, u64 b, u64 c) {
    u64 f;
    i64 r = 0;
    if (!tun_in_q) {
        tun_in_q = kmalloc(sizeof(TunPacket) * TUN_Q);
        tun_out_q = kmalloc(sizeof(TunPacket) * TUN_Q);
        if (!tun_in_q || !tun_out_q) return -C_ENOMEM;
    }
    f = irq_save();
    if (op == 1) {
        tun_pid = pid; tun_up = 1; tun_ip = (u32)a; tun_peer = (u32)b; tun_dns = (u32)c;
        tun_in_h = tun_in_t = tun_out_h = tun_out_t = 0;
        klog("Net: the mobile network is ready (%u.%u.%u.%u)", tun_ip >> 24, (tun_ip >> 16) & 255, (tun_ip >> 8) & 255, tun_ip & 255);
    } else if (pid != tun_pid) r = -C_EPERM;
    else if (op == 2) { tun_up = 0; klog("Net: the mobile network is gone"); }
    else if (op == 3) {
        int next = (tun_in_h + 1) % TUN_Q;
        if (b > 1500) r = -C_EINVAL;
        else if (next == tun_in_t) r = 0;                     /* full: dropped, like a busy line */
        else { tun_in_q[tun_in_h].len = (int)b; memcpy(tun_in_q[tun_in_h].data, (const void *)a, b); tun_in_h = next; r = (i64)b; kernel_wake(); }
    } else if (op == 4) {
        if (tun_out_t == tun_out_h) r = 0;
        else {
            int n = tun_out_q[tun_out_t].len;
            if ((u64)n > b) n = (int)b;
            memcpy((void *)a, tun_out_q[tun_out_t].data, (u64)n);
            tun_out_t = (tun_out_t + 1) % TUN_Q;
            r = n;
        }
    } else r = -C_EINVAL;
    irq_restore(f);
    return r;
}

/* cable (or WiFi) when it is connected, else the mobile network if it is there */
static void net_pick_link(void) {
    int base_up, want;
    if (!on_tun && !tun_link()) return;
    base_up = on_tun ? (have_base && base_nic.link()) : (have_nic && nic.link());
    want = tun_link() && !base_up;
    if (want && !on_tun) {
        base_nic = nic; have_base = have_nic;
        if (!waiting) waiting = kmalloc(sizeof(Waiting) * WAITING);
        memset(&nic, 0, sizeof(nic));
        memcpy(nic.name, "Mobile network (modem)", 23);
        nic.send = tun_send; nic.recv = tun_recv; nic.link = tun_link;
        have_nic = 1; on_tun = 1;
        my_ip = tun_ip; my_mask = 0xFFFFFFFF; my_gw = tun_peer; my_dns = tun_dns ? tun_dns : 0x08080808;
        if (conf.dns) my_dns = conf.dns;
        dhcp_phase = 0; net_state = NET_UP; link_was = 1;
        klog(have_base ? "Net: no cable connection -- using the mobile network" : "Net: using the mobile network");
    } else if (!want && on_tun) {
        on_tun = 0;
        nic = base_nic; have_nic = have_base;
        my_ip = 0; dhcp_phase = 0; net_state = have_nic ? NET_NOLINK : NET_NONE; link_was = 0;
        klog(base_up ? "Net: the cable is back -- leaving the mobile network" : "Net: the mobile network is gone");
    }
}

static int net_lock;
static u64 link_checked;

void net_service(void) {
    u64 f;
    int n, k;
    wifi_service();
    f = irq_save();
    if (net_lock) { irq_restore(f); return; }
    net_lock = 1;
    net_pick_link();
    if (!have_nic) { net_lock = 0; irq_restore(f); return; }
    for (k = 0; k < 128 && (n = nic.recv(frame_in)) != 0; k++) {
        if (n < 14) continue;
        rx_count++;
        cap_add(frame_in, n, 0);
        if (get16(frame_in + 12) == 0x0806) arp_in(frame_in + 14, n - 14);
        else if (get16(frame_in + 12) == 0x0800) ip_in(frame_in + 14, n - 14);
    }
    if (!on_tun && ticks - link_checked >= 500) {
        int up = nic.link();
        link_checked = ticks;
        if (up && !link_was) { klog(nic_is_wifi ? "Net: WiFi connected" : "Net: cable connected"); net_address_start(); }
        if (!up && link_was) {
            klog(nic_is_wifi ? "Net: WiFi lost" : "Net: cable unplugged");
            net_state = NET_NOLINK; dhcp_phase = 0; my_ip = 0;
        }
        link_was = up;
    }
    {   /* no address after 10 s: write down what the card is doing (for the next try) */
        static int told;
        if (!told && net_state != NET_UP && ticks > 12000) {
            told = 1;
            klog("Net: still no address (state %d, link %d, %lu in, %lu out)", net_state, nic.link(), rx_count, tx_count);
            if (rt_base)
                klog("Net: RTL cmd %02x phy %02x txcfg %08x rxcfg %08x isr %08x cplus %04x tx0 %08x rx0 %08x rx1 %08x",
                     R8(rt_base, 0x37), R8(rt_base, 0x6C), R32(rt_base, 0x40), R32(rt_base, 0x44),
                     rt_8125 ? R32(rt_base, 0x3C) : R16(rt_base, 0x3E), R16(rt_base, 0xE0),
                     rt_tx[0].opts1, rt_rx[0].opts1, rt_rx[1].opts1);
            if (e_base)
                klog("Net: Intel status %08x rctl %08x TDH %u TDT %u RDH %u RDT %u",
                     R32(e_base, 8), R32(e_base, 0x100), R32(e_base, 0x3810), R32(e_base, 0x3818), R32(e_base, 0x2810), R32(e_base, 0x2818));
        }
    }
    dhcp_tick();
    if (net_state == NET_UP) { dns_tick(); tcp_tick(); }
    net_lock = 0;
    irq_restore(f);
}

/* the desktop loop should come back soon? */
int net_busy(void) {
    if (!have_nic) return 0;
    if (net_state == NET_DHCP) return 1;
    for (int i = 0; i < TCP_MAX; i++) if (tcps[i].state) return 1;
    for (int i = 0; i < 16; i++) if (dns_tab[i].state == DNS_ASKING) return 1;
    return 0;
}

void net_info(CNetInfo *o) {
    memset(o, 0, sizeof(*o));
    o->wifi = nic_is_wifi;
    o->state = !have_nic ? 0 : net_state;
    o->ip = my_ip; o->mask = my_mask; o->gateway = my_gw; o->dns = my_dns;
    memcpy(o->mac, nic.mac, 6);
    memcpy(o->card, nic.name, sizeof(o->card));
    o->rx = rx_count; o->tx = tx_count;
    o->zone = fw_zone(); o->blocked = fw_blocked;
    o->lte = on_tun;
}

/* The device manager (hardware.c) starts the cable card (net_card_start);
   then this sets up the network on it */
void net_init(void) {
    if (!have_nic) { net_state = NET_NONE; return; }
    waiting = kmalloc(sizeof(Waiting) * WAITING);
    net_state = NET_NOLINK;
    klog("Net: %s, MAC %02x:%02x:%02x:%02x:%02x:%02x", nic.name, nic.mac[0], nic.mac[1], nic.mac[2],
         nic.mac[3], nic.mac[4], nic.mac[5]);
}

/* A cable card found without PCI (Pi 5: gem.c), before net_init */
void net_add_cable(const char *name, const u8 *mac, int (*send)(const void *, int), int (*recv)(u8 *), int (*link)(void)) {
    if (have_nic) return;
    memset(&nic, 0, sizeof(nic));
    for (int i = 0; name[i] && i < (int)sizeof(nic.name) - 1; i++) nic.name[i] = name[i];
    memcpy(nic.mac, mac, 6);
    nic.send = send; nic.recv = recv; nic.link = link;
    have_nic = 1;
}

/* The WiFi (wifi.c) joined a network: from now on it is the network card
   (a cable card without a cable stays unused). */
/* a cable is in and works (then the WiFi need not join by itself) */
int net_cable_up(void) { return have_nic && !nic_is_wifi && link_was; }

void net_use_wifi(const char *name, const u8 *mac, int (*send)(const void *, int), int (*recv)(u8 *), int (*link)(void)) {
    u64 f = irq_save();
    if (on_tun) {                                   /* the modem is in use: the WiFi waits as the card to go back to */
        memset(&base_nic, 0, sizeof(base_nic));
        for (int i = 0; name[i] && i < (int)sizeof(base_nic.name) - 1; i++) base_nic.name[i] = name[i];
        memcpy(base_nic.mac, mac, 6);
        base_nic.send = send; base_nic.recv = recv; base_nic.link = link;
        have_base = 1; nic_is_wifi = 1;
        irq_restore(f);
        return;
    }
    memset(&nic, 0, sizeof(nic));
    for (int i = 0; name[i] && i < (int)sizeof(nic.name) - 1; i++) nic.name[i] = name[i];
    memcpy(nic.mac, mac, 6);
    nic.send = send; nic.recv = recv; nic.link = link;
    have_nic = 1;
    nic_is_wifi = 1;
    net_state = NET_NOLINK; dhcp_phase = 0; my_ip = 0;
    link_was = 0; link_checked = 0;
    klog("Net: using the WiFi (%s)", name);
    irq_restore(f);
}

/* counters for "wifi debug": where do packets get lost? */
int net_debug_text(char *out, int max, int n) {
    ArpEntry *e = my_gw ? arp_find(my_gw) : 0;
    int w = 0;
    for (int i = 0; waiting && i < WAITING; i++) if (waiting[i].len) w++;
    n = format_add(out, max, n, "Colibri: %lu in (IP %lu, for me %lu, ARP %lu, ping %lu, TCP %lu), %lu out\n",
                rx_count, dbg_ip_in, dbg_ip_mine, dbg_arp_in, dbg_icmp_in, dbg_tcp_in, tx_count);
    n = format_add(out, max, n, "Name questions (DNS): %lu asked, %lu answers; router address %s", dbg_dns_out, dbg_dns_in,
                e ? "known" : "NOT known (no ARP answer)");
    if (e) n = format_add(out, max, n, " %02x:%02x:%02x:%02x:%02x:%02x", e->mac[0], e->mac[1], e->mac[2], e->mac[3], e->mac[4], e->mac[5]);
    n = format_add(out, max, n, "; %d packets waiting; my MAC %02x:%02x:%02x:%02x:%02x:%02x\n", w,
                nic.mac[0], nic.mac[1], nic.mac[2], nic.mac[3], nic.mac[4], nic.mac[5]);
    return n;
}
