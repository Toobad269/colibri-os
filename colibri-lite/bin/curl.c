/* curl [-i] [-v] [-L] [-o FILE] [--cacert FILE] URL -- get a web page (http and https)
     -i            show the answer's head lines too
     -v            show how the connection went (TLS, certificate)
     -L            follow "moved to" answers (up to 8 times)
     -o FILE       save into FILE instead of showing it
     --cacert FILE trust the authorities in FILE instead of the system's list (own servers)
   https checks the server's certificate; the clock must be right (sudo ntp set). */
#include "nethelp.h"
#include <tls.h>

typedef struct { int h; CTls *t; } Conn;

static int conn_send(Conn *c, const void *b, int n) { return c->t ? tls_send(c->t, b, n) : c_tcp_send(c->h, b, n); }
static int conn_recv(Conn *c, void *b, int n) {
    if (c->t) { int r = tls_recv(c->t, b, n, 15000); return r > 0 ? r : -1; }
    return c_tcp_recv(c->h, b, n, 15000);
}
static void conn_close(Conn *c) { if (c->t) tls_close(c->t); else if (c->h >= 0) c_tcp_close(c->h); }

/* "http(s)://host[:port]/path" -> parts; 0 = not understood */
static int split_url(const char *url, int *tls, char *host, int hmax, int *port, char *path, int pmax) {
    const char *slash, *colon;
    int hl;
    *tls = 0;
    if (!strncmp(url, "https://", 8)) { *tls = 1; url += 8; }
    else if (!strncmp(url, "http://", 7)) url += 7;
    slash = strchr(url, '/');
    hl = slash ? (int)(slash - url) : (int)strlen(url);
    if (hl <= 0 || hl >= hmax) return 0;
    memcpy(host, url, hl); host[hl] = 0;
    snprintf(path, pmax, "%s", slash ? slash : "/");
    *port = *tls ? 443 : 80;
    if ((colon = strchr(host, ':')) != 0) { *port = atoi(colon + 1); *(char *)colon = 0; }
    return *port > 0 && *port < 65536;
}

int main(int argc, char **argv) {
    const char *outname = 0, *cacert = 0;
    char url[1024] = "", host[256], path[800], req[1400], *buf = 0;
    int head = 0, verbose = 0, follow = 0, i;
    FILE *out = stdout;
    cmd_start(argc, argv);
    for (i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "-i")) head = 1;
        else if (!strcmp(argv[i], "-v")) verbose = 1;
        else if (!strcmp(argv[i], "-L")) follow = 1;
        else if (!strcmp(argv[i], "-o") && i + 1 < argc) outname = argv[++i];
        else if (!strcmp(argv[i], "--cacert") && i + 1 < argc) cacert = argv[++i];
        else snprintf(url, sizeof(url), "%s", argv[i]);
    }
    if (!url[0]) { fail("which page? e.g. curl https://example.com"); return 2; }
    for (int hop = 0; hop < 9; hop++) {
        Conn c = {-1, 0};
        int tls, port, n, len = 0, cap = 1 << 20, status = 0;
        char *body;
        int blen;
        if (!split_url(url, &tls, host, sizeof(host), &port, path, sizeof(path))) { fail("odd address: %s", url); return 2; }
        if (tls) {
            char err[200];
            c.t = cacert ? tls_connect_ca(host, port, 10000, cacert, err, sizeof(err)) : tls_connect(host, port, 10000, err, sizeof(err));
            if (!c.t) { fail("%s", err); return 1; }
            if (verbose) fprintf(stderr, "%s* %s:%d -- %s%s\n", col(C_DIM), host, port, tls_info(c.t), col(C_OFF));
        } else {
            unsigned ip;
            if (!net_resolve(host, &ip)) return 2;
            if ((c.h = c_tcp_connect(ip, port, 8000)) < 0) { fail("%s: %s", host, c.h == -C_ECONNREFUSED ? "nobody answers on that port" : why(c.h)); return 1; }
            if (verbose) fprintf(stderr, "%s* %s:%d -- plain http, NOT encrypted%s\n", col(C_DIM), host, port, col(C_OFF));
        }
        n = snprintf(req, sizeof(req), "GET %s HTTP/1.0\r\nHost: %s\r\nUser-Agent: colibri-curl\r\nAccept: */*\r\nConnection: close\r\n\r\n", path, host);
        conn_send(&c, req, n);
        free(buf);
        buf = malloc(cap + 1);
        while (buf && (n = conn_recv(&c, buf + len, cap - len)) > 0) {
            len += n;
            if (len == cap) { char *b = realloc(buf, cap * 2 + 1); if (!b) break; buf = b; cap *= 2; }
        }
        conn_close(&c);
        if (!buf || !len) { fail("no answer"); return 1; }
        buf[len] = 0;
        body = buf; blen = len;
        for (i = 0; i + 3 < len; i++)
            if (!memcmp(buf + i, "\r\n\r\n", 4)) { body = buf + i + 4; blen = len - i - 4; break; }
        sscanf(buf, "HTTP/%*s %d", &status);
        if (verbose) fprintf(stderr, "%s* answer %d%s\n", col(C_DIM), status, col(C_OFF));
        if (follow && status >= 301 && status <= 308 && status != 304) {
            char *loc = 0;
            for (char *p = buf; p < body; p++) if ((p == buf || p[-1] == '\n') && !strncasecmp(p, "location:", 9)) { loc = p + 9; break; }
            if (loc) {
                char to[1024];
                int k = 0;
                while (*loc == ' ') loc++;
                while (loc < body && *loc != '\r' && *loc != '\n' && k < (int)sizeof(to) - 1) to[k++] = *loc++;
                to[k] = 0;
                if (to[0] == '/') snprintf(url, sizeof(url), "%s://%s:%d%s", tls ? "https" : "http", host, port, to);
                else snprintf(url, sizeof(url), "%s", to);
                if (verbose) fprintf(stderr, "%s* moved to %s%s\n", col(C_DIM), url, col(C_OFF));
                continue;
            }
        }
        if (outname && !(out = fopen(outname, "w"))) { fail_missing(outname); return 1; }
        if (head) fwrite(buf, 1, (size_t)(body - buf), out);
        fwrite(body, 1, blen, out);
        if (out != stdout) { fclose(out); fprintf(stderr, "saved %d bytes in %s\n", blen, outname); }
        return status >= 400 ? 1 : 0;
    }
    fail("moved too often");
    return 1;
}
