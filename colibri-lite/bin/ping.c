/* ping [-c COUNT] [-t TTL] HOST -- is it there, and how fast does it answer */
#include "nethelp.h"

int main(int argc, char **argv) {
    int count = 4, ttl = 0, sent = 0, got = 0, i;
    long sum = 0, lo = 1 << 30, hi = 0;
    const char *host = 0;
    unsigned ip;
    cmd_start(argc, argv);
    for (i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "-c") && i + 1 < argc) count = atoi(argv[++i]);
        else if (!strcmp(argv[i], "-t") && i + 1 < argc) ttl = atoi(argv[++i]);
        else host = argv[i];
    }
    if (!host) { fail("whom? e.g. ping 192.168.1.1"); return 2; }
    if (!net_resolve(host, &ip)) return 2;
    printf("ping %s (%s)\n", host, c_ip_text(ip));
    for (i = 0; count <= 0 || i < count; i++) {
        CPingResult r;
        int ms = c_ping_ex(ip, 2000, ttl, &r);
        sent++;
        if (ms >= 0 && r.kind == 0) {
            got++; sum += ms; if (ms < lo) lo = ms; if (ms > hi) hi = ms;
            printf("answer from %s: %d ms\n", c_ip_text(r.from), ms);
        } else if (ms >= 0) printf("%s says: %s\n", c_ip_text(r.from), r.kind == 11 ? "too many steps (TTL)" : "cannot reach it");
        else printf("no answer\n");
        if (count <= 0 || i + 1 < count) usleep(ms >= 0 && ms < 1000 ? (unsigned)(1000 - ms) * 1000 : 0);
    }
    printf("%d sent, %d answered", sent, got);
    if (got) printf(", %ld / %ld / %ld ms (fastest / average / slowest)", lo, sum / got, hi);
    printf("\n");
    return got ? 0 : 1;
}
