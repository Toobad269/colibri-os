/* capture -- watch the network packets (like tcpdump).  Needs sudo.

     sudo capture                       every packet, one line each, until Ctrl+C
     sudo capture port 53               only these (all words must fit):
                    host 1.2.3.4   port 443   tcp | udp | icmp | arp   in | out
     sudo capture -c 20 ...             stop after 20 packets
     sudo capture -w FILE.pcap ...      also save them for Wireshark (first 256 bytes of each)
     sudo capture -x ...                show the bytes of each packet too

   >  went out,  <  came in.  Flags: S start, A answer, F end, R refused, P data. */
#include "nethelp.h"
#include <time.h>

typedef struct { unsigned host; int port, proto, dir; } Filter;   /* proto: 1 icmp, 6 tcp, 17 udp, 0x806 arp; dir 1 out, 2 in */

static unsigned g32(const unsigned char *p) { return (unsigned)p[0] << 24 | p[1] << 16 | p[2] << 8 | p[3]; }
static int g16(const unsigned char *p) { return p[0] << 8 | p[1]; }

/* what is in a frame: protocol, addresses, ports */
typedef struct { int proto, sport, dport, flags, ihl, plen; unsigned src, dst; const unsigned char *ip; } Seen;
static int look(const CCapture *c, Seen *s) {
    const unsigned char *d = c->data;
    memset(s, 0, sizeof(*s));
    if (c->caplen < 14) return 0;
    if (g16(d + 12) == 0x0806) { s->proto = 0x806; if (c->caplen >= 42) { s->src = g32(d + 28); s->dst = g32(d + 38); } return 1; }
    if (g16(d + 12) != 0x0800 || c->caplen < 34) return 0;
    s->ip = d + 14;
    s->ihl = (s->ip[0] & 15) * 4;
    s->proto = s->ip[9];
    s->src = g32(s->ip + 12);
    s->dst = g32(s->ip + 16);
    s->plen = g16(s->ip + 2) - s->ihl;
    if ((s->proto == 6 || s->proto == 17) && 14 + s->ihl + 4 <= c->caplen) {
        s->sport = g16(s->ip + s->ihl);
        s->dport = g16(s->ip + s->ihl + 2);
        if (s->proto == 6 && 14 + s->ihl + 14 <= c->caplen) { s->flags = s->ip[s->ihl + 13]; s->plen -= (s->ip[s->ihl + 12] >> 4) * 4; }
        if (s->proto == 17) s->plen -= 8;
    }
    return 1;
}

static int fits(const CCapture *c, const Seen *s, const Filter *f) {
    if (f->dir && f->dir != (c->out ? 1 : 2)) return 0;
    if (f->proto && f->proto != s->proto) return 0;
    if (f->host && f->host != s->src && f->host != s->dst) return 0;
    if (f->port && f->port != s->sport && f->port != s->dport) return 0;
    return 1;
}

static void show(const CCapture *c, const Seen *s, uint64_t t0, int hex) {
    char a[24], b[24], what[200] = "";
    unsigned ms = (unsigned)(c->ms - t0);
    printf("%s%4u.%03u%s %s%s ", col(C_DIM), ms / 1000, ms % 1000, col(C_OFF), c->out ? ">" : "<", c->lte ? "L" : " ");
    if (s->proto == 0x806) {
        const unsigned char *d = c->data;
        c_ip_to(s->src, a); c_ip_to(s->dst, b);
        if (c->caplen >= 42 && g16(d + 20) == 1) printf("arp  who has %s? tell %s", b, a);
        else printf("arp  %s is at %02x:%02x:%02x:%02x:%02x:%02x", a, d[22], d[23], d[24], d[25], d[26], d[27]);
    } else if (s->ip) {
        c_ip_to(s->src, a); c_ip_to(s->dst, b);
        if (s->proto == 6) {
            int o = 0;
            static const char fl[] = "FSRPAU";
            what[o++] = '[';
            for (int i = 0; i < 6; i++) if (s->flags & (1 << i)) what[o++] = fl[i];
            what[o++] = ']'; what[o] = 0;
            printf("tcp  %s:%d -> %s:%d %s %d bytes", a, s->sport, b, s->dport, what, s->plen > 0 ? s->plen : 0);
        } else if (s->proto == 17) {
            printf("udp  %s:%d -> %s:%d %d bytes", a, s->sport, b, s->dport, s->plen > 0 ? s->plen : 0);
            if ((s->sport == 53 || s->dport == 53) && 14 + s->ihl + 8 + 13 < c->caplen) {   /* DNS: the name asked for */
                const unsigned char *q = s->ip + s->ihl + 8 + 12, *end = c->data + c->caplen;
                int o = 0;
                while (q < end && *q && o < 120) {
                    int l = *q++;
                    for (int i = 0; i < l && q < end && o < 120; i++) what[o++] = (char)*q++;
                    what[o++] = '.';
                }
                what[o] = 0;
                if (o) printf("  %s%s %s%s", col(C_DIM), (s->ip[s->ihl + 8 + 2] & 0x80) ? "answer for" : "asks", what, col(C_OFF));
            }
        } else if (s->proto == 1 && 14 + s->ihl + 1 < c->caplen) {
            int t = s->ip[s->ihl];
            printf("icmp %s -> %s %s", a, b, t == 8 ? "ping" : t == 0 ? "ping answer" : t == 3 ? "cannot reach" : t == 11 ? "time ran out" : "");
        } else printf("ip   %s -> %s protocol %d", a, b, s->proto);
    } else printf("type %04x, %d bytes", g16(c->data + 12), c->len);
    printf("\n");
    if (hex)
        for (int i = 0; i < c->caplen; i += 16) {
            printf("%s      %04x ", col(C_DIM), i);
            for (int j = i; j < i + 16 && j < c->caplen; j++) printf(" %02x", c->data[j]);
            printf("%s\n", col(C_OFF));
        }
}

static void put32le(FILE *f, unsigned v) { unsigned char b[4] = {v & 255, v >> 8 & 255, v >> 16 & 255, v >> 24}; fwrite(b, 1, 4, f); }

int main(int argc, char **argv) {
    static CCapture buf[64];
    Filter f = {0, 0, 0, 0};
    int count = 0, seen = 0, hex = 0;
    const char *wname = 0;
    FILE *w = 0;
    uint64_t t0 = 0;
    cmd_start(argc, argv);
    for (int i = 1; i < argc; i++) {
        const char *x = argv[i];
        unsigned m;
        if (!strcmp(x, "-c") && i + 1 < argc) count = atoi(argv[++i]);
        else if (!strcmp(x, "-w") && i + 1 < argc) wname = argv[++i];
        else if (!strcmp(x, "-x")) hex = 1;
        else if (!strcmp(x, "host") && i + 1 < argc) { if (!c_parse_ip(argv[++i], &f.host, &m)) { fail("host needs an address like 1.2.3.4"); return 2; } }
        else if (!strcmp(x, "port") && i + 1 < argc) f.port = atoi(argv[++i]);
        else if (!strcmp(x, "tcp")) f.proto = 6;
        else if (!strcmp(x, "udp")) f.proto = 17;
        else if (!strcmp(x, "icmp") || !strcmp(x, "ping")) f.proto = 1;
        else if (!strcmp(x, "arp")) f.proto = 0x806;
        else if (!strcmp(x, "in")) f.dir = 2;
        else if (!strcmp(x, "out")) f.dir = 1;
        else { fail("not understood: %s  (host IP, port N, tcp, udp, icmp, arp, in, out, -c N, -w FILE, -x)", x); return 2; }
    }
    if (!have_sudo()) { fail("watching the network needs sudo"); return 1; }
    if (c_net_capture(1, 0, 0) < 0) { fail(errno == EBUSY ? "another capture is running" : "the kernel did not start it"); return 1; }
    if (wname) {
        if (!(w = fopen(wname, "w"))) { c_net_capture(0, 0, 0); fail_missing(wname); return 1; }
        put32le(w, 0xa1b2c3d4); put32le(w, 0x00040002); put32le(w, 0); put32le(w, 0); put32le(w, 256); put32le(w, 1);
    }
    printf("%swatching%s (Ctrl+C ends) ...\n", col(C_DIM), col(C_OFF));
    for (;;) {
        int n = c_net_capture(2, buf, sizeof(buf));
        if (n < 0) { fail("the capture stopped"); break; }
        n /= (int)sizeof(CCapture);
        if (!n) { usleep(50000); continue; }
        for (int i = 0; i < n; i++) {
            Seen s;
            if (!t0) t0 = buf[i].ms;
            if (!look(&buf[i], &s) && (f.proto || f.host || f.port)) continue;
            if (!fits(&buf[i], &s, &f)) continue;
            show(&buf[i], &s, t0, hex);
            if (w) {
                struct timespec now;
                clock_gettime(CLOCK_REALTIME, &now);
                put32le(w, (unsigned)now.tv_sec); put32le(w, (unsigned)(buf[i].ms % 1000) * 1000);
                put32le(w, buf[i].caplen); put32le(w, buf[i].len);
                fwrite(buf[i].data, 1, buf[i].caplen, w);
            }
            if (count && ++seen >= count) goto done;
        }
        fflush(stdout);
    }
done:
    c_net_capture(0, 0, 0);
    if (w) { fclose(w); fprintf(stderr, "saved in %s (open it with Wireshark)\n", wname); }
    return 0;
}
