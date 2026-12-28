/* ctld -- the control channel service (see ctlproto.h for what goes over the line).

   The kernel starts it when the computer starts. It
     - makes the device's own keys the first time (/system/control/device.key,
       only ctld can read it; the public half: /system/control/device.pub),
     - listens on UDP port 4455 (control.conf: port) for commands,
     - runs a command only if it opens with the device key, is signed by an
       owner from /system/control.conf and has a higher counter than the last
       one of that owner (the counters survive a restart),
     - sends the output back, encrypted and signed, in parts,
     - sends a report to each "report" line regularly.
   Whatever does not check out gets no answer and is only counted.

   /system/control.conf:
       port 4455
       name site-1                                   (shown in reports)
       timeout 60                                       (seconds a command may run)
       owner NAME <ed25519> <x25519>                    (from: ctl keygen NAME)
       report 203.0.113.5 4456 every 60 to NAME         (NAME: an owner)
       unlock_needs 2           how many different owners must agree to unlock (default: 2, or 1 with one owner)
       unlock_wait 600          seconds between enough approvals and the unlock; any owner can object meanwhile
       lock_if_silent 48        lock down if no owner sent a genuine command for 48 hours (0 = off)
       lock_after_bad 20        lock down after 20 messages in an owner's name with a wrong signature within an hour (0 = off)

   The lockdown (kernel: nls.c). Owners' commands that always work:
       ctl:status               state, lockdown, approvals
       ctl:lock REASON          lock down now
       ctl:challenge            this lockdown's question (random, new for each lockdown)
       ctl:approve HEX          agree to unlock: HEX must be the current question
       ctl:veto                 object: all approvals gone, a new question
   While locked, nothing else runs. */
#include "common.h"
#include "ctlproto.h"
#include <time.h>
#include <sys/wait.h>
#include <dirent.h>

#define CONF "/system/control.conf"
#define KEYFILE "/system/control/device.key"
#define PUBFILE "/system/control/device.pub"
#define COUNTERS "/system/control/counters"
#define MAX_OWNERS 8
#define MAX_REPORTS 4
#define OUT_MAX (CTL_PART * 40)

typedef struct { char name[33]; CtlPublic pub; uint64_t last, last_sms; } Owner;   /* the newest counter used: on the network, by SMS */
typedef struct { unsigned ip; int port, every, owner; long next; } Report;
#define REPORT_EXTRA "/system/control/report-extra"

static CtlSecret dev;
static Owner owners[MAX_OWNERS];
static int nowners, port = CTL_PORT, timeout_s = 60, nreports;
static Report reports[MAX_REPORTS];
static char devname[33] = "colibri";
static long bad_count, run_count, started;
static uint64_t report_seq;
/* the lockdown */
static int unlock_needs, unlock_wait = 600, lock_if_silent, lock_after_bad;
static unsigned approvals;                  /* bit per owner who agreed to unlock */
static long unlock_at;                      /* when enough agreed: the time of the unlock */
static long last_contact;                   /* the last genuine owner command */
static long bad_window_start, bad_in_window;
static int was_locked = -1;

static void logline(const char *fmt, const char *a, const char *b) {     /* the system log (stdout goes there) */
    printf("ctld: "); printf(fmt, a, b); printf("\n"); fflush(stdout);
}

/* --- keys ----------------------------------------------------------------------- */
static void device_keys(void) {
    FILE *f = fopen(KEYFILE, "r");
    uint8_t raw[96];
    char line[256];
    if (f && fread(raw, 1, 96, f) == 96) {
        fclose(f);
        memcpy(dev.ed_secret, raw, 64); memcpy(dev.x_secret, raw + 64, 32);
        memcpy(dev.pub.ed, dev.ed_secret + 32, 32);
        crypto_x25519_public_key(dev.pub.x, dev.x_secret);
        crypto_wipe(raw, 96);
        return;
    }
    if (f) fclose(f);
    {   /* the first start: new keys */
        uint8_t rnd[64];
        c_random(rnd, 64);
        ctl_make_secret(&dev, rnd);
        mkdir("/system/control", 0700);
        memcpy(raw, dev.ed_secret, 64); memcpy(raw + 64, dev.x_secret, 32);
        f = fopen(KEYFILE, "w");
        if (!f || fwrite(raw, 1, 96, f) != 96) logline("cannot save the device key%s%s", "", "");
        if (f) fclose(f);
        crypto_wipe(raw, 96);
        logline("made the device keys%s%s", "", "");
    }
    ctl_public_line("device", devname, &dev.pub, line, sizeof(line));
    f = fopen(PUBFILE, "w");
    if (f) { fprintf(f, "%s\n", line); fclose(f); }
}

/* --- settings ------------------------------------------------------------------- */
static int owner_find(const char *name) {
    for (int i = 0; i < nowners; i++) if (!strcmp(owners[i].name, name)) return i;
    return -1;
}
static void load_counters(void) {
    FILE *f = fopen(COUNTERS, "r");
    char name[64], line[128];
    unsigned long long v, sms;
    if (!f) return;
    while (fgets(line, sizeof(line), f)) {
        int k = sscanf(line, "%63s %llu %llu", name, &v, &sms), i;
        if (k < 2 || (i = owner_find(name)) < 0) continue;
        owners[i].last = v;
        if (k == 3) owners[i].last_sms = sms;
    }
    fclose(f);
}
static void save_counters(void) {
    FILE *f = fopen(COUNTERS, "w");
    if (!f) { logline("cannot save the counters%s%s", "", ""); return; }
    for (int i = 0; i < nowners; i++)
        fprintf(f, "%s %llu %llu\n", owners[i].name, (unsigned long long)owners[i].last, (unsigned long long)owners[i].last_sms);
    fclose(f);
}
/* While the vault is sealed, control.conf is encrypted: a plain copy of it lets ctld still
   know the owners and send reports. Someone who changes the copy gains nothing: an unlock
   needs the owners' real key parts. */
#define CONF_PLAIN "/system/vault-owners.conf"
#define SILENCE "/system/control/silence"      /* seconds without an owner's word (kernel: device lock) */
static int conf_sealed;
static void load_conf(void) {
    FILE *f = fopen(CONF, "r");
    char line[512];
    conf_sealed = 0;
    if (!f && errno == EACCES) { f = fopen(CONF_PLAIN, "r"); conf_sealed = 1; }
    nowners = 0; nreports = 0;
    unlock_needs = 0; unlock_wait = 600; lock_if_silent = 0; lock_after_bad = 0;
    approvals = 0; unlock_at = 0;           /* other owners: start over */
    if (!f) return;
    while (fgets(line, sizeof(line), f)) {
        char *w[10];
        int n = 0;
        for (char *p = strtok(line, " \t\r\n"); p && n < 10 && *p != '#'; p = strtok(0, " \t\r\n")) w[n++] = p;
        if (!n) continue;
        if (!strcmp(w[0], "port") && n == 2) port = atoi(w[1]);
        else if (!strcmp(w[0], "timeout") && n == 2) timeout_s = atoi(w[1]);
        else if (!strcmp(w[0], "name") && n == 2) snprintf(devname, sizeof(devname), "%s", w[1]);
        else if (!strcmp(w[0], "unlock_needs") && n == 2) unlock_needs = atoi(w[1]);
        else if (!strcmp(w[0], "unlock_wait") && n == 2) unlock_wait = atoi(w[1]);
        else if (!strcmp(w[0], "lock_if_silent") && n == 2) lock_if_silent = atoi(w[1]);
        else if (!strcmp(w[0], "lock_after_bad") && n == 2) lock_after_bad = atoi(w[1]);
        else if (!strcmp(w[0], "owner") && n == 4 && nowners < MAX_OWNERS && strlen(w[1]) <= 32) {
            Owner *o = &owners[nowners];
            memset(o, 0, sizeof(*o));
            snprintf(o->name, sizeof(o->name), "%s", w[1]);
            if (ctl_parse_public(w[2], w[3], &o->pub)) nowners++;
        } else if (!strcmp(w[0], "report") && n == 7 && !strcmp(w[3], "every") && !strcmp(w[5], "to") && nreports < MAX_REPORTS) {
            Report *r = &reports[nreports];
            unsigned m;
            if (c_parse_ip(w[1], &r->ip, &m) && (r->owner = owner_find(w[6])) >= 0) {
                r->port = atoi(w[2]); r->every = atoi(w[4]);
                if (r->every < 5) r->every = 5;
                r->next = 0;
                nreports++;
            }
        }
    }
    fclose(f);
    if (port <= 0 || port > 65535) port = CTL_PORT;
    if (timeout_s < 1) timeout_s = 60;
    if (unlock_wait < 0) unlock_wait = 0;
    if (unlock_needs < 1) unlock_needs = nowners >= 2 ? 2 : 1;
    if (unlock_needs > nowners && nowners) unlock_needs = nowners;
    load_counters();
    if (!conf_sealed) {
        CVaultOwners vo;
        FILE *in = fopen(CONF, "r"), *out = fopen(CONF_PLAIN, "w");
        if (in && out) { size_t n; char b[512]; while ((n = fread(b, 1, sizeof(b), in)) > 0) fwrite(b, 1, n, out); }
        if (in) fclose(in);
        if (out) fclose(out);
        memset(&vo, 0, sizeof(vo));
        vo.needs = unlock_needs;
        for (int i = 0; i < nowners && i < 16; i++) {
            snprintf(vo.list[i].name, sizeof(vo.list[i].name), "%s", owners[i].name);
            memcpy(vo.list[i].x, owners[i].pub.x, 32);
            vo.n++;
        }
        if (c_vault_owners(&vo) < 0 && errno != EACCES) logline("the vault did not take the owners%s%s", "", "");
    }
}

static void conf_hash(uint8_t out[32]) {
    uint8_t buf[1024];
    crypto_blake2b_ctx c;
    FILE *f = fopen(CONF, "r");
    size_t n;
    if (!f && errno == EACCES) f = fopen(CONF_PLAIN, "r");   /* sealed: the same text, so no "change" */
    crypto_blake2b_init(&c, 32);
    if (f) { while ((n = fread(buf, 1, sizeof(buf), f)) > 0) crypto_blake2b_update(&c, buf, n); fclose(f); }
    crypto_blake2b_final(&c, out);
    out[0] |= 1;                                            /* never all zero */
}

/* --- running a command ---------------------------------------------------------- */
static char out[OUT_MAX + 1];
static int run(const char *cmd, int *len) {
    int fds[2], pid, st = 0, n, code;
    long until = now_s() + timeout_s;
    const char *argv[] = { "sh", "-c", cmd, 0 };
    CSpawn sp;
    *len = 0;
    if (pipe(fds) < 0) return CTL_CODE_FAILED;
    memset(&sp, 0, sizeof(sp));
    sp.path = "/system/bin/sh"; sp.argv = argv; sp.argc = 3;
    sp.fd_in = -1; sp.fd_out = fds[1]; sp.fd_err = fds[1]; sp.flags = C_SPAWN_SUDO; sp.cwd = "/";
    pid = c_spawn_ex(&sp);
    close(fds[1]);
    if (pid < 0) { close(fds[0]); return CTL_CODE_FAILED; }
    fcntl(fds[0], F_SETFL, O_NONBLOCK);
    for (;;) {
        n = (int)read(fds[0], out + *len, (size_t)(OUT_MAX - *len));
        if (n > 0) { *len += n; if (*len >= OUT_MAX) break; continue; }
        if (n == 0) break;                                  /* all written */
        if (now_s() > until) break;
        usleep(20000);
    }
    close(fds[0]);
    if (now_s() > until && waitpid(pid, &st, WNOHANG) != pid) { c_kill(pid); waitpid(pid, &st, 0); return CTL_CODE_TIMEOUT; }
    code = waitpid(pid, &st, 0) == pid ? (st >> 8) & 255 : CTL_CODE_FAILED;
    return code;
}

/* the last answer to each owner: sent again on request (lost packets) */
static struct { uint64_t counter; uint8_t key[32]; int code, len; char text[OUT_MAX]; } last[MAX_OWNERS];

static void send_answer(int h, unsigned ip, int rport, int o) {
    int parts = last[o].len ? (last[o].len + CTL_PART - 1) / CTL_PART : 1;
    for (int p = 0; p < parts; p++) {
        uint8_t pkt[CTL_PACKET], nonce[24];
        int off = p * CTL_PART, tl = last[o].len - off, n;
        if (tl > CTL_PART) tl = CTL_PART;
        if (tl < 0) tl = 0;
        c_random(nonce, 24);
        n = ctl_answer_make(pkt, last[o].key, &dev, last[o].counter, p, parts, last[o].code, last[o].text + off, tl, nonce);
        c_udp_send(h, pkt, n, ip, rport);
        if (parts > 4) usleep(2000);
    }
}

static int locked(CNlsStatus *st) {
    CNlsStatus s;
    if (!st) st = &s;
    return c_nls_status(st) == 0 && st->locked;
}
static int approved_count(void) {
    int n = 0;
    for (int i = 0; i < nowners; i++) if (approvals & (1u << i)) n++;
    return n;
}
static void lock_down(const char *why) {
    logline("LOCKDOWN: %s%s", why, "");
    c_nls_lock(why);
}

/* the commands about the lockdown; 0 = not one of them */
static int lockdown_command(int o, const char *cmd, int *code, char *text, int max) {
    CNlsStatus st;
    int is_locked = locked(&st);
    char hex[65];
    for (int i = 0; i < 32; i++) snprintf(hex + i * 2, 3, "%02x", st.challenge[i]);
    *code = 0;
    if (!strcmp(cmd, "ctl:status")) {
        int n = snprintf(text, max, "%s: up %lds, %ld commands, %ld bad messages\n", devname, now_s() - started, run_count, bad_count);
        if (!is_locked) snprintf(text + n, max - n, "not locked down");
        else snprintf(text + n, max - n, "LOCKED DOWN: %s\napprovals %d of %d needed%s", st.reason, approved_count(), unlock_needs,
                      unlock_at ? " -- unlocks when the waiting time is over (ctl:veto stops it)" : "");
        return 1;
    }
    if (!strncmp(cmd, "ctl:lock", 8)) {
        char why[96];
        const char *r = cmd[8] == ' ' ? cmd + 9 : "no reason given";
        if (is_locked) { snprintf(text, max, "already locked down: %s", st.reason); return 1; }
        snprintf(why, sizeof(why), "owner %s from afar: %s", owners[o].name, r);
        lock_down(why);
        snprintf(text, max, "locked down");
        return 1;
    }
    if (!strcmp(cmd, "ctl:challenge")) {
        unsigned char part[81];
        int n;
        if (!is_locked) { snprintf(text, max, "not locked down"); *code = 1; return 1; }
        n = snprintf(text, max, "challenge %s\napprovals %d of %d needed", hex, approved_count(), unlock_needs);
        if (c_vault_part(owners[o].name, part) == 81) {        /* the vault: this owner's locked key part */
            n += snprintf(text + n, max - n, "\npart ");
            for (int i = 0; i < 81 && n < max - 3; i++) n += snprintf(text + n, max - n, "%02x", part[i]);
        }
        return 1;
    }
    if (!strncmp(cmd, "ctl:approve ", 12)) {
        CVaultStatus vs;
        if (!is_locked) { snprintf(text, max, "not locked down"); *code = 1; return 1; }
        if (strncmp(cmd + 12, hex, 64) || (cmd[76] && cmd[76] != ' ')) { snprintf(text, max, "refused: that is not this lockdown's question (an old one?)"); *code = 1; return 1; }
        if (c_vault_status(&vs) == 0 && vs.on && !vs.open && vs.owners) {   /* sealed: the opened key part must come along */
            unsigned char part[33];
            int ok = cmd[76] == ' ' && strlen(cmd + 77) == 66;
            for (int i = 0; ok && i < 33; i++) {
                unsigned v;
                if (sscanf(cmd + 77 + 2 * i, "%2x", &v) != 1) ok = 0;
                part[i] = (unsigned char)v;
            }
            if (!ok || c_vault_give(owners[o].name, part) < 0) {
                snprintf(text, max, "refused: your key part for the vault is missing or wrong (use ctl unlock with your own key)");
                *code = 1;
                return 1;
            }
        }
        approvals |= 1u << o;
        logline("%s agrees to unlock%s", owners[o].name, "");
        if (approved_count() >= unlock_needs && !unlock_at) {
            unlock_at = now_s() + unlock_wait;
            char sec[24];
            snprintf(sec, sizeof(sec), "%d", unlock_wait);
            logline("enough owners agree: unlocking in %s seconds unless one objects%s", sec, "");
        }
        if (unlock_at) snprintf(text, max, "approvals %d of %d -- unlocks in %ld s unless an owner objects (ctl veto)",
                                approved_count(), unlock_needs, unlock_at - now_s());
        else snprintf(text, max, "approvals %d of %d -- waiting for more owners", approved_count(), unlock_needs);
        return 1;
    }
    if (!strcmp(cmd, "ctl:veto")) {
        approvals = 0; unlock_at = 0;
        c_vault_forget();                                   /* the key parts given so far, too */
        if (is_locked) c_nls_new_challenge();               /* the approvals so far are worth nothing */
        logline("%s objects: all approvals gone%s", owners[o].name, "");
        snprintf(text, max, is_locked ? "objected: all approvals gone, there is a new question" : "nothing to object to: not locked down");
        return 1;
    }
    if (is_locked) { snprintf(text, max, "refused: the device is locked down (%s)", st.reason); *code = CTL_CODE_LOCKED; return 1; }
    return 0;
}

/* --- commands by SMS (the modem service puts each SMS into a file) ---------------- */
#define SMS_IN "/system/control/sms-in"
static void sms_reply(const char *number, const char *text) {
    char path[96], t[161];
    FILE *f;
    int k = 0;
    for (const char *p = text; *p && k < 160; p++) {           /* one SMS, lines joined */
        if (*p == '\n') { if (p[1] && k < 157) { t[k++] = ' '; t[k++] = '|'; t[k++] = ' '; } }
        else if ((unsigned char)*p >= 32 && (unsigned char)*p < 127) t[k++] = *p;
    }
    t[k] = 0;
    mkdir("/system/modem", 0755);
    mkdir("/system/modem/outbox", 0755);
    snprintf(path, sizeof(path), "/system/modem/outbox/%ld.txt", now_s() * 1000 + (long)(report_seq++ % 1000));
    if ((f = fopen(path, "w"))) { fprintf(f, "%s\n%s", number, t); fclose(f); }
}
static void sms_one(const char *number, const char *text) {
    uint64_t counter;
    char cmd[CTL_SMS_CMD + 1], why[64];
    int o, code = 0;
    static char result[OUT_MAX];
    for (o = 0; o < nowners; o++) if (ctl_sms_check(text, &dev.pub, &owners[o].pub, &counter, cmd)) break;
    if (o == nowners) { logline("ignored an SMS from %s (not signed by an owner)%s", number, ""); return; }
    /* SMS have their own counter: an SMS the network delivers late is not refused just because a
       newer command came over the internet meanwhile. (Two SMS that overtake each other: the
       older one is refused -- send the next one after the answer.) */
    if (counter <= owners[o].last_sms) { logline("refused an old SMS command from %s%s", owners[o].name, ""); return; }
    owners[o].last_sms = counter;
    save_counters();
    run_count++;
    last_contact = now_s();
    snprintf(why, sizeof(why), "%s (SMS)", owners[o].name);
    logline("%s runs: %s", why, cmd);
    if (!lockdown_command(o, cmd, &code, result, sizeof(result))) {
        int len;
        code = run(cmd, &len);
        memcpy(result, out, (size_t)len);
        result[len] = 0;
    }
    {
        char reply[200];
        snprintf(reply, sizeof(reply), "%s%s: %s", devname, code ? " (failed)" : "", result[0] ? result : "done");
        sms_reply(number, reply);
    }
}
static void sms_check(void) {
    DIR *d = opendir(SMS_IN);
    struct dirent *e;
    if (!d) return;
    while ((e = readdir(d))) {
        char path[160], number[40] = "", text[400];
        FILE *f;
        size_t n;
        if (e->d_name[0] == '.') continue;
        snprintf(path, sizeof(path), SMS_IN "/%s", e->d_name);
        if (!(f = fopen(path, "r"))) continue;
        if (fgets(number, sizeof(number), f)) number[strcspn(number, "\r\n")] = 0;
        n = fread(text, 1, sizeof(text) - 1, f);
        text[n] = 0;
        fclose(f);
        unlink(path);
        sms_one(number[0] ? number : "?", text);
    }
    closedir(d);
}

static void handle(int h, const CUdpPacket *pk) {
    CtlCommand c;
    uint8_t key[32];
    /* o: the owner it says it is from (it also had to be made with this device's public key); -1 = rubbish */
    int o = ctl_command_open(pk->data, pk->len, &dev, key, &c) ? owner_find(c.name) : -1;
    if (o < 0 ||
        crypto_ed25519_check(c.sig, owners[o].pub.ed, c.signed_part, (size_t)c.signed_len)) {
        bad_count++;
        if (now_s() - bad_window_start > 3600) { bad_window_start = now_s(); bad_in_window = 0; }
        /* only in an owner's name: else anyone who finds the port could lock the device with rubbish */
        if (lock_after_bad && o >= 0 && ++bad_in_window >= lock_after_bad && !locked(0)) {
            char why[96];
            snprintf(why, sizeof(why), "%ld messages in an owner's name that did not check out within an hour", bad_in_window);
            lock_down(why);
        }
        if (bad_count <= 3 || bad_count % 100 == 0) logline("ignored a message that did not check out (from %s)%s", c_ip_text(pk->ip), "");
        crypto_wipe(key, 32);
        return;
    }
    if (c.flags == CTL_RESEND && c.counter == last[o].counter && last[o].counter) { send_answer(h, pk->ip, pk->port, o); return; }
    if (c.counter <= owners[o].last) {                      /* seen before: a copy someone sends again */
        memcpy(last[o].key, key, 32);
        last[o].counter = c.counter; last[o].code = CTL_CODE_OLD;
        last[o].len = snprintf(last[o].text, OUT_MAX, "refused: this command was already used (counter %llu, last %llu)",
                               (unsigned long long)c.counter, (unsigned long long)owners[o].last);
        send_answer(h, pk->ip, pk->port, o);
        logline("refused an old command from %s%s", c.name, "");
        return;
    }
    owners[o].last = c.counter;
    save_counters();                                        /* first remember, then run: no second chance */
    run_count++;
    last_contact = now_s();
    logline("%s runs: %s", c.name, c.cmd);
    memcpy(last[o].key, key, 32);
    last[o].counter = c.counter;
    if (lockdown_command(o, c.cmd, &last[o].code, last[o].text, OUT_MAX)) {
        last[o].len = (int)strlen(last[o].text);
    } else {
        int len;
        last[o].code = run(c.cmd, &len);
        memcpy(last[o].text, out, (size_t)len);
        last[o].len = len;
    }
    crypto_wipe(key, 32);
    send_answer(h, pk->ip, pk->port, o);
}

static void report_now(int h, Report *r) {
    CNetInfo n;
    CNlsStatus st;
    char text[CTL_PART], lock_text[160];
    if (locked(&st)) snprintf(lock_text, sizeof(lock_text), "LOCKED DOWN: %s (approvals %d of %d)", st.reason, approved_count(), unlock_needs);
    else snprintf(lock_text, sizeof(lock_text), "lockdown off");
    uint8_t pkt[CTL_PACKET], rnd[56];
    int len;
    c_net_info(&n);
    snprintf(text, sizeof(text), "%s up %lds | network %s %s (%s side) | firewall kept out %llu | commands %ld, bad messages %ld | %s",
             devname, now_s() - started, n.state == 3 ? "up" : "down", n.state == 3 ? c_ip_text(n.ip) : "-",
             n.zone ? "outside" : "local", n.blocked, run_count, bad_count, lock_text);
    {   /* what the device measures: temperatures, fans, battery */
        CHwSensor s[8];
        int k = c_sensors(s, 8);
        for (int i = 0; i < k; i++) {
            size_t at = strlen(text);
            if (s[i].kind == C_SENSOR_TEMP && s[i].value > -10000)
                snprintf(text + at, sizeof(text) - at, " | %s %d.%d C", s[i].name, s[i].value / 10, (s[i].value < 0 ? -s[i].value : s[i].value) % 10);
            else if (s[i].kind == C_SENSOR_FAN) snprintf(text + at, sizeof(text) - at, " | %s %d rpm", s[i].name, s[i].value);
            else if (s[i].kind == C_SENSOR_BATTERY) snprintf(text + at, sizeof(text) - at, " | %s %d %%", s[i].name, s[i].value);
        }
    }
    {   /* and what your own programs add (docs/SENSORS.md): /system/control/report-extra,
           written by a service -- the kernel lets no other program write it */
        FILE *f = fopen(REPORT_EXTRA, "r");
        char line[200];
        while (f && fgets(line, sizeof(line), f)) {
            size_t at = strlen(text), l = strlen(line);
            while (l && (line[l - 1] == '\n' || line[l - 1] == '\r')) line[--l] = 0;
            if (l && at + l + 4 < sizeof(text)) snprintf(text + at, sizeof(text) - at, " | %s", line);
        }
        if (f) fclose(f);
    }
    c_random(rnd, 56);
    len = ctl_report_make(pkt, &dev, &owners[r->owner].pub, ++report_seq, text, rnd);
    c_udp_send(h, pkt, len, r->ip, r->port);
}

int main(int argc, char **argv) {
    int h = -1, bound = 0;
    cmd_start(argc, argv);
    if (getppid() > 0) { fail("runs by itself when the computer starts; to set it up: ctl"); return 2; }
    started = now_s();
    {   /* reports count up across restarts: start from the clock */
        struct timespec t;
        clock_gettime(CLOCK_REALTIME, &t);
        report_seq = (uint64_t)t.tv_sec * 1000;
    }
    load_conf();
    device_keys();
    last_contact = started;
    {   /* lock_if_silent: the silence counts on across restarts -- switching off does not reset it */
        FILE *f = fopen(SILENCE, "r");
        long s = 0;
        char line[32];
        if (f) { if (fgets(line, sizeof(line), f)) s = atol(line); if (s < 0) s = 0; fclose(f); }
        last_contact = started - s;
    }
    for (;;) {
        CUdpPacket pk;
        long t = now_s();
        if (bound != port) {
            if (h >= 0) c_udp_close(h);
            h = c_udp_open(port);
            bound = h >= 0 ? port : 0;
            if (h < 0) { sleep(5); continue; }
        }
        if (c_udp_recv(h, &pk, 1000) > 0) handle(h, &pk);
        {
            static long sms_at, silence_at;
            if (t - sms_at >= 2) { sms_at = t; sms_check(); }
            if (t - silence_at >= 60) {                     /* how long no owner spoke, kept on the stick */
                FILE *f = fopen(SILENCE, "w");
                silence_at = t;
                if (f) { fprintf(f, "%ld\n", t - last_contact); fclose(f); }
            }
        }
        {   /* the lockdown */
            int l = locked(0);
            if (unlock_at && t >= unlock_at) {
                if (l && approved_count() >= unlock_needs) {
                    logline("the waiting time is over, nobody objected: unlocking%s%s", "", "");
                    if (c_nls_unlock() < 0) { logline("the vault did not open with these parts -- still locked%s%s", "", ""); c_vault_forget(); c_nls_new_challenge(); }
                    else load_conf();                       /* control.conf can be read again */
                }
                approvals = 0; unlock_at = 0;
                l = locked(0);
            }
            if (lock_if_silent && !l && t - last_contact > (long)lock_if_silent * 3600) {
                char why[96];
                snprintf(why, sizeof(why), "no word from any owner for %d hours", lock_if_silent);
                lock_down(why);
                l = 1;
            }
            if (l != was_locked) {                          /* changed: tell the owners at once */
                if (was_locked >= 0) for (int i = 0; i < nreports; i++) reports[i].next = 0;
                if (!l) { approvals = 0; unlock_at = 0; }
                was_locked = l;
            }
        }
        {   /* the network changed (e.g. the cable failed and the SIM took over): report at once,
               so the owners know -- and so "ctl ... via" gets a way back through the new line */
            static unsigned last_ip;
            static int last_state = -1;
            CNetInfo ni;
            c_net_info(&ni);
            if (ni.state != last_state || ni.ip != last_ip) {
                if (last_state >= 0) for (int i = 0; i < nreports; i++) reports[i].next = 0;
                last_state = ni.state; last_ip = ni.ip;
            }
        }
        for (int i = 0; i < nreports; i++)
            if (t >= reports[i].next) { reports[i].next = t + reports[i].every; report_now(h, &reports[i]); }
        {   /* settings changed? (looked at every 5 s) */
            static long checked;
            static uint8_t seen[32];
            uint8_t now[32];
            if (t - checked >= 5) {
                checked = t;
                conf_hash(now);
                if (memcmp(now, seen, 32)) { int first = !seen[0] && !seen[1]; memcpy(seen, now, 32); if (!first) load_conf(); }
            }
        }
    }
}
