/* Colibri Lite -- crash reports: what happened, written down for whoever must know.

   The kernel only WRITES the report. Where it goes (the owners over the control line,
   a server, an SMS ...) is up to the program named in config/colibri.conf crash_program:
   the kernel starts it as a service, and it reads /system/crashes/ (docs/CRASH.md).

     - a program crashes: the kernel ends it, writes a report, goes on
     - the kernel itself crashes: the crash screen, then (best effort) a report on the
       stick, then a restart after crash_reboot_seconds -- the program finds the report
       after the restart

   The reports are vault files (encrypted on the stick) and only the kernel and the
   crash_program may read them (process.c path_secret). */

#define CRASH_DIR "/system/crashes"

static char crash_text[4096];
static int crash_writing;

/* the next free name: crash-0001.txt ... (the oldest goes when there are too many) */
static void crash_name(char *out, int max) {
    Node *dir = node_find(CRASH_DIR), *k;
    int high = 0, count = 0, low = 1 << 30;
    char oldest[32] = "";
    if (!dir) dir = node_create(CRASH_DIR, 1);
    for (k = dir ? dir->child : 0; k; k = k->next) {
        int n = 0;
        if (memcmp(k->name, "crash-", 6)) continue;
        for (const char *c = k->name + 6; *c >= '0' && *c <= '9'; c++) n = n * 10 + (*c - '0');
        count++;
        if (n > high) high = n;
        if (n < low) { low = n; format(oldest, sizeof(oldest), "%s", k->name); }
    }
    if (count >= CFG_CRASH_KEEP && oldest[0]) {
        char p[64];
        format(p, sizeof(p), "%s/%s", CRASH_DIR, oldest);
        if ((k = node_find(p))) node_delete(k);
    }
    format(out, max, "%s/crash-%04d.txt", CRASH_DIR, high + 1);
}

/* Write one report. kind: "program" or "kernel". 0 = written (not yet saved on the stick) */
int crash_report(const char *kind, const char *who, int user, const char *what, u64 pc, u64 addr) {
    char path[64], log[2048];
    int n = 0, l;
    Node *f;
    if (!CFG_CRASH_REPORTS || !fat_on || crash_writing) return -1;
    crash_writing = 1;
    n += format(crash_text + n, sizeof(crash_text) - n,
                "Colibri Lite crash report\n"
                "version:  %s\n"
                "kind:     %s\n"
                "time:     %lu (seconds since 1970, 0 = clock not set)\n"
                "uptime:   %lu ms\n"
                "program:  %s\n"
                "user:     %s\n"
                "what:     %s\n"
                "address:  %p   memory address: %p\n"
                "lockdown: %s\n"
                "\n--- the newest log lines ---\n",
                VERSION, kind, clock_unix(), ticks, who && who[0] ? who : "-",
                user >= 0 ? users_name(user) : "system", what ? what : "-", pc, addr,
                nls_locked() ? "yes" : "no");
    l = klog_read(log, sizeof(log) - 1);
    if (l > 0) {
        int start = l > (int)sizeof(crash_text) - n - 1 ? l - ((int)sizeof(crash_text) - n - 1) : 0;
        memcpy(crash_text + n, log + start, (u64)(l - start));
        n += l - start;
    }
    crash_name(path, sizeof(path));
    f = node_create(path, 0);
    if (f) {
        node_truncate(f, 0);
        node_write(f, 0, (const u8 *)crash_text, (u64)n);
        files_changed(f);
        klog("Crash report written: %s", path);
    }
    crash_writing = 0;
    return f ? 0 : -1;
}

/* The kernel crashed (panic.c): write the report, save it, restart if config/colibri.conf says so.
   Best effort: the kernel is broken, so saving may fail -- then the restart still comes. */
void crash_kernel(const char *what, u64 pc, u64 addr, void (*say)(const char *line)) {
    static int once;
    char who[32] = "";
    int pid;
    if (once++) return;                                 /* a crash while handling the crash */
    pid = process_current(who, sizeof(who));
    if (crash_report("kernel", pid ? who : "kernel", -1, what, pc, addr) == 0 && fat_flush() == 0) {
        if (say) say("The crash report is saved in /system/crashes.");
    }
    if (CFG_CRASH_REBOOT_SECONDS > 0) {
        char line[80];
        format(line, sizeof(line), "Colibri restarts in %d seconds.", CFG_CRASH_REBOOT_SECONDS);
        if (say) say(line);
        delay_ms((u64)CFG_CRASH_REBOOT_SECONDS * 1000);
        reboot();
    }
}
