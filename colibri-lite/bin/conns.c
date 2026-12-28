/* conns -- open connections and listening ports (also: netstat, ss) */
#include "nethelp.h"

int main(int argc, char **argv) {
    CNetConn t[96];
    static const char *st[] = { "", "connecting", "open", "closing", "ended", "coming in" };
    int n;
    cmd_start(argc, argv);
    n = c_net_table(C_NT_CONNS, t, 96);
    if (n <= 0) { printf("no connections\n"); return 0; }
    printf("%s%-5s %-7s %-22s %-11s %8s %8s  %s%s\n", col(C_DIM), "what", "port", "other side", "state", "in", "out", "program", col(C_OFF));
    for (int i = 0; i < n; i++) {
        char other[32] = "-", in[16] = "", out[16] = "";
        if (t[i].kind == 1) {
            snprintf(other, sizeof(other), "%s:%u", c_ip_text(t[i].rip), t[i].rport);
            size_text(in, sizeof(in), (long)t[i].rx); size_text(out, sizeof(out), (long)t[i].tx);
        }
        printf("%-5s %-7u %-22s %-11s %8s %8s  %d\n", t[i].kind == 3 ? "udp" : "tcp", t[i].lport, other,
               t[i].kind == 2 ? "listening" : t[i].kind == 3 ? "open" : st[t[i].state % 6], in, out, t[i].pid);
    }
    return 0;
}
