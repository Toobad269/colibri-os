/* gpio.c -- the 40-pin header of the Raspberry Pi 5 for programs: pins in and out, and I2C.

   The header's GPIO 0..27 belong to RP1 (bank 0). Register layout as in Raspberry Pi's Linux
   driver (drivers/pinctrl/pinctrl-rp1.c) and RP1's device tree (rp1.dtsi):
     io_bank0  0x400d0000   per pin: STATUS (+0), CTRL (+4), 8 bytes apart; FUNCSEL 5 = RIO
     sys_rio0  0x400e0000   OUT (+0), OE (+4), IN (+8); +0x2000 sets bits, +0x3000 clears them
     pads0     0x400f0000   per pin at +4 + 4 * pin: pull (bits 3:2), input on (6), output off (7)
   Only the pins named in config/colibri.conf (gpio_pins, i2c_pins) can be used -- fixed when
   Colibri is built. I2C is done by the processor itself on two pins ("bit-banging", about
   50 kHz): slow, but enough for sensors, and nothing to set up. */

static u64 gp_base;                         /* io_bank0 for the processor, 0 = no RP1 */
static u32 gp_mine;                         /* pins set up as plain pins by us */
static int gp_i2c_ready;

#define GP_CTRL(p)  (gp_base + 8 * (u64)(p) + 4)
#define GP_RIO      (gp_base + 0x10000)
#define GP_PAD(p)   (gp_base + 0x20000 + 4 + 4 * (u64)(p))
#define RIO_SET     0x2000
#define RIO_CLR     0x3000

void gpio_start(u64 rp1) {
    gp_base = rp1 ? rp1 + 0xd0000 : 0;
    if (gp_base) klog("GPIO: header pins ready for programs (config: gpio_pins, i2c_pins)");
}

static const int gp_allowed[] = CFG_GPIO_PINS;
static const int gp_i2c[] = CFG_I2C_PINS;
static int gp_listed(const int *list, int n, int p) { for (int i = 0; i < n; i++) if (list[i] == p) return 1; return 0; }

static u64 gp_us(void) {
    u64 f = sysreg_read(cntfrq_el0);
    if (!f) f = 54000000;
    return arch_cycles() / (f / 1000000);
}
static void gp_wait(u64 us) { u64 end = gp_us() + us; while (gp_us() < end) arch_relax(); }

/* a plain pin, read by RIO; pull: 0 none, 1 down, 2 up */
static void gp_setup(int p, int pull) {
    u32 pad = mmio_read32(GP_PAD(p)), ctrl = mmio_read32(GP_CTRL(p));
    pad = (pad & ~0xCCu) | 0x40 | (u32)(pull & 3) << 2;      /* input on, output allowed, pull */
    mmio_write32(GP_PAD(p), pad);
    ctrl = (ctrl & ~0x3F01Fu) | 5;                            /* FUNCSEL = RIO, no overrides */
    mmio_write32(GP_CTRL(p), ctrl);
    gp_mine |= 1u << p;
}
static void gp_dir(int p, int out) { mmio_write32(GP_RIO + 4 + (out ? RIO_SET : RIO_CLR), 1u << p); }
static void gp_out(int p, int v) { mmio_write32(GP_RIO + (v ? RIO_SET : RIO_CLR), 1u << p); }
static int gp_in(int p) { return (int)(mmio_read32(GP_RIO + 8) >> p) & 1; }

/* op 0: read -> 0/1;  op 1: mode (val 0 input, 1 input + pull-up, 2 input + pull-down,
   3 output low, 4 output high);  op 2: write (val 0/1, the pin becomes an output) */
int arch_gpio(int op, int pin, int val) {
    if (!gp_base) return -C_ENODEV;
    if (pin < 0 || pin > 27 || !gp_listed(gp_allowed, CFG_GPIO_PINS_COUNT, pin) || gp_listed(gp_i2c, CFG_I2C_PINS_COUNT, pin)) return -C_EPERM;
    if (op == 0) {
        if (!(gp_mine & (1u << pin))) { gp_setup(pin, 0); gp_dir(pin, 0); }
        return gp_in(pin);
    }
    if (op == 1) {
        if (val < 0 || val > 4) return -C_EINVAL;
        gp_setup(pin, val == 1 ? 2 : val == 2 ? 1 : 0);
        if (val >= 3) { gp_out(pin, val == 4); gp_dir(pin, 1); } else gp_dir(pin, 0);
        return 0;
    }
    if (op == 2) {
        if (!(gp_mine & (1u << pin))) gp_setup(pin, 0);
        gp_out(pin, val != 0);
        gp_dir(pin, 1);
        return 0;
    }
    return -C_EINVAL;
}

/* --- I2C on i2c_pins (SDA, SCL), open drain: "high" = let go (the pull-up pulls it up) --- */
#define I2C_HALF 10                         /* microseconds: about 50 kHz */
static void sda(int high) { gp_dir(gp_i2c[0], !high); }
static int scl(int high) {
    gp_dir(gp_i2c[1], !high);
    if (high) {                             /* a slow sensor may hold the clock low a while */
        u64 end = gp_us() + 2000;
        while (!gp_in(gp_i2c[1])) if (gp_us() > end) return -1;
    }
    return 0;
}
static int i2c_start(void) { sda(1); if (scl(1)) return -1; gp_wait(I2C_HALF); sda(0); gp_wait(I2C_HALF); scl(0); return 0; }
static void i2c_stop(void) { sda(0); gp_wait(I2C_HALF); scl(1); gp_wait(I2C_HALF); sda(1); gp_wait(I2C_HALF); }
static int i2c_byte_out(u8 b) {             /* 0 = the device answered (ACK) */
    for (int i = 7; i >= 0; i--) {
        sda((b >> i) & 1); gp_wait(I2C_HALF / 2);
        if (scl(1)) return -1;
        gp_wait(I2C_HALF); scl(0); gp_wait(I2C_HALF / 2);
    }
    sda(1); gp_wait(I2C_HALF / 2);
    if (scl(1)) return -1;
    int nack = gp_in(gp_i2c[0]);
    gp_wait(I2C_HALF); scl(0);
    return nack ? 1 : 0;
}
static int i2c_byte_in(int last) {
    int b = 0;
    sda(1);
    for (int i = 0; i < 8; i++) {
        gp_wait(I2C_HALF / 2);
        if (scl(1)) return -1;
        b = b << 1 | gp_in(gp_i2c[0]);
        gp_wait(I2C_HALF); scl(0);
    }
    sda(last); gp_wait(I2C_HALF / 2);     /* ACK (low) for more, NACK (high) after the last */
    if (scl(1)) return -1;
    gp_wait(I2C_HALF); scl(0); sda(1);
    return b;
}

/* write wl bytes, then (repeated start) read rl bytes; 0 = done, -C_EIO = no answer */
int arch_i2c(int addr, const u8 *w, int wl, u8 *r, int rl) {
    int ret = 0;
    if (!gp_base) return -C_ENODEV;
    if (CFG_I2C_PINS_COUNT != 2 || gp_i2c[0] < 0 || gp_i2c[0] > 27 || gp_i2c[1] < 0 || gp_i2c[1] > 27) return -C_EPERM;
    if (addr < 0x08 || addr > 0x77 || wl < 0 || rl < 0 || (!wl && !rl)) return -C_EINVAL;
    if (!gp_i2c_ready) {                    /* both pins: inputs, output value 0 (low when driven) */
        for (int i = 0; i < 2; i++) { gp_setup(gp_i2c[i], 2); gp_out(gp_i2c[i], 0); gp_dir(gp_i2c[i], 0); }
        gp_i2c_ready = 1;
    }
    u64 f = irq_save();                     /* the timing must not be broken up */
    if (wl) {
        if (i2c_start() || i2c_byte_out((u8)(addr << 1)) != 0) { ret = -C_EIO; goto done; }
        for (int i = 0; i < wl; i++) if (i2c_byte_out(w[i]) != 0) { ret = -C_EIO; goto done; }
    }
    if (rl) {
        if (i2c_start() || i2c_byte_out((u8)(addr << 1 | 1)) != 0) { ret = -C_EIO; goto done; }
        for (int i = 0; i < rl; i++) { int b = i2c_byte_in(i == rl - 1); if (b < 0) { ret = -C_EIO; goto done; } r[i] = (u8)b; }
    }
done:
    i2c_stop();
    irq_restore(f);
    return ret;
}
