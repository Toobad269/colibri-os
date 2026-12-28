/* whois NAME|ADDRESS -- who owns a domain or an address
     whois example.com        asks whois.iana.org, then the registry it names
     whois 9.9.9.9            the same for an address (its network and owner)
     whois -h SERVER NAME     ask this whois server directly */
#include "nethelp.h"

/* one question to SERVER port 43: the whole answer into buf, its length, or -1 */
static int ask(const char *server, const char *q, char *buf, int max) {
    unsigned ip;
    int h, n, len = 0;
    char line[300];
    if (!net_resolve(server, &ip)) return -1;
    if ((h = c_tcp_connect(ip, 43, 8000)) < 0) { fail("%s: %s", server, why(h)); return -1; }
    n = snprintf(line, sizeof(line), "%s\r\n", q);
    c_tcp_send(h, line, n);
    while (len < max - 1 && (n = c_tcp_recv(h, buf + len, max - 1 - len, 10000)) > 0) len += n;
    c_tcp_close(h);
    buf[len] = 0;
    return len;
}

/* "refer: whois.verisign-grs.com" or "whois: ..." in the IANA answer: the next server */
static int refer(const char *a, char *out, int max) {
    for (const char *p = a; *p; ) {
        const char *e = strchr(p, '\n');
        int l = e ? (int)(e - p) : (int)strlen(p);
        if ((l > 6 && !strncasecmp(p, "refer:", 6)) || (l > 6 && !strncasecmp(p, "whois:", 6))) {
            const char *v = p + 6;
            int k = 0;
            while (*v == ' ' || *v == '\t') v++;
            while (v < p + l && *v > ' ' && k < max - 1) out[k++] = *v++;
            out[k] = 0;
            if (k) return 1;
        }
        if (!e) break;
        p = e + 1;
    }
    return 0;
}

int main(int argc, char **argv) {
    static char a[65536];
    const char *server = "whois.iana.org", *q = 0;
    char next[128];
    int direct = 0;
    cmd_start(argc, argv);
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "-h") && i + 1 < argc) { server = argv[++i]; direct = 1; }
        else q = argv[i];
    }
    if (!q) { fail("whois NAME | whois ADDRESS | whois -h SERVER NAME"); return 2; }
    if (ask(server, q, a, sizeof(a)) < 0) return 1;
    if (!direct && refer(a, next, sizeof(next)) && strcasecmp(next, server)) {
        printf("%s(asked %s, it points to %s)%s\n", col(C_DIM), server, next, col(C_OFF));
        if (ask(next, q, a, sizeof(a)) < 0) return 1;
    }
    fputs(a, stdout);
    return 0;
}
