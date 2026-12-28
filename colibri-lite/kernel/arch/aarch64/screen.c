/* Colibri Lite -- finding a screen on ARM64, before the MMU is on.
   Three ways, tried in this order:
   1. "simple-framebuffer" in the device tree: the firmware has already set
      up a picture in memory and says where (address, size, line length).
   2. QEMU's "ramfb": we pick the memory and tell QEMU through its fw_cfg
      interface (only in the emulator).
   3. The Raspberry Pi's VideoCore mailbox: we ask the firmware for a
      picture ("property" messages: size, 32 bits per pixel, allocate).
   This runs with the MMU off on purpose: the mailbox and fw_cfg read our
   messages straight from memory, and with no cache nothing is stale. */
#include "kernel.h"

int fdt_find_compatible(const char *what, int from);
int fdt_reg(int node, int nr, u64 *addr, u64 *size);
const u8 *fdt_prop(int node, const char *name, int *len);
u32 fdt_prop_u32(int node, const char *name, u32 fallback);
int fdt_memory(int i, u64 *addr, u64 *size);
u64 fdt_dma_address(int node, u64 phys);
extern u64 fdt_address, fdt_total;
extern const char *screen_how;

static int scr_streq(const char *a, const char *b) { while (*a && *a == *b) { a++; b++; } return *a == *b; }

static int screen_simplefb(BootInfo *info) {
    int n = fdt_find_compatible("simple-framebuffer", -1), len;
    const u8 *fmt;
    u64 addr, size;
    if (n < 0 || !fdt_reg(n, 0, &addr, &size)) return 0;
    fmt = fdt_prop(n, "format", &len);
    if (!fmt) return 0;
    if (scr_streq((const char *)fmt, "a8r8g8b8") || scr_streq((const char *)fmt, "x8r8g8b8")) info->bgr = 1;
    else if (scr_streq((const char *)fmt, "a8b8g8r8") || scr_streq((const char *)fmt, "x8b8g8r8")) info->bgr = 0;
    else { klog("Screen: the firmware's picture has format %s (we need 32 bits per pixel)", fmt); return 0; }
    info->width = fdt_prop_u32(n, "width", 0);
    info->height = fdt_prop_u32(n, "height", 0);
    info->pitch = fdt_prop_u32(n, "stride", info->width * 4) / 4;
    if (!info->width || !info->height) return 0;
    info->fb_addr = addr;
    info->fb_size = size ? size : (u64)info->pitch * 4 * info->height;
    screen_how = "the firmware's picture (simple-framebuffer)";
    return 1;
}

/* --- QEMU ramfb through fw_cfg ------------------------------------------ */
static u16 bswap16(u16 v) { return (u16)(v << 8 | v >> 8); }
static u32 bswap32(u32 v) { return v << 24 | (v & 0xFF00) << 8 | (v >> 8 & 0xFF00) | v >> 24; }
static u64 bswap64(u64 v) { return (u64)bswap32((u32)v) << 32 | bswap32((u32)(v >> 32)); }

static struct { u32 control, length; u64 address; } fwcfg_dma __attribute__((aligned(16)));
static struct __attribute__((packed)) { u64 addr; u32 fourcc, flags, width, height, stride; } ramfb_cfg __attribute__((aligned(16)));

static int screen_ramfb(BootInfo *info) {
    int n = fdt_find_compatible("qemu,fw-cfg-mmio", -1);
    u64 base, size, a, s, fb = 0;
    u32 count, select = 0;
    const u32 w = 1280, h = 800;
    if (n < 0 || !fdt_reg(n, 0, &base, &size)) return 0;
    *(volatile u16 *)(base + 8) = bswap16(0x19);              /* the list of files */
    count = 0;
    for (int i = 0; i < 4; i++) count = count << 8 | mmio_read8(base);
    for (u32 i = 0; i < count && i < 256; i++) {
        u8 e[64];
        for (int k = 0; k < 64; k++) e[k] = mmio_read8(base);
        if (scr_streq((const char *)e + 8, "etc/ramfb")) select = (u32)e[4] << 8 | e[5];
    }
    if (!select) return 0;                                    /* QEMU without "-device ramfb" */
    /* memory for the picture: high up in the first memory range, away from what QEMU put there */
    if (!fdt_memory(0, &a, &s)) return 0;
    fb = (a + s - (u64)w * h * 4 - 0x200000) & ~0x1FFFFFull;
    if (fb < fdt_address + fdt_total && fdt_address < fb + (u64)w * h * 4) return 0;
    ramfb_cfg.addr = bswap64(fb);
    ramfb_cfg.fourcc = bswap32(0x34325258);                   /* "XR24": 32 bits, x r g b */
    ramfb_cfg.flags = 0;
    ramfb_cfg.width = bswap32(w);
    ramfb_cfg.height = bswap32(h);
    ramfb_cfg.stride = bswap32(w * 4);
    fwcfg_dma.control = bswap32(select << 16 | 0x08 | 0x10);  /* select + write */
    fwcfg_dma.length = bswap32(sizeof(ramfb_cfg));
    fwcfg_dma.address = bswap64((u64)&ramfb_cfg);
    dsb();
    *(volatile u64 *)(base + 16) = bswap64((u64)&fwcfg_dma);
    for (int i = 0; i < 1000000 && (bswap32(*(volatile u32 *)&fwcfg_dma.control) & ~1u); i++) ;
    if (bswap32(*(volatile u32 *)&fwcfg_dma.control) & 1) return 0;
    info->fb_addr = fb;
    info->fb_size = (u64)w * h * 4;
    info->width = w;
    info->height = h;
    info->pitch = w;
    info->bgr = 1;
    screen_how = "QEMU ramfb";
    return 1;
}

/* --- Raspberry Pi: VideoCore mailbox --------------------------------------- */
static u32 mbox_msg[64] __attribute__((aligned(16)));
static u64 mbox_base;
static int mbox_node;

/* send m on channel 8 (properties), wait for the answer; 1 = answered */
static int mbox_send(u32 *m) {
    u32 bus = (u32)fdt_dma_address(mbox_node, (u64)m);
    int i;
    dsb();
    for (i = 0; i < 1000000 && (mmio_read32(mbox_base + 0x38) & 0x80000000); i++) ;   /* write box full */
    mmio_write32(mbox_base + 0x20, (bus & ~15u) | 8);
    for (i = 0; i < 10000000; i++) {
        if (mmio_read32(mbox_base + 0x18) & 0x40000000) continue;                     /* read box empty */
        if ((mmio_read32(mbox_base + 0x00) & 15) == 8) break;
    }
    dsb();
    return m[1] == 0x80000000;
}
static int mbox_call(void) { return mbox_send(mbox_msg); }

/* The Pi 5's own secret for the vault: the 256-bit "customer private key" in the
   chip's OTP (one-time programmable; burned only by the arm step, docs/SECUREBOOT.md).
   Read through the firmware; all zero = not burned. With the MMU on, the message
   must lie in memory the VideoCore sees without our caches: dma_alloc. 1 = have it. */
int pi_otp_key(u8 out[32]) {
    u32 *m;
    int ok = 0, any = 0;
    if (mbox_node <= 0 && (mbox_node = fdt_find_compatible("brcm,bcm2835-mbox", -1)) < 0) return 0;
    if (!mbox_base && !fdt_reg(mbox_node, 0, &mbox_base, 0)) return 0;
    if (!(m = dma_alloc(1))) return 0;
    m[0] = 4 * 16; m[1] = 0;                         /* 16 words: header 2, tag 3 + 10, end 1 */
    m[2] = 0x00030081; m[3] = 40; m[4] = 0;          /* get customer OTP private key */
    m[5] = 0; m[6] = 8;                              /* from row 0, 8 rows of 32 bits */
    for (int i = 7; i < 16; i++) m[i] = 0;           /* the 8 key words, then the end tag */
    if (mbox_send(m) && (m[4] & 0x80000000)) {
        for (int i = 0; i < 8; i++) {
            u32 w = m[7 + i];
            any |= w != 0;
            out[4 * i] = (u8)w; out[4 * i + 1] = (u8)(w >> 8); out[4 * i + 2] = (u8)(w >> 16); out[4 * i + 3] = (u8)(w >> 24);
        }
        ok = any;
    }
    for (int i = 0; i < 16; i++) m[i] = 0;           /* the secret does not stay in the buffer */
    dma_free(m, 1);
    return ok;
}

/* Burn a new random 256-bit secret into the OTP private key rows (firmware tag 0x00038081,
   what Raspberry Pi's rpi-otp-private-key -w does). FOREVER: OTP bits never come back.
   Only when the rows are still empty; read back and compared. 0 = done. */
int pi_otp_burn(void) {
    u32 *m, key[8];
    u8 old[32], back[32];
    int ok = 0;
    if (mbox_node <= 0 && (mbox_node = fdt_find_compatible("brcm,bcm2835-mbox", -1)) < 0) return -C_ENOSYS;
    if (!mbox_base && !fdt_reg(mbox_node, 0, &mbox_base, 0)) return -C_ENOSYS;
    if (pi_otp_key(old)) { crypto_wipe(old, 32); return -C_EEXIST; }          /* burned already */
    if (!(m = dma_alloc(1))) return -C_ENOMEM;
    random_bytes(key, sizeof(key));
    m[0] = 4 * 16; m[1] = 0;
    m[2] = 0x00038081; m[3] = 40; m[4] = 0;          /* set customer OTP private key */
    m[5] = 0; m[6] = 8;                              /* from row 0, 8 rows */
    for (int i = 0; i < 8; i++) m[7 + i] = key[i];
    m[15] = 0;
    if (mbox_send(m) && (m[4] & 0x80000000) && pi_otp_key(back)) {
        ok = 1;
        for (int i = 0; i < 8; i++)
            if (back[4 * i] != (u8)key[i] || back[4 * i + 1] != (u8)(key[i] >> 8) ||
                back[4 * i + 2] != (u8)(key[i] >> 16) || back[4 * i + 3] != (u8)(key[i] >> 24)) ok = 0;
    }
    for (int i = 0; i < 16; i++) m[i] = 0;
    dma_free(m, 1);
    crypto_wipe(key, sizeof(key));
    crypto_wipe(back, sizeof(back));
    return ok ? 0 : -C_EFAULT;               /* the firmware did not take it, or it reads back wrong */
}

/* The chip's lockdown count: the 8 rows of "customer OTP" (firmware tags 0x00030021 read,
   0x00038021 write -- Raspberry Pi's documented interface, rows 36..43). Each burned bit is
   one; bits only ever go from 0 to 1, so the count can never go back. */
static int pi_otp_customer(int write, u32 rows[8]) {
    u32 *m;
    int ok;
    if (mbox_node <= 0 && (mbox_node = fdt_find_compatible("brcm,bcm2835-mbox", -1)) < 0) return 0;
    if (!mbox_base && !fdt_reg(mbox_node, 0, &mbox_base, 0)) return 0;
    if (!(m = dma_alloc(1))) return 0;
    m[0] = 4 * 16; m[1] = 0;
    m[2] = write ? 0x00038021 : 0x00030021; m[3] = 40; m[4] = 0;
    m[5] = 0; m[6] = 8;
    for (int i = 0; i < 8; i++) m[7 + i] = write ? rows[i] : 0;
    m[15] = 0;
    ok = mbox_send(m) && (m[4] & 0x80000000);
    if (ok && !write) for (int i = 0; i < 8; i++) rows[i] = m[7 + i];
    for (int i = 0; i < 16; i++) m[i] = 0;
    dma_free(m, 1);
    return ok;
}
int arch_chip_count(void) {
    u32 r[8];
    int n = 0;
    if (!pi_otp_customer(0, r)) return -1;
    for (int i = 0; i < 8; i++) for (u32 w = r[i]; w; w &= w - 1) n++;
    return n;
}
int arch_chip_count_add(void) {
    u32 r[8], back[8];
    int n = arch_chip_count();
    if (n < 0) return -C_ENOSYS;
    if (n >= 256 || !pi_otp_customer(0, r)) return -C_ENOSPC;
    r[n / 32] |= 1u << (n % 32);                     /* the next bit, in order */
    if (!pi_otp_customer(1, r) || !pi_otp_customer(0, back) || back[n / 32] != r[n / 32]) return -C_EFAULT;
    return 0;
}

static int screen_mailbox(BootInfo *info) {
    u32 w = 0, h = 0, *m = mbox_msg, k;
    u64 size;
    mbox_node = fdt_find_compatible("brcm,bcm2835-mbox", -1);
    if (mbox_node < 0 || !fdt_reg(mbox_node, 0, &mbox_base, &size)) return 0;
    /* 1. how big is the screen the firmware found? */
    k = 0;
    m[k++] = 0; m[k++] = 0;
    m[k++] = 0x40003; m[k++] = 8; m[k++] = 0; m[k++] = 0; m[k++] = 0;   /* get physical width/height */
    m[k++] = 0;
    m[0] = k * 4;
    if (mbox_call()) { w = m[5]; h = m[6]; }
    if (w < 320 || h < 200 || w > 7680 || h > 4320) { w = 1920; h = 1080; }
    /* 2. a picture of that size, 32 bits per pixel */
    k = 0;
    m[k++] = 0; m[k++] = 0;
    m[k++] = 0x48003; m[k++] = 8; m[k++] = 0; m[k++] = w; m[k++] = h;   /* physical size */
    m[k++] = 0x48004; m[k++] = 8; m[k++] = 0; m[k++] = w; m[k++] = h;   /* virtual size */
    m[k++] = 0x48005; m[k++] = 4; m[k++] = 0; m[k++] = 32;              /* depth */
    m[k++] = 0x48006; m[k++] = 4; m[k++] = 0; m[k++] = 0;               /* pixel order (0 = BGR in memory) */
    m[k++] = 0x40001; m[k++] = 8; m[k++] = 0; m[k++] = 4096; m[k++] = 0; /* allocate: address, size */
    m[k++] = 0x40008; m[k++] = 4; m[k++] = 0; m[k++] = 0;               /* bytes per line */
    m[k++] = 0;
    m[0] = k * 4;
    /* answers: m[5], m[6] size; m[15] depth; m[19] order; m[23], m[24] address, size; m[28] bytes per line */
    if (!mbox_call() || !m[23] || m[15] != 32) {
        klog("Screen: the mailbox gave no picture (answer %x, depth %u)", m[1], m[15]);
        return 0;
    }
    info->width = m[5];
    info->height = m[6];
    info->bgr = m[19] == 0;                                   /* BGR in memory = 0x00RRGGBB as a number */
    info->fb_addr = m[23];
    if ((info->fb_addr & 0xC0000000) == 0xC0000000) info->fb_addr &= 0x3FFFFFFF;   /* a VideoCore bus address */
    info->fb_size = m[24];
    info->pitch = m[28] ? m[28] / 4 : info->width;
    screen_how = "the VideoCore mailbox";
    return 1;
}

int screen_find(BootInfo *info) {
    return screen_simplefb(info) || screen_ramfb(info) || screen_mailbox(info);
}
