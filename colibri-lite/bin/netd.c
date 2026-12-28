/* netd -- the network service.

   The kernel starts it when the computer starts (before anyone signs in).
   It reads /system/net.conf and gives the kernel the firewall rules and the
   network settings. Then it watches the file: a change (a new build)
   counts within a few seconds.

   netd check    say what in net.conf is not understood (changes nothing) */
#include "netconf.h"
#include "sntp.h"
#include <monocypher.h>

static int file_hash(unsigned char out[32]) {
    unsigned char buf[4096];
    crypto_blake2b_ctx ctx;
    FILE *f = fopen(NETCONF_PATH, "r");
    size_t n;
    crypto_blake2b_init(&ctx, 32);
    if (f) {
        while ((n = fread(buf, 1, sizeof(buf), f)) > 0) crypto_blake2b_update(&ctx, buf, n);
        fclose(f);
    } else crypto_blake2b_update(&ctx, (const unsigned char *)"-", 1);
    crypto_blake2b_final(&ctx, out);
    return f != 0;
}

static char ntp_server[64];
static void apply(void) {
    NetSetup s;
    netconf_read(&s, 0);
    c_net_config(2, &s.conf, 1);
    c_net_config(1, s.rules, s.nrules);
    memcpy(ntp_server, s.ntp, sizeof(ntp_server));
}

/* the clock from the time server: soon after the network is up, then every 6 hours */
static void ntp_check(void) {
    static uint64_t next;
    CNetInfo ni;
    unsigned ip;
    long long off;
    int rtt, stratum;
    if (!ntp_server[0] || c_millis() < next) return;
    if (c_net_info(&ni) < 0 || ni.state != 3) { next = c_millis() + 10000; return; }
    next = c_millis() + 60000;                                  /* no answer: again in a minute */
    {   /* every server named; with two or more, they must agree (one faked server is not enough) */
        char list[64], *name = list;
        long long got[3];
        int n = 0, servers = 0;
        snprintf(list, sizeof(list), "%s", ntp_server);
        while (*name && servers < 3) {                         /* the names, split at the spaces */
            char *end = name;
            while (*end && *end != ' ') end++;
            if (*end) *end++ = 0;
            servers++;
            if (c_dns_lookup(name, &ip, 5000) == 0 && sntp_ask(ip, &got[n], &rtt, &stratum) == 0) n++;
            name = end;
        }
        if (!n || (servers >= 2 && n < 2)) return;              /* not enough answers: again in a minute */
        off = got[0];
        if (n >= 2 && (got[1] - got[0] > 2000 || got[0] - got[1] > 2000)) {
            printf("netd: the time servers do not agree (%lld ms apart) -- clock not set\n", got[1] - got[0]);
            return;
        }
    }
    next = c_millis() + 6ull * 3600 * 1000;
    {   /* the first answer in a run is always handed over: from then on the kernel trusts the clock */
        static int first = 1;
        if (!first && off <= 2000 && off >= -2000) return;
        first = 0;
        if (sntp_apply(off) == 0) printf("netd: clock set from %s (it was %lld s %s)\n", ntp_server, (off < 0 ? -off : off) / 1000, off > 0 ? "behind" : "ahead");
        else printf("netd: the kernel refused the time from %s (too big a jump -- see the log)\n", ntp_server);
    }
}

int main(int argc, char **argv) {
    unsigned char seen[32], now[32];
    cmd_start(argc, argv);
    if (argc > 1 && !strcmp(argv[1], "check")) {
        NetSetup s;
        netconf_read(&s, 1);
        if (!s.bad) printf("%s: fine (%d rules)\n", NETCONF_PATH, s.nrules);
        return s.bad ? 1 : 0;
    }
    if (getppid() > 0) { fail("runs by itself when the computer starts; to test the file: netd check"); return 2; }
    file_hash(seen);
    apply();
    for (;;) {                                      /* watch the file */
        sleep(3);
        ntp_check();
        file_hash(now);
        if (memcmp(now, seen, 32)) { memcpy(seen, now, 32); apply(); }
    }
}
