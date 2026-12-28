/* Colibri Lite -- the SD card on the Raspberry Pi 5 / 4 (SD Host Controller).

   Both Pis talk to the SD card slot through a standard "SD Host Controller"
   (SDHCI): registers for one command, its answer and a small data window.
   This driver uses it the simplest way that works everywhere: no DMA, no
   interrupts, the processor copies every 512-byte block through the data
   window (fast enough for saving files and the log). Written from the SD
   Association's "Physical Layer Simplified Specification" and "SD Host
   Controller Simplified Specification".

   fat.c asks for "USB disks" (the PC version saves to a USB stick). On
   ARM the SD card answers under those names, so fat.c stays as it is and
   writes \COLIBRI\SYSTEM\LOG.TXT and the user's changes onto the SD card.

   Safety: the card is only read until fat.c finds a FAT32 part with a
   COLIBRI folder; fat.c only ever writes inside that folder (and the FAT).

   Voltages: after the Pi's firmware loaded us from the card, the card may
   already run its signals at 1.8 V (fast modes). A card only goes back to
   3.3 V when its power is switched off, which this driver does not do. So
   it keeps the signal voltage the firmware left and talks slowly (25 MHz),
   which is allowed at both voltages without any tuning. */
#include "kernel.h"

/* registers (offsets from the controller's base) */
#define SD_BLOCK      0x04    /* block size (low 16 bits), block count (high 16) */
#define SD_ARG        0x08
#define SD_CMD        0x0C    /* transfer mode (low 16 bits), command (high 16) */
#define SD_RESP0      0x10
#define SD_DATA       0x20
#define SD_PRESENT    0x24
#define SD_CTRL       0x28    /* host control 1 (byte 0), power (byte 1) */
#define SD_CLOCK      0x2C    /* clock (low 16 bits), timeout (byte 2), reset (byte 3) */
#define SD_STATUS     0x30    /* normal status (low 16), errors (high 16); writing 1 clears */
#define SD_STATUS_ON  0x34
#define SD_SIGNAL_ON  0x38
#define SD_CTRL2      0x3C    /* host control 2 in the high 16 bits */
#define SD_CAPS       0x40
#define SD_VERSION    0xFC    /* specification version in bits 16..23 */

#define ST_CMD_DONE   (1u << 0)
#define ST_DATA_DONE  (1u << 1)
#define ST_WRITE_OK   (1u << 4)
#define ST_READ_OK    (1u << 5)
#define ST_ERROR      (1u << 15)

/* answer types: 48 bits with CRC and index check, the same with busy, 136 bits, 48 bits plain */
#define R_NONE  0x00
#define R1      0x1A
#define R1B     0x1B
#define R2      0x09
#define R3      0x02
#define DATA    0x20

static u64 sd_base;
static int sd_state;                   /* 0 = not tried, 1 = ready, -1 = none */
static int sd_high;                    /* SDHC/SDXC: block numbers; old cards: byte numbers */
static u32 sd_rca;                     /* the card's address on the bus */
static u32 sd_base_hz;
static int sd_version;                 /* 0 = spec 1.0, 1 = 2.0, 2 = 3.0 and later */
static const char *sd_why = "";

static u32 sd_rd(u32 r) { return mmio_read32(sd_base + r); }
static void sd_wr(u32 r, u32 v) { mmio_write32(sd_base + r, v); }   /* always 32 bits: some controllers need it */

static u64 sd_us(void) {
    u64 f = sysreg_read(cntfrq_el0);
    if (!f) f = 54000000;
    return arch_cycles() / (f / 1000000);
}
static void sd_wait_us(u64 us) { u64 end = sd_us() + us; while (sd_us() < end) arch_relax(); }

/* reset parts of the controller: 1 = everything, 2 = command line, 4 = data lines */
static int sd_reset(u32 what) {
    u64 end = sd_us() + 100000;
    sd_wr(SD_CLOCK, sd_rd(SD_CLOCK) | what << 24);
    while (sd_rd(SD_CLOCK) & what << 24) if (sd_us() > end) return -1;
    return 0;
}

/* the card's clock: as fast as allowed but not above hz */
static int sd_clock(u32 hz) {
    u32 c = sd_rd(SD_CLOCK) & 0xFFFF0000u, div;
    u64 end;
    sd_wr(SD_CLOCK, c);                                    /* clock off */
    if (sd_version >= 2) {                                 /* base / (2 * div), div up to 1023 */
        div = (sd_base_hz + 2 * hz - 1) / (2 * hz);
        if (div > 1023) div = 1023;
        c |= (div & 0xFF) << 8 | ((div >> 8) & 3) << 6;
    } else {                                               /* base / (2 * div), div a power of two */
        for (div = 1; div < 128 && sd_base_hz / (2 * div) > hz; div <<= 1) ;
        c |= div << 8;
    }
    sd_wr(SD_CLOCK, c | 1);                                /* inner clock on */
    end = sd_us() + 100000;
    while (!(sd_rd(SD_CLOCK) & 2)) if (sd_us() > end) return -1;
    sd_wr(SD_CLOCK, c | 1 | 4);                            /* to the card */
    sd_wait_us(2000);
    return 0;
}

/* one command; 0 = answered without error. resp gets the first answer word. */
static int sd_command(u32 index, u32 type, u32 arg, u32 mode, u32 *resp) {
    u64 end = sd_us() + 500000;
    u32 busy = 1 | ((type & DATA) || type == R1B ? 2 : 0), s;
    while (sd_rd(SD_PRESENT) & busy) if (sd_us() > end) { sd_why = "stays busy"; return -1; }
    sd_wr(SD_STATUS, 0xFFFFFFFFu);
    sd_wr(SD_ARG, arg);
    sd_wr(SD_CMD, (index << 8 | type) << 16 | mode);
    end = sd_us() + 500000;
    for (;;) {
        s = sd_rd(SD_STATUS);
        if (s & ST_ERROR) {
            sd_wr(SD_STATUS, 0xFFFFFFFFu);
            sd_reset(2);
            if (type & DATA) sd_reset(4);
            sd_why = s & 0x10000 ? "no answer" : "answer garbled";
            return -1;
        }
        if (s & ST_CMD_DONE) break;
        if (sd_us() > end) { sd_reset(2); sd_why = "no answer (timeout)"; return -1; }
    }
    sd_wr(SD_STATUS, ST_CMD_DONE);
    if (resp) *resp = sd_rd(SD_RESP0);
    if (type == R1B) {                                     /* wait until the card is no longer busy */
        end = sd_us() + 1000000;
        while (!(sd_rd(SD_STATUS) & (ST_DATA_DONE | ST_ERROR)) && (sd_rd(SD_PRESENT) & 2))
            if (sd_us() > end) break;
        sd_wr(SD_STATUS, ST_DATA_DONE);
    }
    return 0;
}

static int sd_app(u32 index, u32 type, u32 arg, u32 *resp) {
    return sd_command(55, R1, sd_rca << 16, 0, 0) < 0 ? -1 : sd_command(index, type, arg, 0, resp);
}

/* the whole start: controller, then the card from the beginning (CMD0) */
static int sd_start(int low_volt) {
    u32 caps, r = 0, ocr = 0, v2;
    u64 end;
    if (sd_reset(1) < 0) { sd_why = "controller does not reset"; return -1; }
    sd_version = (sd_rd(SD_VERSION) >> 16) & 0xFF;
    caps = sd_rd(SD_CAPS);
    sd_base_hz = (sd_version >= 2 ? (caps >> 8) & 0xFF : (caps >> 8) & 0x3F) * 1000000;
    if (!sd_base_hz) sd_base_hz = 100000000;
    sd_wr(SD_CTRL, 0x0F00);                                /* card power on, 3.3 V supply, 1 data line */
    sd_wait_us(10000);
    if (!(sd_rd(SD_PRESENT) & (1u << 16)))                 /* the Pi wires "card inside" elsewhere: say yes */
        sd_wr(SD_CTRL, sd_rd(SD_CTRL) | 0xC0);
    if (sd_version >= 2) sd_wr(SD_CTRL2, low_volt ? 8u << 16 : 0);   /* signals at 1.8 V or 3.3 V, plain speed */
    sd_wait_us(5000);
    sd_wr(SD_STATUS_ON, 0x03FF00FF);                       /* show these in SD_STATUS ... */
    sd_wr(SD_SIGNAL_ON, 0);                                /* ... but no interrupts */
    sd_wr(SD_CLOCK, (sd_rd(SD_CLOCK) & 0xFF00FFFFu) | 0x0E << 16);   /* longest data timeout */
    if (sd_clock(400000) < 0) { sd_why = "clock does not start"; return -1; }

    sd_rca = 0;
    sd_command(0, R_NONE, 0, 0, 0);                        /* everybody back to the start */
    sd_wait_us(2000);
    v2 = sd_command(8, R1, 0x1AA, 0, &r) == 0 && (r & 0xFFF) == 0x1AA;   /* "2.0 card, 2.7-3.6 V?" */
    end = sd_us() + 1500000;
    for (;;) {                                             /* wait until the card is ready */
        if (sd_app(41, R3, (v2 ? 0x40000000u : 0) | 0x00FF8000u, &ocr) < 0) return -1;
        if (ocr & 0x80000000u) break;
        if (sd_us() > end) { sd_why = "card never ready"; return -1; }
        sd_wait_us(10000);
    }
    sd_high = (ocr >> 30) & 1;
    if (sd_command(2, R2, 0, 0, 0) < 0) return -1;         /* its name (not needed) */
    if (sd_command(3, R1, 0, 0, &r) < 0) return -1;        /* its address */
    sd_rca = r >> 16;
    if (sd_command(7, R1B, sd_rca << 16, 0, 0) < 0) return -1;   /* select it */
    if (sd_clock(25000000) < 0) return -1;
    if (sd_app(6, R1, 2, 0) == 0)                          /* 4 data lines */
        sd_wr(SD_CTRL, sd_rd(SD_CTRL) | 2);
    if (sd_command(16, R1, 512, 0, 0) < 0) return -1;      /* blocks of 512 bytes */
    return 0;
}

static int sd_init(void) {
    static const char *const kinds[] = { "brcm,bcm2712-sdhci", "brcm,bcm2711-emmc2", "brcm,sdhci-brcmstb",
                                         "brcm,bcm2835-sdhci", "arasan,sdhci-5.1", 0 };
    u64 size;
    for (int k = 0; kinds[k]; k++)
        for (int n = fdt_find_compatible(kinds[k], -1); n >= 0; n = fdt_find_compatible(kinds[k], n)) {
            u32 ctrl2;
            int len;
            if (fdt_prop(n, "non-removable", &len)) continue;   /* the Wi-Fi chip or soldered-on memory: not ours */
            if (!fdt_enabled(n) || !fdt_reg(n, 0, &sd_base, &size)) continue;
            ctrl2 = sd_rd(SD_CTRL2) >> 16;                 /* what the firmware left: 1.8 V signals? */
            if (sd_start(ctrl2 & 8) == 0 || sd_start(!(ctrl2 & 8)) == 0) {
                klog("SD card: ready (%s, %s, controller %s)", sd_high ? "SDHC/SDXC" : "SDSC",
                     sd_rd(SD_CTRL2) & (8u << 16) ? "1.8 V signals" : "3.3 V signals", fdt_name(n));
                return 1;
            }
            klog("SD card: not usable at %s (%s)", fdt_name(n), sd_why);
        }
    sd_base = 0;
    return 0;
}

/* count blocks from lba; write = 1 to write. 0 = done. */
static int sd_transfer(u64 lba, u32 count, u8 *buf, int write) {
    while (count) {
        u32 n = count > 256 ? 256 : count, s, mode;
        u64 end;
        mode = (n > 1 ? 1u << 5 | 1u << 2 : 0) | 1u << 1 | (write ? 0 : 1u << 4);   /* several (auto stop), count, direction */
        sd_wr(SD_BLOCK, n << 16 | 512);
        if (sd_command(write ? (n > 1 ? 25 : 24) : (n > 1 ? 18 : 17), R1 | DATA,
                       (u32)(sd_high ? lba : lba * 512), mode, 0) < 0) return -1;
        for (u32 b = 0; b < n; b++) {
            u32 want = write ? ST_WRITE_OK : ST_READ_OK;
            end = sd_us() + 1000000;
            while (!((s = sd_rd(SD_STATUS)) & (want | ST_ERROR))) if (sd_us() > end) { s = ST_ERROR; break; }
            if (s & ST_ERROR) { sd_why = "data error"; goto fail; }
            sd_wr(SD_STATUS, want);
            for (int i = 0; i < 128; i++, buf += 4) {      /* byte by byte: buf may be unaligned */
                if (write) sd_wr(SD_DATA, (u32)buf[0] | (u32)buf[1] << 8 | (u32)buf[2] << 16 | (u32)buf[3] << 24);
                else {
                    u32 v = sd_rd(SD_DATA);
                    buf[0] = v; buf[1] = v >> 8; buf[2] = v >> 16; buf[3] = v >> 24;
                }
            }
        }
        end = sd_us() + 2000000;
        while (!((s = sd_rd(SD_STATUS)) & (ST_DATA_DONE | ST_ERROR))) if (sd_us() > end) { s = ST_ERROR; break; }
        if (s & ST_ERROR) { sd_why = "did not finish"; goto fail; }
        sd_wr(SD_STATUS, 0xFFFFFFFFu);
        lba += n;
        count -= n;
    }
    return 0;
fail:
    sd_wr(SD_STATUS, 0xFFFFFFFFu);
    sd_reset(2);
    sd_reset(4);
    if (!write) sd_command(12, R1B, 0, 0, 0);              /* stop a half-done transfer */
    return -1;
}

/* --- What fat.c calls: the Pi saves on its SD card -- or, without one, on the
   USB stick it started from (usb.c). id 0 = SD card, 1 = USB stick. ---------- */
static int blk_usb = -1;

int blk_find(int nth) {
    if (nth) return -1;
    if (!sd_state) sd_state = sd_init() ? 1 : -1;
    if (sd_state > 0) return 0;
    if (blk_usb < 0) blk_usb = usb_disk_find(0);
    return blk_usb >= 0 ? 1 : -1;
}

static int sd_io(int id, u64 lba, u32 count, u8 *buf, int write) {
    u64 f;
    int r;
    if (id || sd_state <= 0) return -1;
    f = irq_save();                                       /* one job at a time */
    r = sd_transfer(lba, count, buf, write);
    if (r < 0) r = sd_transfer(lba, count, buf, write);   /* once more */
    irq_restore(f);
    if (r < 0) klog("SD card: %s of block %lu failed (%s)", write ? "writing" : "reading", lba, sd_why);
    return r;
}

int blk_read(int id, u64 lba, u32 count, void *buf) {
    return id == 1 ? usb_disk_read(blk_usb, lba, count, buf) : sd_io(id, lba, count, (u8 *)buf, 0);
}
int blk_write(int id, u64 lba, u32 count, const void *buf) {
    return id == 1 ? usb_disk_write(blk_usb, lba, count, buf) : sd_io(id, lba, count, (u8 *)buf, 1);
}
u32 blk_size(int id) { return id == 1 ? usb_disk_block_size(blk_usb) : 512; }
