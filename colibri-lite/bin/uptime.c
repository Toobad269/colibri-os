/* uptime -- how long the device has run, how many programs, how much memory.
   (Also: free.) */
#include "common.h"

int main(int argc, char **argv) {
    CSysInfo s;
    char used[16], total[16], free_[16];
    unsigned long long sec;
    cmd_start(argc, argv);
    if (c_sysinfo(&s) < 0) { fail("no answer from the kernel"); return 1; }
    sec = s.uptime_ms / 1000;
    size_text(total, sizeof(total), (long)s.mem_total);
    size_text(free_, sizeof(free_), (long)s.mem_free);
    size_text(used, sizeof(used), (long)(s.mem_total - s.mem_free));
    if (!strcmp(prog, "free")) {
        if (on_screen) printf("%sTOTAL     USED      FREE%s\n", col(C_DIM), col(C_OFF));
        printf("%-9s %-9s %s\n", total, used, free_);
        return 0;
    }
    printf("up ");
    if (sec >= 86400) printf("%llu days, ", sec / 86400);
    printf("%llu:%02llu:%02llu, %d programs, memory %s used of %s\n", (sec / 3600) % 24, (sec / 60) % 60, sec % 60,
           s.processes, used, total);
    if (on_screen) printf("%sColibri Lite %s on %s%s\n", col(C_DIM), s.version, s.cpu[0] ? s.cpu : "an unknown processor", col(C_OFF));
    return 0;
}
