/* Colibri Lite on the Pi 5 -- temperature and fan.

   Everything is set in config/colibri.conf (fan_*, overheat_temp) when Colibri is
   built: nothing running can change it (once the device is armed, not even a rebuild).

   Temperature: the chip's own sensor in the AVS monitor (BCM2712), as Linux reads it
   (drivers/thermal/broadcom/bcm2711_thermal.c): register 0x200, bits 0..9, valid when
   bit 10 or 16 is set; millidegrees = slope * value + offset, the two numbers from the
   device tree's cpu-thermal "coefficients" (Pi 5: -550 and 450000).

   Fan: the 4-pin fan socket, driven by RP1's PWM1 channel 3 on GPIO 45 (device tree
   "cooling_fan": period 41566 ns, inverted), as Linux does it (drivers/pwm/pwm-rp1.c,
   drivers/clk/clk-rp1.c): the PWM1 clock from the 50 MHz crystal, then range and duty.
   Its speed sensor: PWM1 + 0x3c ("rpm-offset"). */

#define AVS_TEMP        0x200
#define PWM_GLOBAL      0x000
#define PWM_CTRL(c)     (0x014 + (c) * 16)
#define PWM_RANGE(c)    (0x018 + (c) * 16)
#define PWM_DUTY(c)     (0x020 + (c) * 16)
#define PWM_INVERT      (1u << 3)
#define PWM_UPDATE      (1u << 31)
#define CLK_PWM1_CTRL   0x084
#define CLK_PWM1_INT    0x088
#define CLK_PWM1_FRAC   0x08c

static u64 avs, pwm;
static const int slope = -550, offset = 450000;  /* millidegrees: the Pi 5 device tree's cpu-thermal "coefficients" */
static int fan_ch = 3, fan_period = 41566, fan_invert = 1;
static int temp_mc = -1000000, fan_level = -1;  /* now: millidegrees, 0..100 % */
static u64 thermal_next;

int thermal_temp_tenths(void) { return temp_mc <= -1000000 ? -10000 : temp_mc / 100; }

static void thermal_read(void) {
    u32 v;
    if (!avs) return;
    v = mmio_read32(avs + AVS_TEMP);
    if (v & ((1u << 16) | (1u << 10))) temp_mc = slope * (int)(v & 0x3FF) + offset;
}

static void fan_set(int percent) {
    u32 range, duty;
    if (!pwm || percent == fan_level) return;
    fan_level = percent;
    range = (u32)fan_period / 20;                                   /* 50 MHz: 20 ns a step */
    duty = range * (u32)percent / 100;
    mmio_write32(pwm + PWM_DUTY(fan_ch), duty);
    mmio_write32(pwm + PWM_RANGE(fan_ch), range);
    mmio_write32(pwm + PWM_CTRL(fan_ch), (mmio_read32(pwm + PWM_CTRL(fan_ch)) & ~PWM_INVERT) | (fan_invert ? PWM_INVERT : 0));
    mmio_write32(pwm + PWM_GLOBAL, mmio_read32(pwm + PWM_GLOBAL) | (1u << fan_ch));
    mmio_write32(pwm + PWM_GLOBAL, mmio_read32(pwm + PWM_GLOBAL) | PWM_UPDATE);
}

/* how fast for this temperature: off below fan_on_temp, fan_min_speed there, full at
   fan_full_temp; it switches off only fan_hysteresis degrees below fan_on_temp */
static int fan_wanted(void) {
    int t = temp_mc / 1000, on = CFG_FAN_ON_TEMP, full = CFG_FAN_FULL_TEMP;
    if (!CFG_FAN_CONTROL) return 100;                           /* off in config: always full (safe) */
    if (temp_mc <= -1000000) return 100;                        /* no reading: full, to be safe */
    if (t >= full) return 100;
    if (t < on) return fan_level > 0 && t >= on - CFG_FAN_HYSTERESIS ? CFG_FAN_MIN_SPEED : 0;
    return CFG_FAN_MIN_SPEED + (100 - CFG_FAN_MIN_SPEED) * (t - on) / (full > on ? full - on : 1);
}

void thermal_start(u64 rp1) {
    int n;
    u64 reg;
    if ((n = fdt_find_compatible("brcm,bcm2711-avs-monitor", -1)) >= 0 && fdt_reg(n, 0, &avs, 0)) {
        thermal_read();
        if (temp_mc > -1000000) klog("Temperature: %d C (chip sensor)", temp_mc / 1000);
        else klog("Temperature: the chip sensor gives no reading");
    } else avs = 0;
    if (rp1 && (n = fdt_find_compatible("raspberrypi,rp1-pwm", -1)) >= 0 && fdt_reg(n, 0, &reg, 0) && (reg & 0xFFFFF) == 0x9c000) {
        int f = fdt_find_compatible("pwm-fan", -1), len;
        const u8 *p = f >= 0 ? fdt_prop(f, "pwms", &len) : 0;
        u64 clk = rp1 + 0x18000;
        u64 ctrl = rp1 + 0xD0000 + 0x8000 + 11 * 8 + 4, pad = rp1 + 0xF0000 + 0x8004 + 11 * 4;   /* GPIO 45: bank 2, pin 11 */
        if (p && len >= 16) { fan_ch = (int)fdt_be32(p + 4); fan_period = (int)fdt_be32(p + 8); fan_invert = fdt_be32(p + 12) & 1; }
        pwm = rp1 + (reg & 0x3FFFFF);
        mmio_write32(clk + CLK_PWM1_INT, 1);                                       /* 50 MHz / 1 */
        mmio_write32(clk + CLK_PWM1_FRAC, 0);
        mmio_write32(clk + CLK_PWM1_CTRL, (mmio_read32(clk + CLK_PWM1_CTRL) & ~0x3E0u) | (2u << 5) | (1u << 11));   /* crystal, on */
        mmio_write32(pad, (mmio_read32(pad) & ~0x80u) | 0x40);                     /* output allowed */
        mmio_write32(ctrl, mmio_read32(ctrl) & ~0x1Fu);                            /* function 0: pwm1 */
        mmio_write32(pwm + PWM_CTRL(fan_ch), (1u << 8) | 1u);                      /* the usual mode */
        fan_set(fan_wanted());
        klog("Fan: PWM1 channel %d, %d%%", fan_ch, fan_level);
    }
}

/* every second (hardware_service): read, set the fan, switch off when far too hot */
void thermal_service(void) {
    static int hot_count;
    if (ticks < thermal_next) return;
    thermal_next = ticks + 1000;
    thermal_read();
    fan_set(fan_wanted());
    if (CFG_OVERHEAT_TEMP && temp_mc / 1000 >= CFG_OVERHEAT_TEMP) {
        if (++hot_count == 5) {                                  /* 5 readings in a row: not a glitch */
            klog("Temperature %d C reached overheat_temp %d C: switching off", temp_mc / 1000, CFG_OVERHEAT_TEMP);
            crash_report("overheat", "kernel", -1, "too hot -- switched off to protect the hardware", 0, 0);
            console_power_later(1, 0);
        }
    } else hot_count = 0;
}

int thermal_sensors(CHwSensor *out, int max) {
    int n = 0;
    if (avs && n < max) {
        memset(&out[n], 0, sizeof(out[n]));
        out[n].kind = C_SENSOR_TEMP;
        out[n].value = thermal_temp_tenths();
        out[n].hot = CFG_OVERHEAT_TEMP * 10;
        format(out[n].name, sizeof(out[n].name), "Processor");
        format(out[n].device, sizeof(out[n].device), "BCM2712 (Raspberry Pi 5)");
        n++;
    }
    if (pwm && n < max) {
        memset(&out[n], 0, sizeof(out[n]));
        out[n].kind = C_SENSOR_FAN;
        out[n].value = (int)mmio_read32(pwm + 0x3c);
        format(out[n].name, sizeof(out[n].name), "Fan (%d%%)", fan_level);
        format(out[n].device, sizeof(out[n].device), "4-pin fan socket");
        n++;
    }
    return n;
}
