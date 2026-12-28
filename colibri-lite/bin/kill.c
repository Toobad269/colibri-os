/* kill PID|NAME ... -- end programs.
   Your own programs at once; a service or another user's program only with
   sudo (a service is started again by the kernel after 5 seconds). */
#include "common.h"

static int is_number(const char *s) { if (!*s) return 0; for (; *s; s++) if (*s < '0' || *s > '9') return 0; return 1; }

int main(int argc, char **argv) {
    CProcess p[64];
    int n, bad = 0;
    cmd_start(argc, argv);
    if (argc < 2) { fail("what? e.g. kill 12 or kill curl (ps lists them)"); return 2; }
    n = c_processes(p, 64);
    for (int a = 1; a < argc; a++) {
        int hits = 0;
        for (int i = 0; i < n; i++) {
            int r;
            if (is_number(argv[a]) ? p[i].pid != atoi(argv[a]) : strcmp(p[i].name, argv[a])) continue;
            hits++;
            r = c_kill(p[i].pid);
            if (r == -C_EPERM) { fail("%s (%d): %s -- needs sudo", p[i].name, p[i].pid,
                                      !strcmp(p[i].user, "system") ? "a service" : "someone else's"); bad = 1; }
            else if (r < 0) { fail("%s (%d): could not end it", p[i].name, p[i].pid); bad = 1; }
            else if (on_screen) printf("ended %s (%d)\n", p[i].name, p[i].pid);
        }
        if (!hits) { fail("%s: no such program (ps lists them)", argv[a]); bad = 1; }
    }
    return bad;
}
