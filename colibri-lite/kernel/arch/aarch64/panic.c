/* Colibri Lite -- the crash screen on ARM64 (for now a plain one).
   Red, what happened, where, the registers and the last lines of the log:
   all a photo needs to show. Then the ACT LED blinks fast. The PC's crash
   screen (kernel/panic.c, with the emergency console and the report on the
   stick) comes to the Pi together with keyboard and SD card. */
#include "kernel.h"

void earlycon_panic_begin(void);
void earlycon_panic_line(const char *t);
int earlycon_rows(void);
int earlycon_free_rows(void);
int earlycon_cols(void);
int earlycon_line_rows(const char *line, int len);
void led_panic_blink(void);
const char *arch_exception_name(Frame *f);

static int panic_active;
void panic_screen_ready(void) {}

static void panic_show(const char *reason, Frame *f) {
    char line[200], log[8192];
    int n, rows, start;
    cli();
    if (panic_active++) led_panic_blink();       /* a fault while showing the crash: only the LED */
    if (f) klog("PANIC: %s at %p (address %p, ESR %lx)", reason, f->pc, f->far, f->error);
    else klog("PANIC: %s", reason);
    earlycon_panic_begin();
    earlycon_panic_line("Colibri had to stop.");
    earlycon_panic_line(reason);
    if (f) {
        char who[32] = "";
        int pid = process_current(who, sizeof(who));
        extern char _start[], _end[];
        int in_kernel = f->pc >= (u64)_start && f->pc < (u64)_end;
        format(line, sizeof(line), "At %p (%s+%lx)   address %p   ESR %lx   %s%s", f->pc,
               in_kernel ? "kernel" : "?", in_kernel ? f->pc - (u64)_start : 0, f->far, f->error,
               pid ? "while running " : "", who);
        earlycon_panic_line(line);
        /* x0..x30, sp, pstate: as many per row as fit (22 characters each) */
        int cols = earlycon_cols(), per = cols / 22, k = 0, in_row = 0;
        if (per < 1) per = 1;
        if (per > 4) per = 4;
        for (int j = 0; j < 33; j++) {
            if (j < 31) k += format(line + k, sizeof(line) - k, "x%-2d %p  ", j, f->x[j]);
            else if (j == 31) k += format(line + k, sizeof(line) - k, "sp  %p  ",
                                          FRAME_FROM_USER(f) ? f->sp : (u64)f + sizeof(Frame));
            else k += format(line + k, sizeof(line) - k, "pstate %lx", f->pstate);
            if (j == 31 && k + 16 <= cols) continue;            /* pstate still fits behind sp */
            if (++in_row == per || j == 32) { earlycon_panic_line(line); k = 0; in_row = 0; }
        }
    }
    earlycon_panic_line("Take a photo of this and show it to Claude.  The last lines of the log:");
    /* as many of the newest log lines as there is room for (long lines take several rows) */
    n = klog_read(log, sizeof(log));
    rows = earlycon_free_rows();
    start = n;
    for (int end = n; end > 0 && rows > 0; ) {
        int b = end - 1;
        if (log[b] == '\n') { end = b; continue; }              /* skip the newline at the end */
        while (b > 0 && log[b - 1] != '\n') b--;
        rows -= earlycon_line_rows(log + b, end - b);
        if (rows < 0) break;
        start = b;
        end = b;
    }
    for (int i = start, s = start; i <= n; i++)
        if (i == n || log[i] == '\n') {
            log[i] = 0;
            if (i > s) earlycon_panic_line(log + s);
            s = i + 1;
        }
    crash_kernel(reason, f ? f->pc : 0, f ? f->far : 0, earlycon_panic_line);   /* report, then restart */
    led_panic_blink();
}

int panic_frame(Frame *f) { panic_show(arch_exception_name(f), f); return 0; }
void panic(const char *reason) { panic_show(reason, 0); halt_forever(); }
