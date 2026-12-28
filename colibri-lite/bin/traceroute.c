/* traceroute HOST -- every router on the way there */
#include "nethelp.h"

int main(int argc, char **argv) {
    unsigned ip;
    cmd_start(argc, argv);
    if (argc < 2) { fail("where to? e.g. traceroute 9.9.9.9"); return 2; }
    if (!net_resolve(argv[1], &ip)) return 2;
    printf("the way to %s (%s), at most 30 steps\n", argv[1], c_ip_text(ip));
    for (int ttl = 1; ttl <= 30; ttl++) {
        CPingResult r;
        int ms = c_ping_ex(ip, 1500, ttl, &r);
        if (ms < 0) { printf("%2d  *  (no answer)\n", ttl); continue; }
        printf("%2d  %-16s %d ms%s\n", ttl, c_ip_text(r.from), ms, r.kind == 3 ? "  (cannot go on)" : "");
        if (r.kind != 11) return r.kind == 0 ? 0 : 1;
    }
    return 1;
}
