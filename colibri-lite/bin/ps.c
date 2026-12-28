/* ps -- the programs running now: number, user, state, memory, processor time.
   "system" = a service (netd, ctld, modemd, sshd); "(ssh)" = started over SSH.
   Into a pipe: one line per program, "pid user name". */
#include "common.h"

int main(int argc, char **argv) {
    CProcess p[64];
    int n;
    cmd_start(argc, argv);
    n = c_processes(p, 64);
    if (n < 0) { fail("no answer from the kernel"); return 1; }
    if (!on_screen) {
        for (int i = 0; i < n; i++) printf("%d %s %s\n", p[i].pid, p[i].user, p[i].name);
        return 0;
    }
    printf("%s  PID  USER          STATE    MEMORY   CPU       NAME%s\n", col(C_DIM), col(C_OFF));
    for (int i = 0; i < n; i++) {
        char mem[16];
        size_text(mem, sizeof(mem), (long)p[i].memory);
        printf("%5d  %-12s  %-7s  %-7s  %6llu.%01llus  %s%s%s%s\n", p[i].pid, p[i].user,
               p[i].state == 1 ? "running" : "waiting", mem, p[i].cpu_ms / 1000, (p[i].cpu_ms % 1000) / 100,
               !strcmp(p[i].user, "system") ? col(C_DIM) : "", p[i].name, p[i].remote ? " (ssh)" : "", col(C_OFF));
    }
    return 0;
}
