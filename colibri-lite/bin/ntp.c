/* ntp -- the time from the internet (SNTP)
     ntp                   how far this clock is off from pool.ntp.org
     ntp SERVER            the same with another time server
     sudo ntp set [SERVER] set the clock to it
   Secure connections (https) need the right time: a Raspberry Pi has no clock that keeps
   running without power. netd sets it by itself with "ntp SERVER" in /system/net.conf. */
#include "nethelp.h"
#include "sntp.h"

int main(int argc, char **argv) {
    const char *server = "pool.ntp.org";
    int set = 0, rtt, stratum, r;
    unsigned ip;
    long long off;
    cmd_start(argc, argv);
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "set")) set = 1;
        else server = argv[i];
    }
    if (set && !have_sudo()) { fail("setting the clock needs sudo"); return 1; }
    if (!net_resolve(server, &ip)) return 2;
    if ((r = sntp_ask(ip, &off, &rtt, &stratum)) < 0) { fail(r == -2 ? "%s does not know the time" : "no answer from %s", server); return 1; }
    printf("%s: this clock is %s by %lld.%03lld s  (round trip %d ms, stratum %d)\n", server,
           off >= 0 ? "behind" : "ahead", (off < 0 ? -off : off) / 1000, (off < 0 ? -off : off) % 1000, rtt, stratum);
    if (set) {
        if (sntp_apply(off) < 0) { fail("the kernel did not take the time"); return 1; }
        printf("clock set.\n");
    }
    return 0;
}
