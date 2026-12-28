/* Colibri Lite -- signs of life without a serial cable.
   1. The green ACT LED of the Pi: before there is a picture, blinking says
      how far the start got (1 blink: our code runs, 2: screen and MMU are
      ready). Then it stays on. A crash: it blinks fast without end.
   2. The log on the screen: from the moment the screen is found, every log
      line is drawn straight into the picture, with the console's font --
      no back buffer, no memory needed. If the start hangs, a photo shows
      the last lines. When the console takes over the screen, this stops
      (and a crash brings it back: panic.c). */
#include "kernel.h"

int fdt_path(const char *path);
int fdt_child(int node);
int fdt_sibling(int node);
const char *fdt_name(int node);
const u8 *fdt_prop(int node, const char *name, int *len);
int fdt_by_phandle(u32 ph);
int fdt_is_compatible(int node, const char *what);
int fdt_reg(int node, int nr, u64 *addr, u64 *size);

/* --- The ACT LED (Pi 5: a pin of the "always on" GPIO block) -------------- */
static u64 led_reg;                 /* the GPIO bank: +4 data, +8 direction (1 = input) */
static u32 led_bit;
static int led_low;                 /* the LED lights when the pin is low */

static u32 ec_be32(const u8 *p) { return (u32)p[0] << 24 | (u32)p[1] << 16 | (u32)p[2] << 8 | p[3]; }
static int ec_starts(const char *s, const char *with) { while (*with && *s == *with) { s++; with++; } return !*with; }

/* A pin from a "gpios" entry (<&controller pin flags>) of a brcmstb GPIO
   block: the bank's registers (+4 data, +8 direction), the pin's bit and
   whether it is active low. The Pi 5's banks are not all 32 lines wide
   ("brcm,gpio-bank-widths" = <17 6> on gpio@7d517c00, <32 4> on gpio@7d508500). */
static int gpio_locate(const u8 *g, int len, u64 *reg, u32 *bit, int *low) {
    int gpio, wl, bank = 0;
    const u8 *wd;
    u64 base, size;
    u32 pin;
    if (!g || len < 12) return 0;
    gpio = fdt_by_phandle(ec_be32(g));
    if (gpio < 0 || !(fdt_is_compatible(gpio, "brcm,brcmstb-gpio") || fdt_is_compatible(gpio, "brcm,bcm7445-gpio"))) return 0;
    if (!fdt_reg(gpio, 0, &base, &size)) return 0;
    pin = ec_be32(g + 4);
    wd = fdt_prop(gpio, "brcm,gpio-bank-widths", &wl);
    for (;;) {
        u32 width = wd && (bank + 1) * 4 <= wl ? ec_be32(wd + bank * 4) : 32;
        if (!width || width > 32 || pin < width) break;
        pin -= width;
        bank++;
    }
    if (pin >= 32) return 0;
    *reg = base + bank * 0x20;
    *bit = 1u << pin;
    *low = ec_be32(g + 8) & 1;
    return 1;
}

void led_init(void) {
    int leds = fdt_path("/leds"), c, len;
    for (c = fdt_child(leds); c >= 0; c = fdt_sibling(c)) {
        const u8 *label = fdt_prop(c, "label", &len);
        if (!(label && (ec_starts((const char *)label, "ACT") || ec_starts((const char *)label, "led0"))) &&
            !ec_starts(fdt_name(c), "led-act") && !ec_starts(fdt_name(c), "act")) continue;
        if (!gpio_locate(fdt_prop(c, "gpios", &len), len, &led_reg, &led_bit, &led_low)) continue;
        mmio_write32(led_reg + 8, mmio_read32(led_reg + 8) & ~led_bit);   /* an output */
        return;
    }
}

/* --- The power button (Pi 5: "gpio-keys" with KEY_POWER, gpio 20 of gpio@7d508500) */
static u64 btn_reg;
static u32 btn_bit;
static int btn_low, btn_ready;

static void button_init(void) {
    int root = fdt_path("/"), k, c, len;
    btn_ready = -1;                                  /* looked: only once */
    for (k = fdt_child(root); k >= 0; k = fdt_sibling(k)) {
        if (!fdt_is_compatible(k, "gpio-keys")) continue;
        for (c = fdt_child(k); c >= 0; c = fdt_sibling(c)) {
            const u8 *code = fdt_prop(c, "linux,code", &len);
            if (!code || len < 4 || ec_be32(code) != 116) continue;      /* 116 = KEY_POWER */
            if (!gpio_locate(fdt_prop(c, "gpios", &len), len, &btn_reg, &btn_bit, &btn_low)) continue;
            btn_ready = 1;
            klog("Power button: found (a short press switches off)");
            return;
        }
    }
}

/* 1 once per press: down for 50 ms (no bounce), then let go. Only after the
   button was seen up once: a pin that reads "down" from the start (no
   pull-up, another board) must never switch the device off by itself. */
int arch_power_button(void) {
    static u64 down_since;
    static int fired, armed;
    int down;
    if (!btn_ready) button_init();
    if (btn_ready < 0) return 0;
    down = btn_low ? !(mmio_read32(btn_reg + 4) & btn_bit) : !!(mmio_read32(btn_reg + 4) & btn_bit);
    if (!down) { down_since = 0; fired = 0; armed = 1; return 0; }
    if (!armed) return 0;
    if (!down_since) down_since = ticks ? ticks : 1;
    if (!fired && ticks - down_since >= 50) { fired = 1; return 1; }
    return 0;
}

void led_set(int on) {
    u32 v;
    if (!led_reg) return;
    v = mmio_read32(led_reg + 4);
    if (on != led_low) v |= led_bit; else v &= ~led_bit;
    mmio_write32(led_reg + 4, v);
}

static void led_wait(u64 ms) {
    u64 f = sysreg_read(cntfrq_el0), end;
    if (!f) f = 54000000;
    end = arch_cycles() + f / 1000 * ms;
    while (arch_cycles() < end) ;
}

/* n short blinks, then on */
void led_signal(int n) {
    if (!led_reg) return;
    led_set(0);
    led_wait(400);
    for (int i = 0; i < n; i++) { led_set(1); led_wait(150); led_set(0); led_wait(250); }
    led_set(1);
}

void led_panic_blink(void) {        /* forever, fast (interrupts are off) */
    for (;;) { led_set(1); led_wait(80); led_set(0); led_wait(80); }
}

/* --- The log on the screen ----------------------------------------------- */
static volatile u32 *ec_fb;
static int ec_w, ec_h, ec_pitch, ec_bgr, ec_font, ec_line_h, ec_cols, ec_rows;
static int ec_on;
#define EC_LINES 160
#define EC_LEN 200
static char ec_text[EC_LINES][EC_LEN];
static u8 ec_red[EC_LINES];
static int ec_count;                /* lines on the screen now */
static u32 ec_bg = 0x12141A, ec_fg = 0xC8CDD6;

static u32 ec_pixel(u32 rgb) { return ec_bgr ? rgb : ((rgb & 0xFF) << 16) | (rgb & 0xFF00) | ((rgb >> 16) & 0xFF); }

static void ec_fill(int x, int y, int w, int h, u32 rgb) {
    u32 p = ec_pixel(rgb);
    for (int j = y; j < y + h && j < ec_h; j++)
        for (int i = x; i < x + w && i < ec_w; i++) ec_fb[(u64)j * ec_pitch + i] = p;
}

static u32 ec_mix(u32 bg, u32 fg, u32 a) {
    u32 r = ((fg >> 16 & 255) * a + (bg >> 16 & 255) * (255 - a)) / 255;
    u32 g = ((fg >> 8 & 255) * a + (bg >> 8 & 255) * (255 - a)) / 255;
    u32 b = ((fg & 255) * a + (bg & 255) * (255 - a)) / 255;
    return r << 16 | g << 8 | b;
}

/* one line of text at pixel row y (the font of gfx.c, drawn without its buffer) */
static void ec_draw_text(int x, int y, const char *t, u32 fg) {
    const Font *fn = &fonts[ec_font];
    int baseline = y + fn->ascent;
    while (*t && x < ec_w - 8) {
        const Glyph *g = &fn->g[glyph_index(utf8_next(&t))];
        int gx = x + g->x0, gy = baseline + g->y0;
        for (int j = 0; j < g->h; j++) {
            const u8 *q = fn->a + g->pos + j * g->w;
            int py = gy + j;
            if (py < 0 || py >= ec_h) continue;
            for (int i = 0; i < g->w; i++) {
                int px = gx + i;
                if (q[i] && px >= 0 && px < ec_w) ec_fb[(u64)py * ec_pitch + px] = ec_pixel(ec_mix(ec_bg, fg, q[i]));
            }
        }
        x += g->adv;
    }
}

static void ec_draw_line(int row) {
    int y = 8 + row * ec_line_h;
    ec_fill(0, y, ec_w, ec_line_h, ec_bg);
    ec_draw_text(10, y, ec_text[row], ec_red[row] ? 0xFF7070 : ec_fg);
}

static void ec_redraw(void) {
    ec_fill(0, 0, ec_w, ec_h, ec_bg);
    for (int r = 0; r < ec_count; r++) ec_draw_line(r);
}

static void ec_add_row(const char *line, int len, int red) {
    int n = 0;
    if (ec_count >= ec_rows) {                  /* full: keep the newer half, draw it all again */
        int keep = ec_rows / 2;
        for (int r = 0; r < keep; r++) {
            memcpy(ec_text[r], ec_text[ec_count - keep + r], EC_LEN);
            ec_red[r] = ec_red[ec_count - keep + r];
        }
        ec_count = keep;
        ec_redraw();
    }
    while (n < len && n < EC_LEN - 1) { ec_text[ec_count][n] = line[n]; n++; }
    ec_text[ec_count][n] = 0;
    ec_red[ec_count] = red;
    ec_draw_line(ec_count++);
}

/* bytes of the first row of a line that does not fit (cut before a UTF-8 middle byte) */
static int ec_row_len(const char *line) {
    int n = 0, chars = 0, cols = ec_cols < EC_LEN - 4 ? ec_cols : EC_LEN - 4;
    while (line[n] && line[n] != '\n' && chars < cols) { n++; while ((line[n] & 0xC0) == 0x80) n++; chars++; }
    return n;
}

/* a line, over several rows when the screen is narrow */
static void ec_add(const char *line, int red) {
    do {
        int n = ec_row_len(line);
        ec_add_row(line, n, red);
        line += n;
        if (*line == '\n') line++;
        while (*line == ' ') line++;                    /* the next row starts with text: no empty rows */
    } while (*line);
}

/* rows a line takes */
static int ec_line_rows(const char *line, int len) {
    int rows = 0;
    for (int i = 0; i < len; rows++) {
        int n = ec_row_len(line + i);
        if (!n) break;
        i += n;
    }
    return rows ? rows : 1;
}

static void ec_hook(const char *line) {
    u64 f = irq_save();
    /* the console takes over the whole screen (console.c, compositor_init) */
    if (ec_starts(line + 12, "Console: ") || ec_starts(line, "Console: ")) ec_on = 0;
    if (ec_on) ec_add(line, ec_starts(line + 12, "PANIC") || ec_starts(line + 12, "ERROR"));
    irq_restore(f);
}

void earlycon_start(BootInfo *info) {
    if (!info->fb_addr || info->width < 320 || info->height < 200) return;
    ec_fb = (volatile u32 *)info->fb_addr;
    ec_w = info->width;
    ec_h = info->height;
    ec_pitch = info->pitch;
    ec_bgr = info->bgr;
    ec_font = ec_w >= 2560 ? FONT_MONO_2X : FONT_MONO;
    ec_line_h = fonts[ec_font].height + 2;
    ec_cols = (ec_w - 20) / (fonts[ec_font].g['M' - 32].adv ? fonts[ec_font].g['M' - 32].adv : 8);
    ec_rows = (ec_h - 16) / ec_line_h;
    if (ec_rows > EC_LINES) ec_rows = EC_LINES;
    ec_fill(0, 0, ec_w, ec_h, ec_bg);
    ec_on = 1;
    klog_hook = ec_hook;
    {   /* what the log said before the screen was there */
        static char early[2048];
        int n = klog_read(early, sizeof(early)), s = 0;
        for (int i = 0; i <= n; i++)
            if (i == n || early[i] == '\n') {
                early[i] = 0;
                if (i > s) ec_add(early + s, 0);
                s = i + 1;
            }
    }
}

/* the crash screen (panic.c): red, the reason, then lines of text */
void earlycon_panic_begin(void) {
    if (!ec_fb) return;
    ec_bg = 0x5A0E12;
    ec_fg = 0xFFFFFF;
    ec_count = 0;
    ec_on = 0;
    ec_fill(0, 0, ec_w, ec_h, ec_bg);
}
void earlycon_panic_line(const char *t) { if (ec_fb) ec_add(t, 0); }
int earlycon_rows(void) { return ec_fb ? ec_rows : 0; }
int earlycon_free_rows(void) { return ec_fb ? ec_rows - ec_count : 0; }
int earlycon_cols(void) { return ec_fb ? ec_cols : 80; }
int earlycon_line_rows(const char *line, int len) { return ec_fb ? ec_line_rows(line, len) : 1; }
