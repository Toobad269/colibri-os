/* Colibri Lite -- PC parts that every PC has: the serial port (COM1) for
   the log and the clock on the mainboard (CMOS). */
#include "kernel.h"

/* --- Serial port (COM1) ------------------------------------------------- */
static int serial_present;

void serial_init(void) {
    outb(0x3F9, 0);
    outb(0x3FB, 0x80);
    outb(0x3F8, 1);             /* 115200 baud */
    outb(0x3F9, 0);
    outb(0x3FB, 3);
    outb(0x3FA, 0xC7);
    outb(0x3FC, 3);
    serial_present = inb(0x3FD) != 0xFF;
}

void serial_putc(char c) {
    int i;
    if (!serial_present) return;
    for (i = 0; i < 20000 && !(inb(0x3FD) & 0x20); i++) ;
    outb(0x3F8, c);
}

/* --- Clock on the mainboard (CMOS) -------------------------------------- */
static int cmos_read(int r) { outb(0x70, r); return inb(0x71); }

int rtc_kept(void) { return 1; }               /* the PC's clock runs on its battery */
void rtc_set_floor(i64 utc) { (void)utc; }
void rtc_read(Time *t) {
    int i, bcd;
    Time a;
    /* Read the same value twice so we never read in the middle of an update */
    for (i = 0; i < 5; i++) {
        while (cmos_read(0x0A) & 0x80) ;
        a.second = cmos_read(0); a.minute = cmos_read(2); a.hour = cmos_read(4);
        a.day = cmos_read(7); a.month = cmos_read(8); a.year = cmos_read(9);
        while (cmos_read(0x0A) & 0x80) ;
        if (a.second == cmos_read(0) && a.minute == cmos_read(2)) break;
    }
    bcd = !(cmos_read(0x0B) & 4);
#define BCD(v) (bcd ? ((v) & 15) + ((v) >> 4) * 10 : (v))
    t->second = BCD(a.second);
    t->minute = BCD(a.minute);
    t->hour = BCD(a.hour & 0x7F);
    if (!(cmos_read(0x0B) & 2) && (a.hour & 0x80)) t->hour = (t->hour % 12) + 12;
    t->day = BCD(a.day);
    t->month = BCD(a.month);
    t->year = 2000 + BCD(a.year);
#undef BCD
}

/* --- the chip's secret (vault.c) -------------------------------------------
   PCs have no such chip. QEMU's fw_cfg: a file "opt/colibri/chip" given to the
   emulator stands in for it (tools/run.py: COLIBRI_CHIP=file). Real PCs answer nothing. */
/* --- PCI configuration space (the old port way, enough for every PC) ------ */
u32 pci_read(int bus, int dev, int fn, int off) {
    outl(0xCF8, 0x80000000u | (bus << 16) | (dev << 11) | (fn << 8) | (off & 0xFC));
    return inl(0xCFC);
}
void pci_write(int bus, int dev, int fn, int off, u32 v) {
    outl(0xCF8, 0x80000000u | (bus << 16) | (dev << 11) | (fn << 8) | (off & 0xFC));
    outl(0xCFC, v);
}

/* --- Storage for fat.c: the PC saves on the USB stick it started from --- */
int blk_find(int nth) { return usb_disk_find(nth); }
int blk_read(int id, u64 lba, u32 count, void *buf) { return usb_disk_read(id, lba, count, buf); }
int blk_write(int id, u64 lba, u32 count, const void *buf) { return usb_disk_write(id, lba, count, buf); }
u32 blk_size(int id) { return usb_disk_block_size(id); }
void boot_files_load(void) {}                /* the PC reads the stick with fat.c itself */

/* --- Memory for devices: on a PC caches and devices agree, addresses are the same */
u64 dma_bus_offset;
void *dma_alloc(int pages) {
    u64 a = pages_alloc((u64)pages);
    if (a) memset((void *)a, 0, (u64)pages * PAGE_SIZE);
    return (void *)a;
}
void dma_free(void *p, int pages) { if (p) pages_free((u64)p, (u64)pages); }

/* the PC's power button reaches us through ACPI events: not read yet */
int arch_power_button(void) { return 0; }
int arch_gpio(int op, int pin, int val) { (void)op; (void)pin; (void)val; return -C_ENODEV; }   /* a PC has no header */
int arch_i2c(int addr, const u8 *w, int wl, u8 *r, int rl) { (void)addr; (void)w; (void)wl; (void)r; (void)rl; return -C_ENODEV; }

/* a PC has no chip secret Colibri can burn (the Pi 5's OTP): status only */
int arch_chip_status(void) { u8 k[64]; int n = arch_chip_secret(k, sizeof(k)); for (int i = 0; i < 64; i++) k[i] = 0; return n >= 16 ? 1 : 0; }
int arch_chip_burn(void) { return -C_ENOSYS; }
int arch_chip_count(void) { return -1; }        /* a PC has no lockdown count in a chip */
int arch_chip_count_add(void) { return -C_ENOSYS; }
int arch_chip_secret(u8 *out, int max) {
    u8 sig[4];
    u32 count;
    outw(0x510, 0);
    for (int i = 0; i < 4; i++) sig[i] = inb(0x511);
    if (memcmp(sig, "QEMU", 4)) return 0;
    outw(0x510, 0x19);
    count = 0;
    for (int i = 0; i < 4; i++) count = count << 8 | inb(0x511);
    for (u32 e = 0; e < count && e < 64; e++) {
        u32 size = 0;
        u16 sel = 0;
        char name[57];
        for (int i = 0; i < 4; i++) size = size << 8 | inb(0x511);
        for (int i = 0; i < 2; i++) sel = (u16)(sel << 8 | inb(0x511));
        inb(0x511); inb(0x511);
        for (int i = 0; i < 56; i++) name[i] = (char)inb(0x511);
        name[56] = 0;
        if (!strcmp(name, "opt/colibri/chip") && size >= 16) {
            int n = (int)size > max ? max : (int)size;
            outw(0x510, sel);
            for (int i = 0; i < n; i++) out[i] = inb(0x511);
            klog("Vault: chip secret found (the emulator's pretend chip)");
            return n;
        }
    }
    return 0;
}

/* --- the kernel's own code (nls.c watches it) --------------------------------
   UEFI loaded us as a PE file: walk back from this function to its "MZ" header,
   then find the .text section in its table. */
const u8 *arch_kernel_code(u64 *len) {
    u64 p = (u64)&arch_kernel_code & ~0xFFFull;
    for (int i = 0; i < 8192; i++, p -= 0x1000) {
        const u8 *b = (const u8 *)p;
        u32 pe;
        if (b[0] != 'M' || b[1] != 'Z') continue;
        pe = *(const u32 *)(b + 0x3C);
        if (pe > 0x800 || b[pe] != 'P' || b[pe + 1] != 'E') continue;
        u16 sections = *(const u16 *)(b + pe + 6), opt = *(const u16 *)(b + pe + 20);
        const u8 *s = b + pe + 24 + opt;
        for (int k = 0; k < sections; k++, s += 40)
            if (!memcmp(s, ".text", 6)) {
                *len = *(const u32 *)(s + 8);
                return b + *(const u32 *)(s + 12);
            }
        return 0;
    }
    return 0;
}
