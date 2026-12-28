/* Colibri Lite -- talking DNS directly (dig). One question over UDP, the whole answer read. */
#pragma once
#include "common.h"

typedef struct { char name[128]; int type, section; unsigned ttl; char text[300]; } DnsRecord;   /* section 0 answer, 1 authority, 2 extra */
typedef struct { int rcode, truncated, ms, n; DnsRecord rec[40]; } DnsAnswer;

static const struct { const char *n; int t; } dns_types[] = {
    {"A", 1}, {"NS", 2}, {"CNAME", 5}, {"SOA", 6}, {"PTR", 12}, {"MX", 15}, {"TXT", 16},
    {"AAAA", 28}, {"SRV", 33}, {"CAA", 257}, {"ANY", 255}, {0, 0}};

static int dns_type_number(const char *s) {
    for (int i = 0; dns_types[i].n; i++) if (!strcasecmp(s, dns_types[i].n)) return dns_types[i].t;
    return -1;
}
static const char *dns_type_name(int t) {
    static char b[16];
    for (int i = 0; dns_types[i].n; i++) if (dns_types[i].t == t) return dns_types[i].n;
    snprintf(b, sizeof(b), "TYPE%d", t);
    return b;
}
static const char *dns_rcode_text(int r) {
    static const char *t[] = {"ok", "the question was wrong (FORMERR)", "the server failed (SERVFAIL)",
                              "no such name (NXDOMAIN)", "not supported (NOTIMP)", "refused (REFUSED)"};
    return r >= 0 && r < 6 ? t[r] : "error";
}

/* a name at p (with pointers back into the message); returns the position after it, or -1 */
static int dns_name(const unsigned char *m, int len, int p, char *out, int max) {
    int o = 0, end = -1, jumps = 0;
    while (p < len) {
        int l = m[p];
        if (!l) { if (end < 0) end = p + 1; break; }
        if ((l & 0xc0) == 0xc0) {
            if (p + 1 >= len || ++jumps > 20) return -1;
            if (end < 0) end = p + 2;
            p = (l & 0x3f) << 8 | m[p + 1];
            continue;
        }
        if (p + 1 + l > len) return -1;
        for (int i = 0; i < l && o < max - 2; i++) out[o++] = (char)m[p + 1 + i];
        if (o < max - 1) out[o++] = '.';
        p += 1 + l;
    }
    if (p >= len) return -1;
    if (!o) out[o++] = '.';
    out[o] = 0;
    return end;
}

static void dns_rdata(const unsigned char *m, int len, int p, int type, int rl, char *out, int max) {
    char a[128], b[128];
    out[0] = 0;
    if (type == 1 && rl == 4) snprintf(out, max, "%u.%u.%u.%u", m[p], m[p + 1], m[p + 2], m[p + 3]);
    else if (type == 28 && rl == 16) {
        int o = 0;
        for (int i = 0; i < 16; i += 2) o += snprintf(out + o, max - o, i ? ":%x" : "%x", m[p + i] << 8 | m[p + i + 1]);
    } else if (type == 2 || type == 5 || type == 12) { if (dns_name(m, len, p, out, max) < 0) snprintf(out, max, "?"); }
    else if (type == 15 && rl > 2) { dns_name(m, len, p + 2, a, sizeof(a)); snprintf(out, max, "%d %s", m[p] << 8 | m[p + 1], a); }
    else if (type == 33 && rl > 6) {
        dns_name(m, len, p + 6, a, sizeof(a));
        snprintf(out, max, "%d %d %d %s", m[p] << 8 | m[p + 1], m[p + 2] << 8 | m[p + 3], m[p + 4] << 8 | m[p + 5], a);
    } else if (type == 6) {
        int q = dns_name(m, len, p, a, sizeof(a)), r = q > 0 ? dns_name(m, len, q, b, sizeof(b)) : -1;
        if (r > 0 && r + 20 <= len) {
            unsigned v[5];
            for (int i = 0; i < 5; i++) v[i] = (unsigned)m[r + 4 * i] << 24 | m[r + 4 * i + 1] << 16 | m[r + 4 * i + 2] << 8 | m[r + 4 * i + 3];
            snprintf(out, max, "%s %s %u %u %u %u %u", a, b, v[0], v[1], v[2], v[3], v[4]);
        }
    } else if (type == 16) {
        int o = 0, q = p;
        while (q < p + rl && o < max - 4) {
            int l = m[q++];
            out[o++] = '"';
            for (int i = 0; i < l && q < p + rl && o < max - 3; i++, q++) out[o++] = m[q] >= 32 && m[q] < 127 ? (char)m[q] : '?';
            out[o++] = '"';
            if (q < p + rl) out[o++] = ' ';
        }
        out[o] = 0;
    } else if (type == 257 && rl > 2) {
        int tl = m[p + 1];
        snprintf(out, max, "%d %.*s \"%.*s\"", m[p], tl, (const char *)m + p + 2, rl - 2 - tl, (const char *)m + p + 2 + tl);
    } else {
        int o = snprintf(out, max, "(%d bytes)", rl);
        for (int i = 0; i < rl && i < 32 && o < max - 3; i++) o += snprintf(out + o, max - o, " %02x", m[p + i]);
    }
}

/* ask server (port 53): 0 = an answer came (look at rcode), -1 = none */
static int dns_query(unsigned server, const char *name, int type, DnsAnswer *ans) {
    unsigned char q[300];
    static CUdpPacket pk;
    unsigned short id;
    int n = 12, h, got = 0;
    uint64_t t0;
    memset(ans, 0, sizeof(*ans));
    c_random(&id, 2);
    memset(q, 0, 12);
    q[0] = id >> 8; q[1] = id & 255; q[2] = 1;           /* please look further (recursion) */
    q[5] = 1;                                            /* one question */
    for (const char *s = name; *s && n < 280;) {
        const char *dot = strchr(s, '.');
        int l = dot ? (int)(dot - s) : (int)strlen(s);
        if (l > 63) return -1;
        if (l) { q[n++] = (unsigned char)l; memcpy(q + n, s, l); n += l; }
        s += l + (dot ? 1 : 0);
        if (!dot) break;
    }
    q[n++] = 0;
    q[n++] = type >> 8; q[n++] = type & 255; q[n++] = 0; q[n++] = 1;
    if ((h = c_udp_open(0)) < 0) return -1;
    t0 = c_millis();
    for (int tries = 0; tries < 3 && !got; tries++) {
        c_udp_send(h, q, n, server, 53);
        while (c_millis() - t0 < (uint64_t)(tries + 1) * 1500) {
            int l = c_udp_recv(h, &pk, 300);
            if (l >= 12 && pk.ip == server && pk.port == 53 && pk.data[0] == q[0] && pk.data[1] == q[1]) { got = l; break; }
        }
    }
    c_udp_close(h);
    if (!got) return -1;
    ans->ms = (int)(c_millis() - t0);
    {
        const unsigned char *m = pk.data;
        int len = got, p = 12, counts[3];
        char skip[128];
        ans->rcode = m[3] & 15;
        ans->truncated = (m[2] & 2) != 0;
        for (int i = 0; i < (m[4] << 8 | m[5]) && p > 0; i++) { p = dns_name(m, len, p, skip, sizeof(skip)); if (p > 0) p += 4; }
        counts[0] = m[6] << 8 | m[7]; counts[1] = m[8] << 8 | m[9]; counts[2] = m[10] << 8 | m[11];
        for (int s = 0; s < 3; s++)
            for (int i = 0; i < counts[s] && p > 0 && p < len; i++) {
                DnsRecord *r = &ans->rec[ans->n];
                int rl;
                if ((p = dns_name(m, len, p, r->name, sizeof(r->name))) < 0 || p + 10 > len) break;
                r->type = m[p] << 8 | m[p + 1];
                r->ttl = (unsigned)m[p + 4] << 24 | m[p + 5] << 16 | m[p + 6] << 8 | m[p + 7];
                rl = m[p + 8] << 8 | m[p + 9];
                p += 10;
                if (p + rl > len) break;
                r->section = s;
                if (r->type != 41) {                             /* not the EDNS pseudo record */
                    dns_rdata(m, len, p, r->type, rl, r->text, sizeof(r->text));
                    if (ans->n < 40) ans->n++;
                }
                p += rl;
            }
    }
    return 0;
}
