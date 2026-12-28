/* nc -- talk to a port directly (netcat)
     nc HOST PORT          connect: what you type goes there, the answer shows here
     nc -l PORT            wait for someone to connect to this computer
     nc -u HOST PORT       the same with UDP;  nc -u -l PORT  shows UDP that arrives
     nc -z HOST PORT       only check: is the port open? (answer in the exit code)
   Ctrl+D ends your side, Ctrl+C ends nc. */
#include "nethelp.h"

static int stdin_open = 1;
static int read_stdin(char *buf, int max) {         /* >0 bytes, 0 nothing now, -1 the end */
    int n;
    if (!stdin_open) return 0;
    n = (int)read(0, buf, max);
    if (n == 0) { stdin_open = 0; return -1; }
    return n < 0 ? 0 : n;
}

static int tcp_talk(int h) {
    char buf[4096];
    for (;;) {
        int n = read_stdin(buf, sizeof(buf));
        if (n > 0 && c_tcp_send(h, buf, n) < 0) { fail("the connection broke"); return 1; }
        n = c_tcp_recv(h, buf, sizeof(buf), 20);
        if (n > 0) { fwrite(buf, 1, n, stdout); fflush(stdout); }
        else if (n == -1) break;                    /* the other side is done */
        else if (n < -1) { fail("the connection broke"); return 1; }
    }
    c_tcp_close(h);
    return 0;
}

int main(int argc, char **argv) {
    int udp = 0, listen = 0, check = 0, i, port = 0;
    const char *host = 0;
    unsigned ip = 0;
    cmd_start(argc, argv);
    for (i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "-u")) udp = 1;
        else if (!strcmp(argv[i], "-l")) listen = 1;
        else if (!strcmp(argv[i], "-z")) check = 1;
        else if (!host && !listen) host = argv[i];
        else port = atoi(argv[i]);
    }
    if (listen && !port && host) port = atoi(host), host = 0;
    if (port <= 0 || port > 65535 || (!listen && !host)) { fail("nc HOST PORT, or nc -l PORT (see: the top of nc.c)"); return 2; }
    if (host && !net_resolve(host, &ip)) return 2;
    fcntl(0, F_SETFL, O_NONBLOCK);
    if (udp) {
        CUdpPacket pk;
        int h = c_udp_open(listen ? port : 0);
        if (h < 0) { fail("UDP port %d: %s", port, why(h)); return 1; }
        for (;;) {
            char buf[1472];
            int n = read_stdin(buf, sizeof(buf));
            if (n > 0 && ip) c_udp_send(h, buf, n, ip, port);
            if (n < 0 && !listen) break;
            n = c_udp_recv(h, &pk, 20);
            if (n > 0) {
                if (listen && !ip) { ip = pk.ip; port = pk.port; fprintf(stderr, "%s(from %s:%d)%s\n", col(C_DIM), c_ip_text(pk.ip), pk.port, col(C_OFF)); }
                fwrite(pk.data, 1, n, stdout); fflush(stdout);
            }
        }
        c_udp_close(h);
        return 0;
    }
    if (listen) {
        unsigned from;
        int fport, h, l = c_tcp_listen(port);
        if (l < 0) { fail("port %d: %s", port, l == -C_EPERM ? "ports below 1024 need sudo" : l == -C_EBUSY ? "already used" : why(l)); return 1; }
        fprintf(stderr, "%swaiting on port %d (the firewall decides who may come in)%s\n", col(C_DIM), port, col(C_OFF));
        h = c_tcp_accept(l, -1, &from, &fport);
        c_tcp_unlisten(l);
        if (h < 0) { fail("%s", why(h)); return 1; }
        fprintf(stderr, "%s%s:%d connected%s\n", col(C_DIM), c_ip_text(from), fport, col(C_OFF));
        return tcp_talk(h);
    }
    {
        int h = c_tcp_connect(ip, port, 5000);
        if (h < 0) {
            if (!check) fail("%s port %d: %s", host, port, h == -C_ECONNREFUSED ? "closed" : h == -C_ETIMEDOUT ? "no answer" : why(h));
            return 1;
        }
        if (check) { printf("%s port %d is open\n", host, port); c_tcp_close(h); return 0; }
        return tcp_talk(h);
    }
}
