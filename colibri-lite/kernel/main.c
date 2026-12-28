/* Colibri Lite -- the kernel starts.
   The order matters: first protection against faults (IDT), then our own
   memory, then the screen, then the timer and input. */
#include "kernel.h"

#define BOOT_ACCENT  RGB(46, 196, 182)
#define BOOT_WARNING RGB(255, 183, 77)
#define BOOT_LIGHT   RGB(236, 240, 245)
#define BOOT_GREY    RGB(146, 158, 176)
#define BOOT_CARD    RGB(25, 33, 46)

static int boot_devices;
static char boot_input[64];
static int boot_input_len;
static int mx, my;

static const char *weekday_name(int y, int m, int d) {
    static const int v[] = {0, 3, 2, 5, 0, 3, 5, 1, 4, 6, 2, 4};
    static const char *n[] = {"Sunday", "Monday", "Tuesday", "Wednesday", "Thursday", "Friday", "Saturday"};
    if (m < 3) y--;
    return n[(y + y / 4 - y / 100 + y / 400 + v[(m - 1) % 12] + d) % 7];
}

/* GB with one decimal place */
static void format_gb(char *out, int max, u64 bytes) {
    u64 tenths = (bytes * 10 + (1ull << 29)) >> 30;
    format(out, max, "%lu.%lu GB", tenths / 10, tenths % 10);
}

static void card_row(int x, int y, int ok, const char *name, const char *value) {
    gfx_round_rect(x, y + 2, 18, 18, 9, ok ? BOOT_ACCENT : BOOT_WARNING);
    gfx_text(x + 4, y + 1, ok ? "✓" : "!", FONT_BOLD, RGB(18, 26, 36));
    gfx_text(x + 32, y, name, FONT_BOLD, BOOT_LIGHT);
    gfx_text(x + 160, y, value, FONT_NORMAL, BOOT_GREY);
}

__attribute__((unused)) static void card_draw(void) {
    char a[96], b[64];
    int w = 680, h = 560, x = (screen_w - w) / 2, y = (screen_h - h) / 2, ry, fy;
    Time t;
    u64 s = ticks / 1000;
    if (y < 20) y = 20;

    gfx_round_rect(x, y, w, h, 18, BOOT_CARD);
    gfx_round_outline(x, y, w, h, 18, RGBA(255, 255, 255, 28));

    /* Header: small logo and name */
    gfx_round_rect(x + 40, y + 44, 44, 44, 22, BOOT_ACCENT);
    gfx_round_rect(x + 54, y + 58, 16, 16, 8, BOOT_CARD);
    gfx_text(x + 100, y + 32, "Colibri Lite", FONT_TITLE, RGB(255, 255, 255));
    gfx_text(x + 102, y + 92, "Version " VERSION " · runs all on its own, without help from the firmware", FONT_NORMAL, BOOT_GREY);
    gfx_fill(x + 40, y + 128, w - 80, 1, RGBA(255, 255, 255, 22));

    ry = y + 150;
    card_row(x + 40, ry, 1, "Processor", cpu_name); ry += 32;
    format_gb(a, 32, memory_free());
    format_gb(b, 32, memory_total());
    format(a + strlen(a), 64, " free of %s", b);
    card_row(x + 40, ry, 1, "Memory", a); ry += 32;
    format(a, sizeof(a), "%d × %d pixels, 16.7 million colours", screen_w, screen_h);
    card_row(x + 40, ry, 1, "Screen", a); ry += 32;
    card_row(x + 40, ry, 1, "Timer", "1000 ticks per second"); ry += 32;
    card_row(x + 40, ry, 1, "Keyboard", (boot_devices & 1) ? "PS/2 ready, USB ones are checked next" : "USB (checked next)");
    ry += 32;
    rtc_read(&t);
    format(a, sizeof(a), "%s, %d.%d.%d · %02d:%02d:%02d", weekday_name(t.year, t.month, t.day),
           t.day, t.month, t.year, t.hour, t.minute, t.second);
    card_row(x + 40, ry, 1, "Clock", a); ry += 32;
    if (s < 60) format(a, sizeof(a), "%lu s", s);
    else if (s < 3600) format(a, sizeof(a), "%lu min %lu s", s / 60, s % 60);
    else format(a, sizeof(a), "%lu h %lu min", s / 3600, (s / 60) % 60);
    card_row(x + 40, ry, 1, "Running for", a); ry += 44;

    /* Input field */
    fy = ry;
    gfx_round_rect(x + 40, fy, w - 80, 44, 10, RGB(16, 22, 32));
    gfx_round_outline(x + 40, fy, w - 80, 44, 10, RGBA(46, 196, 182, 120));
    if (boot_input_len) {
        int tw = gfx_text(x + 56, fy + 13, boot_input, FONT_NORMAL, BOOT_LIGHT);
        if ((ticks / 500) & 1) gfx_fill(x + 58 + tw, fy + 12, 2, 20, BOOT_ACCENT);
    } else {
        gfx_text(x + 56, fy + 13, "Type something …", FONT_NORMAL, RGB(90, 102, 120));
        if ((ticks / 500) & 1) gfx_fill(x + 56, fy + 12, 2, 20, BOOT_ACCENT);
    }

    gfx_text(x + 40, y + h - 38, "F9 shows the crash screen  ·  Ctrl+Alt+Del restarts",
             FONT_NORMAL, RGB(100, 112, 130));
}

/* Append a character as UTF-8 */
__attribute__((unused)) static void boot_input_append(int c) {
    char t[4];
    int n = 0, i;
    if (c < 0x80) t[n++] = c;
    else if (c < 0x800) { t[n++] = 0xC0 | (c >> 6); t[n++] = 0x80 | (c & 63); }
    else { t[n++] = 0xE0 | (c >> 12); t[n++] = 0x80 | ((c >> 6) & 63); t[n++] = 0x80 | (c & 63); }
    if (boot_input_len + n >= (int)sizeof(boot_input) - 1) return;
    for (i = 0; i < n; i++) boot_input[boot_input_len++] = t[i];
    boot_input[boot_input_len] = 0;
}

__attribute__((unused)) static void boot_input_backspace(void) {
    if (!boot_input_len) return;
    do boot_input_len--; while (boot_input_len > 0 && (boot_input[boot_input_len] & 0xC0) == 0x80);
    boot_input[boot_input_len] = 0;
}

void run_autostart(void) {
    Node *k = node_find_trusted("/system/autostart.txt");
    u64 i = 0;
    if (!k) return;
    while (i < k->size) {
        char line[128];
        int n = 0;
        while (i < k->size && k->data[i] != '\n' && k->data[i] != '\r' && n < 127) line[n++] = k->data[i++];
        line[n] = 0;
        i++;
        if (n && line[0] == '/') process_start(line);
    }
}

/* While starting: a quiet screen that says what is happening right now --
   if something hangs, a photo shows where. */
static void boot_status(const char *what) {
    char line[96];
    int w = screen_w, h = screen_h;
    gfx_clip(0, 0, w, h);
    gfx_fill(0, 0, w, h, RGB(22, 24, 34));
    gfx_text(w / 2 - 60, h / 2 - 40, "Colibri", FONT_TITLE, RGB(240, 242, 248));
    format(line, sizeof(line), "%s", what);
    gfx_text(w / 2 - 60, h / 2 + 20, line, FONT_NORMAL, RGB(150, 155, 175));
    gfx_clip(0, 0, 0, 0);
    gfx_present();
    klog("Start: %s", what);
}

void kernel_main(BootInfo *info) {
    serial_init();
    klog("Colibri Lite %s -- kernel starting", VERSION);
    cpu_init();
    interrupts_init();
    klog("Processor: %s", cpu_name);
    guard_init();                       /* hardware errors (machine checks) on */

    acpi_rsdp = info->rsdp;
    memory_init(info);
    memory_release_boot_services(info);
    klog("Memory: %lu MB free of %lu MB", memory_free() >> 20, memory_total() >> 20);

    gfx_init(info->width, info->height, info->pitch, info->fb_addr, info->bgr);
    boot_status("Starting ...");
    if (gfx_scale == 2) klog("Retina: %d x %d points, drawn twice as fine", screen_w, screen_h);
    panic_screen_ready();
    klog("Screen: %d x %d at %p", info->width, info->height, info->fb_addr);
    if (info->native) klog("Screen: the monitor's own resolution (sharp)");
    else if (info->edid_w) klog("Screen: monitor wants %u x %u, the firmware has no such mode", info->edid_w, info->edid_h);
    else klog("Screen: monitor did not say its resolution");

    files_init(info);
    guard_boot();                       /* leave out bad memory pages, load function names */
    timer_init(1000);
    processes_init();
    boot_devices = input_init();
    boot_status("Looking for USB devices ...");
    hardware_start();                   /* the device manager: every part to its driver */
    usb_init();
    boot_files_load();                  /* Pi: the files on the SD card (PC: nothing) */
    boot_status("Starting the network ...");
    net_init();
    serial_ports_init();
    boot_status("Opening the stick ...");
    fat_init();
    boot_status("Starting the console ...");
    if (boot_devices & 1) klog("Keyboard: PS/2 found");          /* text only: no mouse needed */

    console_set_devices(boot_devices);
    console_init();
    scheduler_start();
    run_autostart();
    klog("Ready.");
    console_loop();
}
