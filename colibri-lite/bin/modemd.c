/* modemd -- the modem service (LTE / 4G / 3G, any modem that speaks the standard AT commands).

   Started by the kernel. It
     - finds the modem on COM2..COM4 (the port that answers "AT"),
     - unlocks the SIM (PIN from the settings, only one try per start: a wrong PIN
       three times locks the SIM card),
     - watches network, operator and signal and writes them to /system/modem/status,
     - receives SMS and hands them to the control service (/system/control/sms-in/),
       sends the SMS found in /system/modem/outbox/,
     - connects the mobile data (PPP over a second modem port) and hands the IP
       packets to the kernel, which uses them when the cable is not connected.

   /system/modem.conf:
       port auto          the AT port: auto, com2, com3, com4
       data_port auto     the data port: auto (the next port that answers), com3, none
       pin 1234           the SIM card's PIN (if it has one)
       apn internet       the operator's access point name
       apn_user NAME      the sign-in for a private APN, if the operator gave one (PAP)
       apn_password PW
       data on            mobile data: on / off
       sms on             receive and send SMS: on / off */
#include "common.h"
#include <time.h>
#include <dirent.h>

#define STATUS "/system/modem/status"
#define OUTBOX "/system/modem/outbox"
#define SMS_IN "/system/control/sms-in"

static struct { char port[8], data_port[8], pin[16], apn[64], apn_user[64], apn_pass[64]; int data, sms; } cf;
static int at_port, data_port;
static char model[64] = "?", sim_state[32] = "?", oper[48] = "?", reg_text[48] = "?";
static int rssi_dbm = 0;
static long sms_in_count, sms_out_count;
static int pin_tried;

static void say(const char *f, const char *a) { printf("modemd: "); printf(f, a); printf("\n"); fflush(stdout); }

static void load_conf(void) {
    FILE *f = fopen("/system/modem.conf", "r");
    char line[160];
    strcpy(cf.port, "auto"); strcpy(cf.data_port, "auto"); cf.pin[0] = 0; strcpy(cf.apn, "internet"); cf.apn_user[0] = cf.apn_pass[0] = 0;
    cf.data = 1; cf.sms = 1;
    if (!f) return;
    while (fgets(line, sizeof(line), f)) {
        char k[24], v[80];
        if (line[0] == '#' || sscanf(line, "%23s %79s", k, v) != 2) continue;
        if (!strcmp(k, "port")) snprintf(cf.port, sizeof(cf.port), "%s", v);
        else if (!strcmp(k, "data_port")) snprintf(cf.data_port, sizeof(cf.data_port), "%s", v);
        else if (!strcmp(k, "pin")) snprintf(cf.pin, sizeof(cf.pin), "%s", v);
        else if (!strcmp(k, "apn")) snprintf(cf.apn, sizeof(cf.apn), "%s", v);
        else if (!strcmp(k, "apn_user")) snprintf(cf.apn_user, sizeof(cf.apn_user), "%s", v);
        else if (!strcmp(k, "apn_password")) snprintf(cf.apn_pass, sizeof(cf.apn_pass), "%s", v);
        else if (!strcmp(k, "data")) cf.data = !strcmp(v, "on");
        else if (!strcmp(k, "sms")) cf.sms = !strcmp(v, "on");
    }
    fclose(f);
}

/* --- AT commands ------------------------------------------------------------------ */
static char unsol[8][160];                  /* lines the modem sent by itself (+CMTI: a new SMS) */
static int nunsol;

static char lbuf[5][512];                   /* what came from each port and is not a full line yet */
static int llen[5];
static int read_line(int port, char *line, int max, long until) {
    char (*buf)[512] = lbuf;
    int *len = llen;
    for (;;) {
        char *nl;
        int n;
        buf[port][len[port]] = 0;
        nl = buf[port] + strcspn(buf[port], "\r\n");
        if (!*nl) nl = 0;
        if (nl || (len[port] >= 2 && !strncmp(buf[port], "> ", 2))) {
            int l = nl ? (int)(nl - buf[port]) : 2, skip = nl ? l + 1 : 2;
            if (l >= max) l = max - 1;
            memcpy(line, buf[port], (size_t)l);
            line[l] = 0;
            memmove(buf[port], buf[port] + skip, (size_t)(len[port] - skip + 1));
            len[port] -= skip;
            if (!l) continue;                       /* empty line */
            return 1;
        }
        n = c_serial_read(port, buf[port] + len[port], (int)sizeof(buf[0]) - 1 - len[port]);
        if (n > 0) { len[port] += n; continue; }
        if (len[port] >= (int)sizeof(buf[0]) - 1) len[port] = 0;
        if (now_ms() > until) return 0;
        usleep(5000);
    }
}

static int unsolicited(const char *l) {
    if (!strncmp(l, "+CMTI:", 6) || !strncmp(l, "RING", 4) || !strncmp(l, "+CREG:", 6) || !strncmp(l, "+CEREG:", 7)) {
        if (nunsol < 8) snprintf(unsol[nunsol++], 160, "%s", l);
        return 1;
    }
    return 0;
}

/* send a command, collect the answer lines (without the echo and OK) in out; 1 = OK */
static int at(const char *cmd, char *out, int max, int ms) {
    char line[256];
    long until = now_ms() + ms;
    int used = 0;
    if (out) out[0] = 0;
    c_serial_write(at_port, cmd, (int)strlen(cmd));
    c_serial_write(at_port, "\r", 1);
    while (read_line(at_port, line, sizeof(line), until)) {
        if (!strcmp(line, cmd)) continue;          /* the modem's echo */
        if (!strcmp(line, "OK")) return 1;
        if (!strcmp(line, "ERROR") || !strncmp(line, "+CME ERROR", 10) || !strncmp(line, "+CMS ERROR", 10)) {
            if (out) snprintf(out, (size_t)max, "%s", line);
            return 0;
        }
        if (unsolicited(line) && strncmp(cmd, "AT+CREG?", 8) && strncmp(cmd, "AT+CEREG?", 9)) continue;
        if (out && used < max - 2) used += snprintf(out + used, (size_t)(max - used), "%s\n", line);
    }
    return 0;
}

static int port_answers(int port) {
    char line[64];
    long until = now_ms() + 700;
    if (c_serial_open(port, 115200) < 0) return 0;
    c_serial_write(port, "AT\r", 3);
    while (read_line(port, line, sizeof(line), until)) if (!strcmp(line, "OK")) return 1;
    c_serial_close(port);
    return 0;
}

static int find_ports(void) {
    int bits = c_serial_ports();
    at_port = data_port = 0;
    for (int p = 2; p <= 4; p++) {
        char name[8];
        snprintf(name, sizeof(name), "com%d", p);
        if (!(bits & (1 << p))) continue;
        if (!at_port && (!strcmp(cf.port, "auto") || !strcmp(cf.port, name))) { if (port_answers(p)) at_port = p; continue; }
        if (at_port && !data_port && strcmp(cf.data_port, "none") && (!strcmp(cf.data_port, "auto") || !strcmp(cf.data_port, name)))
            if (port_answers(p)) data_port = p;
    }
    return at_port;
}

static void modem_setup(void) {
    char r[256];
    at("ATE0", 0, 0, 1000);
    at("AT+CMEE=2", 0, 0, 1000);
    if (at("ATI", r, sizeof(r), 2000)) {
        char *nl;
        for (char *p = r; *p; p++) if (*p == '\n') *p = ' ';
        if ((nl = strstr(r, "  "))) *nl = 0;
        snprintf(model, sizeof(model), "%s", r);
    }
    if (cf.sms) {
        at("AT+CMGF=1", 0, 0, 2000);                 /* SMS as text */
        at("AT+CSCS=\"GSM\"", 0, 0, 2000);
        at("AT+CNMI=2,1,0,0,0", 0, 0, 2000);         /* tell us about a new SMS (+CMTI) */
    }
}

static void check_sim(void) {
    char r[128];
    if (!at("AT+CPIN?", r, sizeof(r), 3000)) { snprintf(sim_state, sizeof(sim_state), "missing or broken"); return; }
    if (strstr(r, "READY")) { snprintf(sim_state, sizeof(sim_state), "ready"); return; }
    if (strstr(r, "SIM PIN")) {
        if (!cf.pin[0]) { snprintf(sim_state, sizeof(sim_state), "needs the PIN (modem.conf: pin)"); return; }
        if (pin_tried) { snprintf(sim_state, sizeof(sim_state), "PIN refused -- not tried again"); return; }
        pin_tried = 1;
        {
            char cmd[40];
            snprintf(cmd, sizeof(cmd), "AT+CPIN=\"%s\"", cf.pin);
            if (at(cmd, r, sizeof(r), 5000)) { snprintf(sim_state, sizeof(sim_state), "ready (PIN accepted)"); say("SIM unlocked%s", ""); }
            else { snprintf(sim_state, sizeof(sim_state), "PIN refused -- not tried again"); say("the SIM PIN was refused%s", ""); }
        }
        return;
    }
    if (strstr(r, "PUK")) { snprintf(sim_state, sizeof(sim_state), "locked (needs the PUK)"); return; }
    snprintf(sim_state, sizeof(sim_state), "%.30s", r);
}

static void check_network(void) {
    char r[200], *p;
    int csq = 99, stat = -1, a, b;
    if (at("AT+CSQ", r, sizeof(r), 2000) && (p = strstr(r, "+CSQ:"))) sscanf(p + 5, "%d", &csq);
    rssi_dbm = csq >= 0 && csq <= 31 ? -113 + 2 * csq : 0;
    if (at("AT+COPS?", r, sizeof(r), 5000) && (p = strchr(r, '"'))) {
        char *e = strchr(p + 1, '"');
        if (e) { *e = 0; snprintf(oper, sizeof(oper), "%s", p + 1); }
    } else snprintf(oper, sizeof(oper), "none");
    if ((at("AT+CEREG?", r, sizeof(r), 2000) && (p = strstr(r, "+CEREG:")) && sscanf(p + 7, "%d,%d", &a, &b) == 2) ||
        (at("AT+CREG?", r, sizeof(r), 2000) && (p = strstr(r, "+CREG:")) && sscanf(p + 6, "%d,%d", &a, &b) == 2))
        stat = b;
    snprintf(reg_text, sizeof(reg_text), "%s", stat == 1 ? "registered (home)" : stat == 5 ? "registered (roaming)" :
             stat == 2 ? "searching" : stat == 3 ? "refused by the network" : stat == 0 ? "not registered" : "unknown");
}

/* --- SMS --------------------------------------------------------------------------- */
static void sms_handle(int idx) {
    char cmd[32], r[600], number[40] = "", *p, *text;
    snprintf(cmd, sizeof(cmd), "AT+CMGR=%d", idx);
    if (!at(cmd, r, sizeof(r), 5000) || !(p = strstr(r, "+CMGR:"))) return;
    {   /* +CMGR: "REC UNREAD","+41791234567",,"24/12/13,10:00:00+04" */
        char *q = strchr(p, ',');
        if (q && q[1] == '"') { char *e = strchr(q + 2, '"'); if (e && e - q - 2 < (long)sizeof(number)) { memcpy(number, q + 2, (size_t)(e - q - 2)); number[e - q - 2] = 0; } }
    }
    text = strchr(p, '\n');
    text = text ? text + 1 : (char *)"";
    if ((p = strrchr(text, '\n')) && !p[1]) *p = 0;
    sms_in_count++;
    say("SMS from %s", number[0] ? number : "?");
    {   /* to the control service: one file per SMS (number, then the text) */
        char path[96];
        FILE *f;
        mkdir(SMS_IN, 0700);
        snprintf(path, sizeof(path), SMS_IN "/%ld.txt", now_ms());
        if ((f = fopen(path, "w"))) { fprintf(f, "%s\n%s", number, text); fclose(f); }
    }
    snprintf(cmd, sizeof(cmd), "AT+CMGD=%d", idx);
    at(cmd, 0, 0, 5000);
}

static void sms_check_all(void) {               /* SMS that came while we were not looking */
    char r[1200], *p = r;
    if (!at("AT+CMGL=\"ALL\"", r, sizeof(r), 8000)) return;
    while ((p = strstr(p, "+CMGL:"))) { int idx; if (sscanf(p + 6, "%d", &idx) == 1) sms_handle(idx); p += 6; }
}

static int sms_send(const char *number, const char *text) {
    char cmd[64], line[128];
    long until;
    snprintf(cmd, sizeof(cmd), "AT+CMGS=\"%s\"\r", number);
    c_serial_write(at_port, cmd, (int)strlen(cmd));
    until = now_ms() + 5000;
    while (read_line(at_port, line, sizeof(line), until)) if (!strncmp(line, ">", 1)) break;
    c_serial_write(at_port, text, (int)strlen(text) > 160 ? 160 : (int)strlen(text));
    c_serial_write(at_port, "\x1a", 1);
    until = now_ms() + 30000;
    while (read_line(at_port, line, sizeof(line), until)) {
        if (!strncmp(line, "+CMGS:", 6)) continue;
        if (!strcmp(line, "OK")) { sms_out_count++; return 1; }
        if (strstr(line, "ERROR")) return 0;
        unsolicited(line);
    }
    return 0;
}

static void outbox_send(void) {
    DIR *d = opendir(OUTBOX);
    struct dirent *e;
    if (!d) return;
    while ((e = readdir(d))) {
        char path[160], number[40], text[200];
        FILE *f;
        if (e->d_name[0] == '.') continue;
        snprintf(path, sizeof(path), OUTBOX "/%s", e->d_name);
        if (!(f = fopen(path, "r"))) continue;
        number[0] = text[0] = 0;
        if (fgets(number, sizeof(number), f)) number[strcspn(number, "\r\n")] = 0;
        {
            size_t n = fread(text, 1, sizeof(text) - 1, f);
            text[n] = 0;
        }
        fclose(f);
        unlink(path);
        if (number[0] && text[0]) say(sms_send(number, text) ? "SMS sent to %s" : "SMS to %s failed", number);
    }
    closedir(d);
}

/* --- Mobile data: PPP (RFC 1661: LCP, RFC 1332: IPCP, RFC 1334: PAP) --------------- */
static int ppp_state;                       /* 0 off, 1 dialing, 2 LCP, 3 PAP, 4 IPCP, 5 up */
static long ppp_timer, ppp_next_try, ppp_echo_at;
static int ppp_tries, lcp_acked_us, lcp_acked_them, ipcp_acked_us, ipcp_acked_them, pap_needed, echo_missed;
static uint8_t ppp_id = 1;
static uint32_t my_magic, ip_mine, ip_peer, dns1, dns2;
static int ask_dns1 = 1, ask_dns2 = 1;
static long ppp_rx, ppp_tx;

static uint16_t fcs16(const uint8_t *p, int n) {
    uint16_t f = 0xFFFF;
    while (n--) { f ^= *p++; for (int i = 0; i < 8; i++) f = f & 1 ? (uint16_t)((f >> 1) ^ 0x8408) : (uint16_t)(f >> 1); }
    return f;
}
static void ppp_send(uint16_t proto, const uint8_t *data, int len) {
    uint8_t raw[1600], out[3300];
    int n = 0, o = 0;
    uint16_t f;
    if (len > 1550) return;
    raw[n++] = 0xFF; raw[n++] = 0x03; raw[n++] = (uint8_t)(proto >> 8); raw[n++] = (uint8_t)proto;
    memcpy(raw + n, data, (size_t)len); n += len;
    f = (uint16_t)~fcs16(raw, n);
    raw[n++] = (uint8_t)f; raw[n++] = (uint8_t)(f >> 8);
    out[o++] = 0x7E;
    for (int i = 0; i < n; i++) {
        if (raw[i] < 0x20 || raw[i] == 0x7E || raw[i] == 0x7D) { out[o++] = 0x7D; out[o++] = raw[i] ^ 0x20; }
        else out[o++] = raw[i];
    }
    out[o++] = 0x7E;
    c_serial_write(data_port, out, o);
    ppp_tx++;
}
static void put32be(uint8_t *p, uint32_t v) { p[0] = (uint8_t)(v >> 24); p[1] = (uint8_t)(v >> 16); p[2] = (uint8_t)(v >> 8); p[3] = (uint8_t)v; }
static uint32_t get32be(const uint8_t *p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }

static void lcp_request(void) {
    uint8_t m[10] = { 1, ppp_id++, 0, 10, 5, 6 };
    put32be(m + 6, my_magic);
    ppp_send(0xC021, m, 10);
}
static void ipcp_request(void) {
    uint8_t m[22];
    int n = 4;
    m[0] = 1; m[1] = ppp_id++;
    m[n++] = 3; m[n++] = 6; put32be(m + n, ip_mine); n += 4;
    if (ask_dns1) { m[n++] = 129; m[n++] = 6; put32be(m + n, dns1); n += 4; }
    if (ask_dns2) { m[n++] = 131; m[n++] = 6; put32be(m + n, dns2); n += 4; }
    m[2] = 0; m[3] = (uint8_t)n;
    ppp_send(0x8021, m, n);
}
static void pap_request(void) {
    /* a normal SIM: empty name and password (what mobile networks take); a private APN:
       the sign-in the operator gave (apn_user / apn_password in modem.conf) */
    uint8_t m[140];
    int u = (int)strlen(cf.apn_user), p = (int)strlen(cf.apn_pass), n = 0;
    m[n++] = 1; m[n++] = ppp_id++; n += 2;
    m[n++] = (uint8_t)u; memcpy(m + n, cf.apn_user, (size_t)u); n += u;
    m[n++] = (uint8_t)p; memcpy(m + n, cf.apn_pass, (size_t)p); n += p;
    m[2] = (uint8_t)(n >> 8); m[3] = (uint8_t)n;
    ppp_send(0xC023, m, n);
    memset(m, 0, sizeof(m));
}

static void ppp_down(const char *why) {
    if (ppp_state == 5) c_tun_down();
    if (ppp_state) say("mobile data off: %s", why);
    ppp_state = 0;
    ppp_next_try = now_ms() + 30000;
}

/* an answer being put together: its head (code, id, length), then options. The peer says how many options
   there are, so every one is checked for room here, and nowhere else */
typedef struct { uint8_t b[1500]; int n, full; } PppAnswer;       /* 1500: the largest PPP packet (RFC 1661, MRU) */
static void answer_add(PppAnswer *a, const uint8_t *o, int ol) {
    if (ol > (int)sizeof(a->b) - a->n) { a->full = 1; return; }
    memcpy(a->b + a->n, o, (size_t)ol);
    a->n += ol;
}
static void answer_send(PppAnswer *a, uint16_t proto, int code, int id) {
    a->b[0] = (uint8_t)code; a->b[1] = (uint8_t)id;
    a->b[2] = (uint8_t)(a->n >> 8); a->b[3] = (uint8_t)a->n;
    ppp_send(proto, a->b, a->n);
}

/* the peer's Configure-Request: answer Ack, Nak or Reject */
static void config_request(uint16_t proto, const uint8_t *m, int len) {
    static PppAnswer ack, nak, rej;
    ack.n = nak.n = rej.n = 4;
    ack.full = nak.full = rej.full = 0;
    for (int i = 4; i + 2 <= len && m[i + 1] >= 2 && i + m[i + 1] <= len; i += m[i + 1]) {
        const uint8_t *o = m + i;
        int ol = o[1], ok;
        if (proto == 0xC021) {
            if (o[0] == 3 && ol >= 4) {              /* authentication: PAP yes, anything else: ask for PAP */
                if (o[2] == 0xC0 && o[3] == 0x23) { ok = 1; pap_needed = 1; }
                else { uint8_t p[4] = { 3, 4, 0xC0, 0x23 }; answer_add(&nak, p, 4); continue; }
            } else ok = o[0] == 1 || o[0] == 2 || o[0] == 5;     /* MRU, ACCM, magic number */
        } else ok = o[0] == 3;                         /* IPCP: the peer's address */
        if (proto == 0x8021 && o[0] == 3 && ol == 6) ip_peer = get32be(o + 2);
        answer_add(ok ? &ack : &rej, o, ol);
    }
    if (ack.full || nak.full || rej.full) return;    /* longer than any real request: no answer */
    if (rej.n > 4) { answer_send(&rej, proto, 4, m[1]); return; }
    if (nak.n > 4) { answer_send(&nak, proto, 3, m[1]); return; }
    answer_send(&ack, proto, 2, m[1]);
    if (proto == 0xC021) lcp_acked_them = 1; else ipcp_acked_them = 1;
}

static void ppp_frame(const uint8_t *f, int n) {
    uint16_t proto;
    int code;
    const uint8_t *m;
    if (n < 4 || fcs16(f, n) != 0xF0B8) return;                    /* damaged */
    n -= 2;
    if (f[0] == 0xFF && f[1] == 0x03) { f += 2; n -= 2; }
    if (n < 1) return;
    if (f[0] & 1) { proto = f[0]; f += 1; n -= 1; }                 /* a short protocol field */
    else { if (n < 2) return; proto = (uint16_t)(f[0] << 8 | f[1]); f += 2; n -= 2; }
    ppp_rx++;
    if (proto == 0x0021) { if (ppp_state == 5) c_tun_in(f, n); return; }
    if (n < 4) return;
    m = f; code = m[0];
    if ((m[2] << 8 | m[3]) < n) n = m[2] << 8 | m[3];
    if (proto == 0xC021) {
        if (code == 1) config_request(proto, m, n);
        else if (code == 2) lcp_acked_us = 1;
        else if (code == 3 || code == 4) lcp_request();
        else if (code == 5) { uint8_t a[4] = { 6, m[1], 0, 4 }; ppp_send(proto, a, 4); ppp_down("the network ended it"); return; }
        else if (code == 9) { uint8_t r[8] = { 10, m[1], 0, 8 }; put32be(r + 4, my_magic); ppp_send(proto, r, 8); }
        else if (code == 10) echo_missed = 0;
        if (ppp_state == 2 && lcp_acked_us && lcp_acked_them) {
            if (pap_needed) { ppp_state = 3; pap_request(); }
            else { ppp_state = 4; ipcp_request(); }
            ppp_timer = now_ms();
        }
    } else if (proto == 0xC023) {
        if (code == 2) { ppp_state = 4; ipcp_request(); ppp_timer = now_ms(); }
        else if (code == 3) ppp_down("the network refused the sign-in (PAP)");
    } else if (proto == 0x8021) {
        if (code == 1) config_request(proto, m, n);
        else if (code == 2) ipcp_acked_us = 1;
        else if (code == 3) {                       /* Nak: the values we should use */
            for (int i = 4; i + 6 <= n; i += m[i + 1] ? m[i + 1] : 6) {
                if (m[i] == 3) ip_mine = get32be(m + i + 2);
                if (m[i] == 129) dns1 = get32be(m + i + 2);
                if (m[i] == 131) dns2 = get32be(m + i + 2);
            }
            ipcp_request();
        } else if (code == 4) {                     /* Reject: leave those out */
            for (int i = 4; i + 2 <= n && m[i + 1]; i += m[i + 1]) { if (m[i] == 129) ask_dns1 = 0; if (m[i] == 131) ask_dns2 = 0; }
            ipcp_request();
        }
        if (ppp_state == 4 && ipcp_acked_us && ipcp_acked_them && ip_mine) {
            ppp_state = 5;
            ppp_echo_at = now_ms() + 30000;
            c_tun_up(ip_mine, ip_peer ? ip_peer : 0x0A404040, dns1);
            {
                char t[40];
                snprintf(t, sizeof(t), "%u.%u.%u.%u", ip_mine >> 24, (ip_mine >> 16) & 255, (ip_mine >> 8) & 255, ip_mine & 255);
                say("mobile data connected, address %s", t);
            }
        }
    } else if (proto != 0x8021) {                   /* a protocol we do not speak: Protocol-Reject */
        uint8_t r[64] = { 8, ppp_id++, 0, 0, (uint8_t)(proto >> 8), (uint8_t)proto };
        int k = n > 54 ? 54 : n;
        memcpy(r + 6, m, (size_t)k);
        r[3] = (uint8_t)(6 + k);
        ppp_send(0xC021, r, 6 + k);
    }
}

static void ppp_bytes(const uint8_t *buf, int k) {
    static uint8_t f[1700];
    static int n, esc;
    {
        for (int i = 0; i < k; i++) {
            uint8_t c = buf[i];
            if (c == 0x7E) { if (n) ppp_frame(f, n); n = 0; esc = 0; continue; }
            if (c == 0x7D) { esc = 1; continue; }
            if (esc) { c ^= 0x20; esc = 0; }
            if (n < (int)sizeof(f)) f[n++] = c;
        }
        for (int i = 0; i + 10 <= n; i++)                              /* the modem hung up (outside of a frame) */
            if (!memcmp(f + i, "NO CARRIER", 10)) { n = 0; ppp_down("the modem hung up"); return; }
    }
}
static void ppp_read(void) {
    uint8_t buf[512];
    int k;
    while (ppp_state && (k = c_serial_read(data_port, buf, sizeof(buf))) > 0) ppp_bytes(buf, k);
}

static void ppp_dial(void) {
    char cmd[100], line[128];
    long until;
    snprintf(cmd, sizeof(cmd), "AT+CGDCONT=1,\"IP\",\"%s\"", cf.apn);
    at(cmd, 0, 0, 3000);
    c_serial_write(data_port, "ATD*99#\r", 8);
    until = now_ms() + 30000;
    while (read_line(data_port, line, sizeof(line), until)) {
        if (!strncmp(line, "CONNECT", 7)) {
            ppp_state = 2; ppp_tries = 0;
            lcp_acked_us = lcp_acked_them = ipcp_acked_us = ipcp_acked_them = pap_needed = echo_missed = 0;
            ip_mine = ip_peer = dns1 = dns2 = 0; ask_dns1 = ask_dns2 = 1;
            c_random(&my_magic, 4);
            lcp_request();
            ppp_timer = now_ms();
            if (llen[data_port] > 0) {                  /* PPP that came right behind CONNECT */
                ppp_bytes((const uint8_t *)lbuf[data_port], llen[data_port]);
                llen[data_port] = 0;
            }
            return;
        }
        if (strstr(line, "NO CARRIER") || strstr(line, "ERROR") || strstr(line, "BUSY")) break;
    }
    say("dialing the mobile data failed%s", "");
    ppp_next_try = now_ms() + 60000;
}

static void ppp_tick(void) {
    long t = now_ms();
    if (!ppp_state) {
        if (cf.data && data_port && t >= ppp_next_try && strstr(reg_text, "registered")) { ppp_state = 1; ppp_dial(); }
        return;
    }
    ppp_read();
    if (ppp_state >= 2 && ppp_state < 5 && t - ppp_timer > 3000) {     /* no answer: ask again */
        if (++ppp_tries > 10) { ppp_down("no answer from the network"); return; }
        ppp_timer = t;
        if (ppp_state == 2) lcp_request(); else if (ppp_state == 3) pap_request(); else ipcp_request();
    }
    if (ppp_state == 5) {
        uint8_t pkt[1500];
        int n;
        while ((n = c_tun_out(pkt, sizeof(pkt))) > 0) ppp_send(0x0021, pkt, n);
        if (t >= ppp_echo_at) {                                     /* is the line still alive? */
            uint8_t e[8] = { 9, ppp_id++, 0, 8 };
            put32be(e + 4, my_magic);
            if (++echo_missed > 3) { ppp_down("the line went silent"); return; }
            ppp_send(0xC021, e, 8);
            ppp_echo_at = t + 30000;
        }
    }
    if (!cf.data && ppp_state) {
        uint8_t m[4] = { 5, ppp_id++, 0, 4 };
        ppp_send(0xC021, m, 4);
        ppp_down("switched off in modem.conf");
    }
}

static void write_status(void) {
    FILE *f;
    char sig[32];
    mkdir("/system/modem", 0755);
    if (!(f = fopen(STATUS, "w"))) return;
    if (rssi_dbm) snprintf(sig, sizeof(sig), "%d dBm (%s)", rssi_dbm, rssi_dbm >= -70 ? "good" : rssi_dbm >= -90 ? "fair" : "weak");
    else snprintf(sig, sizeof(sig), "none");
    if (!at_port) { fprintf(f, "modem      none found on COM2..COM4\n"); fclose(f); return; }
    fprintf(f, "modem      %s (COM%d", model, at_port);
    if (data_port) fprintf(f, ", data COM%d", data_port);
    fprintf(f, ")\nsim        %s\nnetwork    %s, %s\nsignal     %s\n", sim_state, oper, reg_text, sig);
    if (ppp_state == 5) fprintf(f, "data       connected %u.%u.%u.%u (%ld packets in, %ld out)\n",
                                ip_mine >> 24, (ip_mine >> 16) & 255, (ip_mine >> 8) & 255, ip_mine & 255, ppp_rx, ppp_tx);
    else fprintf(f, "data       %s\n", !cf.data ? "off" : !data_port ? "no data port" : ppp_state ? "connecting" : "not connected");
    fprintf(f, "sms        %s, %ld received, %ld sent\n", cf.sms ? "on" : "off", sms_in_count, sms_out_count);
    fclose(f);
}

int main(int argc, char **argv) {
    long next_check = 0, next_find = 0;
    cmd_start(argc, argv);
    if (getppid() > 0) { fail("runs by itself when the computer starts; see: modem"); return 2; }
    load_conf();
    for (;;) {
        long t = now_ms();
        if (!at_port) {
            if (t >= next_find) {
                next_find = t + 30000;
                if (find_ports()) {
                    say(data_port ? "modem found on COM%s (plus a data port)" : "modem found on COM%s", at_port == 2 ? "2" : at_port == 3 ? "3" : "4");
                    modem_setup();
                    next_check = 0;
                }
                write_status();
            }
            sleep(1);
            continue;
        }
        if (t >= next_check) {
            next_check = t + 15000;
            load_conf();
            check_sim();
            check_network();
            if (cf.sms && strstr(sim_state, "ready")) { sms_check_all(); outbox_send(); }
            write_status();
        }
        {   /* lines the modem sends by itself: a new SMS */
            char line[160];
            while (read_line(at_port, line, sizeof(line), 0)) unsolicited(line);
            for (int i = 0; i < nunsol; i++) {
                int idx;
                if (cf.sms && sscanf(unsol[i], "+CMTI: \"%*[^\"]\",%d", &idx) == 1) sms_handle(idx);
            }
            nunsol = 0;
        }
        if (cf.sms) {
            static long ob;
            if (t - ob > 2000) { ob = t; outbox_send(); }
        }
        ppp_tick();
        usleep(ppp_state == 5 ? 2000 : 20000);
    }
}
