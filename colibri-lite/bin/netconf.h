/* Colibri Lite -- reading /system/net.conf (shared by netd, netconf and fw).

   One setting per line, # starts a comment. Words:

     zone cable|wifi|lte local|outside      which side a card is on
     default local|outside allow|deny       when no rule matches
     stealth local|outside on|off           on = never answer what is not allowed
     address dhcp                           ask the router for an address
     address 192.168.1.50/24 gateway 192.168.1.1
     dns 9.9.9.9 | dns router
     ntp pool.ntp.org | ntp off             set the clock from this time server (netd)
     allow|deny local|outside|any [tcp|udp|ping|any] [PORT | LOW-HIGH] [from IP[/BITS]]

   Rules count from the top: the first that fits decides. */
#pragma once
#include "common.h"

#define NETCONF_PATH "/system/net.conf"

typedef struct {
    CNetConf conf;
    CFwRule rules[64];
    int nrules;
    char ntp[64];                   /* time server ("" = none) */
    int bad;                        /* lines not understood */
} NetSetup;

static void netconf_defaults(NetSetup *s) {
    memset(s, 0, sizeof(*s));
    s->conf.zone_cable = C_ZONE_LOCAL;
    s->conf.zone_wifi = C_ZONE_OUTSIDE;
    s->conf.zone_lte = C_ZONE_OUTSIDE;
    s->conf.allow_local = 1;
    s->conf.allow_outside = 0;
    s->conf.stealth_local = 0;
    s->conf.stealth_outside = 1;
}

static int nc_words(char *line, char **w, int max) {
    int n = 0;
    char *h = strchr(line, '#');
    if (h) *h = 0;
    for (char *p = line; *p && n < max; ) {
        while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') p++;
        if (!*p) break;
        w[n++] = p;
        while (*p && *p != ' ' && *p != '\t' && *p != '\r' && *p != '\n') p++;
        if (*p) *p++ = 0;
    }
    return n;
}
static int nc_side(const char *w) { return !strcmp(w, "local") ? C_ZONE_LOCAL : !strcmp(w, "outside") ? C_ZONE_OUTSIDE : !strcmp(w, "any") || !strcmp(w, "both") ? C_ZONE_BOTH : -1; }
static int nc_port(const char *w, int *v) {
    char *e;
    long n = strtol(w, &e, 10);
    if (e == w || n < 1 || n > 65535) return 0;
    *v = (int)n;
    return (int)(e - w);
}

/* one line into s. 1 = fine (or empty), 0 = not understood (why: a few words) */
static int netconf_line(NetSetup *s, const char *text, const char **why) {
    char buf[256], *w[16];
    int n;
    snprintf(buf, sizeof(buf), "%s", text);
    n = nc_words(buf, w, 16);
    *why = "";
    if (!n) return 1;
    if (!strcmp(w[0], "zone")) {
        int z = n == 3 ? nc_side(w[2]) : -1;
        if (z < 0 || z == C_ZONE_BOTH) { *why = "zone cable|wifi|lte local|outside"; return 0; }
        if (!strcmp(w[1], "cable")) s->conf.zone_cable = (unsigned char)z;
        else if (!strcmp(w[1], "wifi")) s->conf.zone_wifi = (unsigned char)z;
        else if (!strcmp(w[1], "lte")) s->conf.zone_lte = (unsigned char)z;
        else { *why = "which card? cable, wifi or lte"; return 0; }
        return 1;
    }
    if (!strcmp(w[0], "default") || !strcmp(w[0], "stealth")) {
        int z = n == 3 ? nc_side(w[1]) : -1, on;
        if (z < 0 || z == C_ZONE_BOTH) { *why = "local or outside?"; return 0; }
        if (!strcmp(w[0], "default")) {
            if (strcmp(w[2], "allow") && strcmp(w[2], "deny")) { *why = "allow or deny?"; return 0; }
            on = !strcmp(w[2], "allow");
            if (z == C_ZONE_LOCAL) s->conf.allow_local = (unsigned char)on; else s->conf.allow_outside = (unsigned char)on;
        } else {
            if (strcmp(w[2], "on") && strcmp(w[2], "off")) { *why = "on or off?"; return 0; }
            on = !strcmp(w[2], "on");
            if (z == C_ZONE_LOCAL) s->conf.stealth_local = (unsigned char)on; else s->conf.stealth_outside = (unsigned char)on;
        }
        return 1;
    }
    if (!strcmp(w[0], "address")) {
        unsigned ip, mask, gw, m2;
        if (n == 2 && !strcmp(w[1], "dhcp")) { s->conf.static_addr = 0; return 1; }
        if (n == 4 && !strcmp(w[2], "gateway") && strchr(w[1], '/') && c_parse_ip(w[1], &ip, &mask) && c_parse_ip(w[3], &gw, &m2)) {
            s->conf.static_addr = 1; s->conf.ip = ip; s->conf.mask = mask; s->conf.gateway = gw;
            return 1;
        }
        *why = "address dhcp  or  address 192.168.1.50/24 gateway 192.168.1.1";
        return 0;
    }
    if (!strcmp(w[0], "dns")) {
        unsigned ip, m;
        if (n == 2 && !strcmp(w[1], "router")) { s->conf.dns = 0; return 1; }
        if (n == 2 && c_parse_ip(w[1], &ip, &m)) { s->conf.dns = ip; return 1; }
        *why = "dns 9.9.9.9  or  dns router";
        return 0;
    }
    if (!strcmp(w[0], "ntp")) {                 /* one to three time servers, space between */
        if (n == 2 && !strcmp(w[1], "off")) { s->ntp[0] = 0; return 1; }
        if (n >= 2 && n <= 4) {
            int k = 0;
            for (int i = 1; i < n; i++) k += snprintf(s->ntp + k, sizeof(s->ntp) > (size_t)k ? sizeof(s->ntp) - k : 0, "%s%s", i > 1 ? " " : "", w[i]);
            if (k < (int)sizeof(s->ntp)) return 1;
        }
        *why = "ntp 0.pool.ntp.org 1.pool.ntp.org  (1 to 3 servers, short names)  or  ntp off";
        return 0;
    }
    if (!strcmp(w[0], "allow") || !strcmp(w[0], "deny")) {
        CFwRule r;
        int i = 1, z;
        memset(&r, 0, sizeof(r));
        r.allow = !strcmp(w[0], "allow");
        if (n < 2 || (z = nc_side(w[1])) < 0) { *why = "allow|deny local|outside|any ..."; return 0; }
        r.zone = (unsigned char)z;
        for (i = 2; i < n; i++) {
            int lo, hi, k;
            if (!strcmp(w[i], "tcp")) r.proto = 6;
            else if (!strcmp(w[i], "udp")) r.proto = 17;
            else if (!strcmp(w[i], "ping") || !strcmp(w[i], "icmp")) r.proto = 1;
            else if (!strcmp(w[i], "any")) r.proto = 0;
            else if (!strcmp(w[i], "from") && i + 1 < n) {
                if (!c_parse_ip(w[++i], &r.ip, &r.mask)) { *why = "from 10.0.0.5 or from 10.0.0.0/24"; return 0; }
            } else if ((k = nc_port(w[i], &lo)) != 0) {
                hi = lo;
                if (w[i][k] == '-' && !nc_port(w[i] + k + 1, &hi)) { *why = "ports: 22 or 8000-8100"; return 0; }
                if (w[i][k] != 0 && w[i][k] != '-') { *why = "ports: 22 or 8000-8100"; return 0; }
                if (hi < lo) { *why = "the port range goes from low to high"; return 0; }
                r.port_lo = (unsigned short)lo; r.port_hi = (unsigned short)hi;
            } else { *why = "unknown word in the rule"; return 0; }
        }
        if (r.port_hi && r.proto == 1) { *why = "ping has no ports"; return 0; }
        if (s->nrules >= 64) { *why = "at most 64 rules"; return 0; }
        s->rules[s->nrules++] = r;
        return 1;
    }
    *why = "unknown setting";
    return 0;
}

/* the whole file (missing file = the defaults). report: print what is wrong */
static void netconf_read(NetSetup *s, int report) {
    FILE *f = fopen(NETCONF_PATH, "r");
    char line[256];
    int no = 0;
    netconf_defaults(s);
    if (!f) return;
    while (fgets(line, sizeof(line), f)) {
        const char *why;
        no++;
        if (!netconf_line(s, line, &why)) {
            s->bad++;
            if (report) { line[strcspn(line, "\r\n")] = 0; printf("line %d: %s\n    (%s)\n", no, line, why); }
        }
    }
    fclose(f);
}

/* a rule in words, like it is written in the file */
static void netconf_rule_text(const CFwRule *r, char *out, int max) {
    char from[48] = "", ports[24] = "";
    if (r->mask) {
        int bits = 0;
        for (unsigned m = r->mask; m & 0x80000000u; m <<= 1) bits++;
        if (bits == 32) snprintf(from, sizeof(from), " from %s", c_ip_text(r->ip));
        else snprintf(from, sizeof(from), " from %s/%d", c_ip_text(r->ip), bits);
    }
    if (r->port_hi) {
        if (r->port_lo == r->port_hi) snprintf(ports, sizeof(ports), " %u", r->port_lo);
        else snprintf(ports, sizeof(ports), " %u-%u", r->port_lo, r->port_hi);
    }
    snprintf(out, max, "%s %s%s%s%s", r->allow ? "allow" : "deny", r->zone == C_ZONE_LOCAL ? "local" : r->zone == C_ZONE_OUTSIDE ? "outside" : "any",
             r->proto == 6 ? " tcp" : r->proto == 17 ? " udp" : r->proto == 1 ? " ping" : "", ports, from);
}

/* --- changing the file (needs sudo: /system is locked otherwise) -------------- */
static int netconf_lines(char lines[][256], int max) {
    FILE *f = fopen(NETCONF_PATH, "r");
    int n = 0;
    if (!f) return 0;
    while (n < max && fgets(lines[n], 256, f)) { lines[n][strcspn(lines[n], "\r\n")] = 0; n++; }
    fclose(f);
    return n;
}
/* words -> one checked line at the end of the file. 0 = fine */
static int netconf_add(int argc, char **argv) {
    static char lines[512][256];
    char line[256] = "";
    const char *why;
    NetSetup test;
    int n;
    for (int i = 0; i < argc; i++) {
        if (strlen(line) + strlen(argv[i]) + 2 >= sizeof(line)) { fail("too long"); return 2; }
        if (i) strcat(line, " ");
        strcat(line, argv[i]);
    }
    netconf_defaults(&test);
    if (!netconf_line(&test, line, &why) || !line[0]) { fail("not understood: %s  (%s)", line, why); return 2; }
    (void)lines; (void)n;
    /* settings are fixed when Colibri is built (config/README.md): the line is only checked */
    printf("fine: %s\nThe network settings cannot change while Colibri runs. Put this line into\n"
           "config/net.conf and build again (python3 build.py).\n", line);
    return 0;
}
