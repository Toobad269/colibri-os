/* speed -- how fast is the connection between two computers
     speed -s [PORT]          wait here (default port 5201) -- on the other computer
     speed HOST [PORT]        10 seconds sending to HOST, then 10 seconds receiving from it
   Both sides run Colibri's speed (it is not iperf3, only the same port). */
#include "nethelp.h"

#define SECS 10
static char buf[16384];

static void show(const char *what, unsigned long long bytes, uint64_t ms) {
    double mbit = ms ? (double)bytes * 8.0 / (double)ms / 1000.0 : 0;
    printf("%-10s %8.1f MB in %4.1f s  = %8.2f Mbit/s\n", what, (double)bytes / 1e6, (double)ms / 1000.0, mbit);
}

/* send for SECS seconds; bytes sent */
static unsigned long long pour(int h, uint64_t *ms) {
    unsigned long long n = 0;
    uint64_t t0 = c_millis();
    while (c_millis() - t0 < SECS * 1000) { if (c_tcp_send(h, buf, sizeof(buf)) < 0) break; n += sizeof(buf); }
    *ms = c_millis() - t0;
    return n;
}
/* take until the other side stops (or SECS + 5 s) */
static unsigned long long drink(int h, uint64_t *ms) {
    unsigned long long n = 0;
    uint64_t t0 = c_millis(), last = t0;
    int r;
    while (c_millis() - t0 < (SECS + 5) * 1000 && (r = c_tcp_recv(h, buf, sizeof(buf), 2000)) != -1) {
        if (r > 0) { n += r; last = c_millis(); }
        else if (n && c_millis() - last > 1500) break;
        if (r < -1) break;
    }
    *ms = last - t0;
    return n;
}

int main(int argc, char **argv) {
    int port = 5201;
    uint64_t ms;
    cmd_start(argc, argv);
    memset(buf, 0x5a, sizeof(buf));
    if (argc >= 2 && !strcmp(argv[1], "-s")) {
        int l;
        if (argc >= 3) port = atoi(argv[2]);
        if ((l = c_tcp_listen(port)) < 0) { fail("cannot wait on port %d: %s", port, why(l)); return 1; }
        printf("waiting on port %d (Ctrl+C ends) -- the firewall must let it in (fw)\n", port);
        for (;;) {
            unsigned ip;
            int p, h = c_tcp_accept(l, -1, &ip, &p);
            unsigned long long n;
            if (h < 0) continue;
            printf("%s: ", c_ip_text(ip)); fflush(stdout);
            n = drink(h, &ms);
            show("received", n, ms);
            n = pour(h, &ms);
            printf("%s: ", c_ip_text(ip));
            show("sent", n, ms);
            c_tcp_close(h);
        }
    }
    if (argc < 2) { fail("speed -s [PORT]  |  speed HOST [PORT]"); return 2; }
    if (argc >= 3) port = atoi(argv[2]);
    {
        unsigned ip;
        int h;
        unsigned long long n;
        if (!net_resolve(argv[1], &ip)) return 2;
        if ((h = c_tcp_connect(ip, port, 5000)) < 0) { fail("%s port %d: %s (is \"speed -s\" running there?)", argv[1], port, why(h)); return 1; }
        printf("to %s, %d s each way ...\n", argv[1], SECS);
        n = pour(h, &ms);
        show("sending", n, ms);
        n = drink(h, &ms);
        show("receiving", n, ms);
        c_tcp_close(h);
    }
    return 0;
}
