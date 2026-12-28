/* ctl -- the control channel, operator side (and setup on the device).

   On the operator's computer (Colibri Lite, or a Mac / Linux build of this file):
     ctl keygen NAME                 make an owner key: NAME.key (secret, keep it safe)
                                     and print the "owner ..." line for the device
     ctl send KEY DEVICE "command"   run a command on the device, show the answer
     ctl status KEY DEVICE           a short "are you alive"
     ctl listen PORT KEY DEVICE      show the device's reports as they come in
     ctl lock KEY DEVICE "reason"    lock the device down (NLS) from afar
     ctl unlock KEY DEVICE           agree to unlock it (enough owners must, then a waiting time)
     ctl veto KEY DEVICE             object: all approvals so far are gone
     ctl sms KEY DEVICE "command"    the text of a signed SMS: send it from any phone to the
                                     device's SIM number (commands up to 59 letters)
       KEY    = NAME.key from keygen
       DEVICE = a file with the device's line from "ctl id", plus where it is:
                    device NAME <ed25519> <x25519>
                    at 192.168.1.50 4455

   On the device:
     ctl id                          the device's public line (give it to the operators)
     ctl conf                        show /system/control.conf with line numbers
     ctl add LINE                    checks a line for config/control.conf (an owner's
                                     fingerprint to compare); it is set there, before building

   Signed programs (see docs/INTEGRITY.md):
     ctl sign KEY FILE /device/path  let a listed signer approve one extra program: FILE.sig
     ctl manifest ROOTKEY COLIBRI-FOLDER RULES [VERSION]   (Mac) the signed list of all programs
     ctl rootpub ROOTKEY             (Mac) the root key's public half, for the kernel */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "ctlproto.h"

#ifndef COLIBRI_PROGRAM
/* --- a Mac / Linux computer (build.py gives Colibri's own programs -DCOLIBRI_PROGRAM) --- */
#include <unistd.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <sys/time.h>
#include <sys/stat.h>
#include <sys/random.h>
static int sock = -1;
static void get_random(void *b, size_t n) { for (size_t i = 0; i < n; i += 256) getentropy((char *)b + i, n - i > 256 ? 256 : n - i); }
static int udp_open(int port) {
    struct sockaddr_in a;
    sock = socket(AF_INET, SOCK_DGRAM, 0);
    memset(&a, 0, sizeof(a)); a.sin_family = AF_INET; a.sin_port = htons((unsigned short)port); a.sin_addr.s_addr = INADDR_ANY;
    return sock >= 0 && bind(sock, (struct sockaddr *)&a, sizeof(a)) == 0 ? 0 : -1;
}
static void udp_send(const void *b, int n, unsigned ip, int port) {
    struct sockaddr_in a;
    memset(&a, 0, sizeof(a)); a.sin_family = AF_INET; a.sin_port = htons((unsigned short)port); a.sin_addr.s_addr = htonl(ip);
    sendto(sock, b, (size_t)n, 0, (struct sockaddr *)&a, sizeof(a));
}
static unsigned last_from_ip;          /* who sent the last packet (for "via") */
static int last_from_port;
static int udp_recv(void *b, int max, int ms) {
    struct timeval tv = { ms / 1000, (ms % 1000) * 1000 };
    struct sockaddr_in a;
    socklen_t al = sizeof(a);
    setsockopt(sock, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    {
        long n = recvfrom(sock, b, (size_t)max, 0, (struct sockaddr *)&a, &al);
        if (n > 0) { last_from_ip = ntohl(a.sin_addr.s_addr); last_from_port = ntohs(a.sin_port); }
        return n > 0 ? (int)n : 0;
    }
}
static int parse_ip(const char *s, unsigned *ip) { struct in_addr a; if (!inet_aton(s, &a)) return 0; *ip = ntohl(a.s_addr); return 1; }
static int have_sudo(void) { return 1; }
static int key_file_private(const char *path) { return chmod(path, 0600); }
#else
/* --- Colibri Lite -------------------------------------------------------------- */
#include <colibri.h>
static int sock = -1;
static void get_random(void *b, size_t n) { c_random(b, n); }
static int udp_open(int port) { sock = c_udp_open(port); return sock >= 0 ? 0 : -1; }
static void udp_send(const void *b, int n, unsigned ip, int port) { c_udp_send(sock, b, n, ip, port); }
static unsigned last_from_ip;
static int last_from_port;
static int udp_recv(void *b, int max, int ms) {
    static CUdpPacket pk;
    int n = c_udp_recv(sock, &pk, ms);
    if (n <= 0) return 0;
    last_from_ip = pk.ip; last_from_port = pk.port;
    if (n > max) n = max;
    memcpy(b, pk.data, (size_t)n);
    return n;
}
static int parse_ip(const char *s, unsigned *ip) { unsigned m; return c_parse_ip(s, ip, &m) && m == 0xFFFFFFFFu; }
static int have_sudo(void) { return c_sudo(0, 0) == 0; }
static int key_file_private(const char *path) { (void)path; return 0; }
#endif

static int fail(const char *m, const char *a) { fprintf(stderr, "ctl: "); fprintf(stderr, m, a); fprintf(stderr, "\n"); return 2; }

static uint64_t now_ms(void) {
    struct timespec t;
    clock_gettime(CLOCK_REALTIME, &t);
    return (uint64_t)t.tv_sec * 1000 + (uint64_t)t.tv_nsec / 1000000;
}

/* --- files ---------------------------------------------------------------------- */
/* NAME.key: "colibri-owner-key NAME <ed secret 64 b64> <x secret 32 b64>" */
static int load_key(const char *path, CtlSecret *s, char *name) {
    FILE *f = fopen(path, "r");
    char tag[32], a[128], b[64];
    int ok;
    if (!f) return 0;
    char line[400];
    ok = fgets(line, sizeof(line), f) && sscanf(line, "%31s %32s %127s %63s", tag, name, a, b) == 4 && !strcmp(tag, "colibri-owner-key") &&
         ctl_b64_decode(a, s->ed_secret, 64) && ctl_b64_decode(b, s->x_secret, 32);
    fclose(f);
    crypto_wipe(line, sizeof(line));
    if (!ok) return 0;
    memcpy(s->pub.ed, s->ed_secret + 32, 32);
    crypto_x25519_public_key(s->pub.x, s->x_secret);
    crypto_wipe(a, sizeof(a)); crypto_wipe(b, sizeof(b));
    return 1;
}
/* "at IP PORT": this computer reaches the device directly.
   "via PORT": the device cannot be reached from outside (a normal SIM, a home router): ctl
   waits on PORT for the device's next report (the device sends them out by itself, see
   'report' in control.conf) and answers along the same way back. */
typedef struct { char name[33]; CtlPublic pub; unsigned ip; int port, via; } Device;
static int load_device(const char *path, Device *d) {
    FILE *f = fopen(path, "r");
    char line[512];
    int got = 0;
    if (!f) return 0;
    d->port = CTL_PORT; d->ip = 0; d->via = 0;
    while (fgets(line, sizeof(line), f)) {
        char w0[16], w1[64], w2[64], w3[64];
        int n = sscanf(line, "%15s %63s %63s %63s", w0, w1, w2, w3);
        if (n == 4 && !strcmp(w0, "device") && ctl_parse_public(w2, w3, &d->pub)) { snprintf(d->name, sizeof(d->name), "%s", w1); got |= 1; }
        if (n >= 2 && !strcmp(w0, "at") && parse_ip(w1, &d->ip)) { if (n >= 3) d->port = atoi(w2); got |= 2; }
        if (n >= 2 && !strcmp(w0, "via") && atoi(w1) > 0 && atoi(w1) < 65536) { d->via = atoi(w1); got |= 2; }
    }
    fclose(f);
    return got == 3;
}

/* --- signed programs ------------------------------------------------------------- */
static void put_hex(FILE *f, const uint8_t *b, int n) { for (int i = 0; i < n; i++) fprintf(f, "%02x", b[i]); }
static uint8_t *read_all(const char *path, size_t *size) {
    FILE *f = fopen(path, "r");
    uint8_t *b = 0;
    size_t cap = 0, n = 0, k;
    if (!f) return 0;
    for (;;) {
        if (n + 65536 > cap) { uint8_t *nb = realloc(b, cap = n + 65536 + cap); if (!nb) { free(b); fclose(f); return 0; } b = nb; }
        k = fread(b + n, 1, cap - n, f);
        if (!k) break;
        n += k;
    }
    fclose(f);
    *size = n;
    return b ? b : malloc(1);
}
/* the message a program signature covers: "colibri-program 1\n" path(lower case) "\n" BLAKE2b-256 */
static size_t program_msg(uint8_t *msg, const char *devpath, const uint8_t *data, size_t size) {
    size_t n = (size_t)sprintf((char *)msg, "colibri-program 1\n");
    for (const char *p = devpath; *p && n < 150; p++) msg[n++] = (uint8_t)(*p >= 'A' && *p <= 'Z' ? *p + 32 : *p);
    msg[n++] = '\n';
    crypto_blake2b(msg + n, 32, data, size);
    return n + 32;
}
static int sign_program(const char *keyfile, const char *file, const char *devpath) {
    CtlSecret me;
    char name[40], sp[512];
    uint8_t msg[200], sig[64], *data;
    size_t size, n;
    FILE *f;
    if (devpath[0] != '/' || strlen(devpath) > 90) return fail("the program's path on the device, like /system/bin/tool (got %s)", devpath);
    if (!load_key(keyfile, &me, name)) return fail("cannot read the key %s", keyfile);
    if (!(data = read_all(file, &size))) return fail("cannot read %s", file);
    n = program_msg(msg, devpath, data, size);
    crypto_ed25519_sign(sig, me.ed_secret, msg, n);
    crypto_wipe(&me, sizeof(me));
    free(data);
    snprintf(sp, sizeof(sp), "%s.sig", file);
    if (!(f = fopen(sp, "w"))) return fail("cannot write %s", sp);
    fprintf(f, "colibri-sig 1 %s ", name);
    put_hex(f, sig, 64);
    fprintf(f, "\n");
    fclose(f);
    printf("%s: signed by %s for %s -- copy both files to the device\n", sp, name, devpath);
    return 0;
}
#ifndef COLIBRI_PROGRAM
#include <dirent.h>
static int has_entry(const char *folder, const char *name) {    /* spelled exactly so (any file system) */
    DIR *d = opendir(folder);
    struct dirent *e;
    int found = 0;
    while (d && (e = readdir(d))) if (!strcmp(e->d_name, name)) found = 1;
    if (d) closedir(d);
    return found;
}
static int root_pub(const char *keyfile) {
    CtlSecret me;
    char name[40];
    if (!load_key(keyfile, &me, name)) return fail("cannot read the key %s", keyfile);
    put_hex(stdout, me.pub.ed, 32);
    printf("\n");
    crypto_wipe(&me, sizeof(me));
    return 0;
}
/* every file under dir (one stick folder) as a "file" line; dev = its path on the device */
static int list_files(FILE *out, const char *dir, const char *dev) {
    DIR *d = opendir(dir);
    struct dirent *e;
    int count = 0;
    if (!d) return 0;
    while ((e = readdir(d))) {
        char path[1024], devp[512];
        struct stat st;
        size_t size;
        uint8_t *data, h[32];
        if (e->d_name[0] == '.') continue;                          /* ., .. and the Mac's ._ files */
        if (strlen(e->d_name) > 4 && !strcasecmp(e->d_name + strlen(e->d_name) - 4, ".sig")) continue;
        snprintf(path, sizeof(path), "%s/%s", dir, e->d_name);
        snprintf(devp, sizeof(devp), "%s/%s", dev, e->d_name);
        for (char *p = devp; *p; p++) if (*p >= 'A' && *p <= 'Z') *p += 32;
        if (stat(path, &st)) continue;
        if (S_ISDIR(st.st_mode)) { count += list_files(out, path, devp); continue; }
        if (strlen(devp) >= 96 || !(data = read_all(path, &size))) { fprintf(stderr, "ctl: skipped %s\n", path); continue; }
        crypto_blake2b(h, 32, data, size);
        free(data);
        fprintf(out, "file %s ", devp);
        put_hex(out, h, 32);
        fprintf(out, "\n");
        count++;
    }
    closedir(d);
    return count;
}
static int make_manifest(const char *keyfile, const char *colibri, const char *rules, const char *release) {
    CtlSecret me;
    char name[40], path[1024], line[512];
    static char text[1 << 20];
    uint8_t sig[64];
    FILE *mem, *r, *f;
    int n = 0;
    size_t len;
    if (!load_key(keyfile, &me, name)) return fail("cannot read the key %s", keyfile);
    if (!(mem = fmemopen(text, sizeof(text) - 200, "w"))) return fail("out of memory%s", "");
    fprintf(mem, "colibri-manifest 1\n# the programs this system may run; signed by the root key '%s'.\n", name);
    fprintf(mem, "# Made with 'ctl manifest'. Changing one letter breaks the signature: the device locks down.\n");
    if (release) fprintf(mem, "release %s\n", release);         /* a device never goes back to an older one */
    if ((r = fopen(rules, "r"))) {                                  /* the rules (policy, signer) */
        while (fgets(line, sizeof(line), r)) {
            char w0[16];
            if (sscanf(line, "%15s", w0) == 1 && (!strcmp(w0, "policy") || !strcmp(w0, "signer") || !strcmp(w0, "plain"))) fputs(line, mem);
        }
        fclose(r);
    } else fprintf(stderr, "ctl: no rules file %s -- the defaults apply\n", rules);
    /* the PC stick names folders in capitals, the Pi's files in small letters (Linux tells them apart) */
    int low;
    low = has_entry(colibri, "system");
    snprintf(path, sizeof(path), low ? "%s/system/bin" : "%s/SYSTEM/BIN", colibri);
    n += list_files(mem, path, "/system/bin");
    snprintf(path, sizeof(path), low ? "%s/system/core" : "%s/SYSTEM/CORE", colibri);
    n += list_files(mem, path, "/system/core");
    fflush(mem);
    len = (size_t)ftell(mem);
    fclose(mem);
    crypto_ed25519_sign(sig, me.ed_secret, (const uint8_t *)text, len);
    crypto_wipe(&me, sizeof(me));
    snprintf(path, sizeof(path), low ? "%s/system/manifest.txt" : "%s/SYSTEM/MANIFEST.TXT", colibri);
    if (!(f = fopen(path, "w"))) return fail("cannot write %s", path);
    fwrite(text, 1, len, f);
    fprintf(f, "sig ");
    put_hex(f, sig, 64);
    fprintf(f, "\n");
    fclose(f);
    printf("  Signed list  %d programs, root key '%s'\n", n, name);
    return 0;
}
#endif

/* --- operator commands ------------------------------------------------------------ */
static int keygen(const char *name) {
    CtlSecret s;
    uint8_t rnd[64];
    char path[96], a[96], b[48], line[256], fp[24];
    FILE *f;
    if (strlen(name) > 32 || strchr(name, '/')) return fail("a short name, please: %s", name);
    snprintf(path, sizeof(path), "%s.key", name);
    if ((f = fopen(path, "r"))) { fclose(f); return fail("%s exists already -- not overwritten", path); }
    get_random(rnd, 64);
    ctl_make_secret(&s, rnd);
    ctl_b64_encode(s.ed_secret, 64, a); ctl_b64_encode(s.x_secret, 32, b);
    if (!(f = fopen(path, "w"))) return fail("cannot write %s", path);
    fprintf(f, "colibri-owner-key %s %s %s\n", name, a, b);
    fclose(f);
    key_file_private(path);
    crypto_wipe(&s.ed_secret, 64); crypto_wipe(&s.x_secret, 32); crypto_wipe(a, sizeof(a)); crypto_wipe(b, sizeof(b));
    ctl_public_line("owner", name, &s.pub, line, sizeof(line));
    ctl_fingerprint_text(&s.pub, fp);
    printf("made %s -- the SECRET key: whoever has it can control the device. Keep it safe.\n\n", path);
    printf("Put into config/control.conf (then build again):\n  %s\n\nfingerprint %s\n", line, fp);
    return 0;
}

static char *capture;                       /* not 0: the answer goes here instead of the screen */
static int capture_max;

/* "via": wait for the device's next genuine report, then talk to where it came from.
   Found once per run: unlock asks twice and must not wait twice. */
static int via_found, via_port;
static unsigned via_ip;
static int via_wait(Device *d, const CtlSecret *me) {
    char text[CTL_PART + 1];
    uint64_t seq, until = now_ms() + 600000;
    if (via_found) { d->ip = via_ip; d->port = via_port; return 1; }
    if (udp_open(d->via) < 0) return 0;
    fprintf(stderr, "waiting on port %d for %s to report in (it does every few seconds, see 'report' in its control.conf) ...\n", d->via, d->name);
    while (now_ms() < until) {
        uint8_t in[CTL_PACKET];
        int k = udp_recv(in, sizeof(in), 1000);
        if (k <= 0 || !ctl_report_open(in, k, me, &d->pub, &seq, text)) continue;
        fprintf(stderr, "%s\n", text);
        d->ip = last_from_ip; d->port = last_from_port;
        via_found = 1;
        via_ip = d->ip; via_port = d->port;
        return 1;
    }
    return 0;
}

static int send_cmd(const char *keyfile, const char *devfile, const char *cmd) {
    CtlSecret me;
    Device d;
    char name[40];
    uint8_t pkt[CTL_PACKET], key[32], rnd[56];
    uint64_t counter = now_ms();
    int n, tries;
    if (!load_key(keyfile, &me, name)) return fail("cannot read the key %s", keyfile);
    if (!load_device(devfile, &d)) return fail("%s needs a 'device ...' line and an 'at IP PORT' or 'via PORT' line", devfile);
    if (d.via) { if (!via_wait(&d, &me)) return fail("no report from %s within 10 minutes (is 'report' in its control.conf pointing at this computer and port?)", d.name); }
    else if (udp_open(0) < 0) return fail("no network%s", "");
    for (tries = 0; tries < 3; tries++) {
        char got[64] = { 0 };
        int parts = -1, have = 0, code = 0;
        static char text[64][CTL_PART + 1];
        int len[64];
        uint64_t until;
        get_random(rnd, 56);
        n = ctl_command_make(pkt, key, &me, name, &d.pub, counter, tries ? CTL_RESEND : CTL_RUN, cmd, rnd);
        if (!n) return fail("the command is too long%s", "");
        udp_send(pkt, n, d.ip, d.port);
        until = now_ms() + (tries ? 5000 : 65000);
        while (now_ms() < until && (parts < 0 || have < parts)) {
            uint8_t in[CTL_PACKET];
            CtlAnswer a;
            int k = udp_recv(in, sizeof(in), 500);
            if (k <= 0 || !ctl_answer_open(in, k, key, &d.pub, &a) || a.counter != counter || a.part >= 64) continue;
            parts = a.parts; code = a.code;
            if (!got[a.part]) { got[a.part] = 1; have++; memcpy(text[a.part], a.text, (size_t)a.len); len[a.part] = a.len; }
        }
        if (parts > 0 && have == parts) {
            if (capture) {
                int at = 0;
                for (int p = 0; p < parts && at + len[p] < capture_max; p++) { memcpy(capture + at, text[p], (size_t)len[p]); at += len[p]; }
                capture[at] = 0;
                return code;
            }
            for (int p = 0; p < parts; p++) fwrite(text[p], 1, (size_t)len[p], stdout);
            if (len[parts - 1] && text[parts - 1][len[parts - 1] - 1] != '\n') printf("\n");
            if (code == CTL_CODE_LOCKED) return fail("(nothing ran)%s", "");
            if (code == CTL_CODE_OLD) return fail("the device refused it as already used: is this computer's clock behind?%s", "");
            if (code == CTL_CODE_FAILED) return fail("the device could not start it%s", "");
            if (code == CTL_CODE_TIMEOUT) return fail("it ran too long and was ended (control.conf: timeout)%s", "");
            if (code) fprintf(stderr, "(exit code %d)\n", code);
            return code ? 1 : 0;
        }
        if (parts < 0 && tries == 0) { fprintf(stderr, "ctl: no answer yet, asking again ...\n"); continue; }
        if (parts > 0) fprintf(stderr, "ctl: %d of %d parts arrived, asking for the rest ...\n", have, parts);
    }
    return fail("no (complete) answer from %s -- wrong address, port closed, or the device does not know this key", d.name);
}

static int listen_reports(int port, const char *keyfile, const char *devfile) {
    CtlSecret me;
    Device d;
    char name[40], text[CTL_PART + 1];
    uint64_t seq, last_seq = 0;
    if (!load_key(keyfile, &me, name)) return fail("cannot read the key %s", keyfile);
    if (!load_device(devfile, &d)) return fail("%s needs a 'device ...' line and an 'at IP PORT' or 'via PORT' line", devfile);
    if (udp_open(port) < 0) return fail("cannot use that port%s", "");
    fprintf(stderr, "waiting for reports from %s on port %d (Ctrl+C ends)\n", d.name, port);
    for (;;) {
        uint8_t in[CTL_PACKET];
        int k = udp_recv(in, sizeof(in), 1000);
        if (k <= 0) continue;
        if (!ctl_report_open(in, k, &me, &d.pub, &seq, text)) { fprintf(stderr, "(a packet that is not a genuine report -- ignored)\n"); continue; }
        if (seq <= last_seq) { fprintf(stderr, "(an old report sent again -- ignored)\n"); continue; }
        last_seq = seq;
        printf("%s\n", text);
        fflush(stdout);
    }
}

/* --- on the device ---------------------------------------------------------------- */
#define CONF "/system/control.conf"
static int conf_show(void) {
    FILE *f = fopen(CONF, "r");
    char line[512];
    int no = 0;
    if (!f) { printf("%s does not exist yet: nobody may send commands\n", CONF); return 0; }
    while (fgets(line, sizeof(line), f)) printf("%3d  %s", ++no, line);
    fclose(f);
    return 0;
}
static int conf_add(int argc, char **argv) {
    char line[512] = "";
    FILE *f;
    for (int i = 0; i < argc; i++) { if (strlen(line) + strlen(argv[i]) + 2 >= sizeof(line)) return fail("too long%s", ""); if (i) strcat(line, " "); strcat(line, argv[i]); }
    if (!strncmp(line, "owner ", 6)) {
        char n[64], a[64], b[64];
        CtlPublic p;
        if (sscanf(line + 6, "%63s %63s %63s", n, a, b) != 3 || !ctl_parse_public(a, b, &p)) return fail("owner NAME <ed25519> <x25519> -- as 'ctl keygen' printed it%s", "");
        {
            char fp[24];
            ctl_fingerprint_text(&p, fp);
            printf("owner %s, fingerprint %s -- compare it with what keygen showed\n", n, fp);
        }
    } else if (strncmp(line, "report ", 7) && strncmp(line, "port ", 5) && strncmp(line, "name ", 5) && strncmp(line, "timeout ", 8))
        return fail("owner, report, port, name or timeout%s", "");
    (void)f;
    /* who may control the device is fixed when Colibri is built (config/README.md) */
    printf("fine. Owners and the control line cannot change while Colibri runs: put this line\n"
           "into config/control.conf and build again (python3 build.py).\n");
    return 0;
}

int main(int argc, char **argv) {
    const char *w = argc > 1 ? argv[1] : "";
    if (!strcmp(w, "keygen") && argc == 3) return keygen(argv[2]);
    if (!strcmp(w, "send") && argc == 5) return send_cmd(argv[2], argv[3], argv[4]);
    if (!strcmp(w, "status") && argc == 4) return send_cmd(argv[2], argv[3], "ctl:status");
    if (!strcmp(w, "listen") && argc == 5) return listen_reports(atoi(argv[2]), argv[3], argv[4]);
    if (!strcmp(w, "lock") && (argc == 4 || argc == 5)) {
        char cmd[200];
        snprintf(cmd, sizeof(cmd), "ctl:lock %s", argc == 5 ? argv[4] : "no reason given");
        return send_cmd(argv[2], argv[3], cmd);
    }
    if (!strcmp(w, "veto") && argc == 4) return send_cmd(argv[2], argv[3], "ctl:veto");
    if (!strcmp(w, "sign") && argc == 5) return sign_program(argv[2], argv[3], argv[4]);
#ifndef COLIBRI_PROGRAM
    if (!strcmp(w, "manifest") && (argc == 5 || argc == 6)) return make_manifest(argv[2], argv[3], argv[4], argc == 6 ? argv[5] : 0);
    if (!strcmp(w, "rootpub") && argc == 3) return root_pub(argv[2]);
#endif
    if (!strcmp(w, "sms") && argc == 5) {
        CtlSecret me;
        Device d;
        char name[40], text[200];
        if (!load_key(argv[2], &me, name)) return fail("cannot read the key %s", argv[2]);
        if (!load_device(argv[3], &d)) return fail("%s needs a 'device ...' line and an 'at IP PORT' or 'via PORT' line", argv[3]);
        if (!ctl_sms_make(text, &me, &d.pub, now_ms(), argv[4])) return fail("too long for one SMS (at most 59 letters)%s", "");
        printf("%s\n", text);
        fprintf(stderr, "(%d letters -- send it as one SMS to the device's number; it works once, for this device only)\n", (int)strlen(text));
        return 0;
    }
    if (!strcmp(w, "unlock") && argc == 4) {
        /* first the device's question for this lockdown, then the signed answer to it */
        static char got[2048];
        char cmd[200], *p;
        int r;
        capture = got; capture_max = sizeof(got);
        r = send_cmd(argv[2], argv[3], "ctl:challenge");
        capture = 0;
        if (r != 0 || !(p = strstr(got, "challenge ")) || strlen(p + 10) < 64) { printf("%s\n", got); return r ? r : 1; }
        snprintf(cmd, sizeof(cmd), "ctl:approve %.64s", p + 10);
        printf("the device's question: %.16s...\n", p + 10);
        if ((p = strstr(got, "\npart "))) {                /* the vault is sealed: my key part, opened */
            CtlSecret me;
            char name[40];
            uint8_t blob[81], part[33];
            int ok = load_key(argv[2], &me, name) && strlen(p + 6) >= 162;
            for (int i = 0; ok && i < 81; i++) { unsigned v; ok = sscanf(p + 6 + 2 * i, "%2x", &v) == 1; blob[i] = (uint8_t)v; }
            if (!ok || !ctl_open_part(&me, blob, part)) { crypto_wipe(&me, sizeof(me)); return fail("the device's key part does not open with %s", argv[2]); }
            crypto_wipe(&me, sizeof(me));
            for (int i = 0; i < 33; i++) snprintf(cmd + strlen(cmd), sizeof(cmd) - strlen(cmd), i ? "%02x" : " %02x", part[i]);
            crypto_wipe(part, sizeof(part));
            printf("my part of the vault key goes along (sealed for the device)\n");
        }
        return send_cmd(argv[2], argv[3], cmd);
    }
    if (!strcmp(w, "id")) {
        FILE *f = fopen("/system/control/device.pub", "r");
        char line[512], tag[16], n[64], a[64], b[64], fp[24];
        CtlPublic p;
        if (!f || !fgets(line, sizeof(line), f)) return fail("no device key yet (ctld makes it at the start)%s", "");
        fclose(f);
        printf("%s", line);
        if (sscanf(line, "%15s %63s %63s %63s", tag, n, a, b) == 4 && ctl_parse_public(a, b, &p)) {
            ctl_fingerprint_text(&p, fp);
            printf("fingerprint %s\n", fp);
        }
        return 0;
    }
    if (!strcmp(w, "conf")) return conf_show();
    if (!strcmp(w, "add") && argc > 2) return conf_add(argc - 2, argv + 2);
    fprintf(stderr, "ctl keygen NAME | send KEY DEVICE \"command\" | status KEY DEVICE | listen PORT KEY DEVICE\n"
                    "    lock KEY DEVICE \"reason\" | unlock KEY DEVICE | veto KEY DEVICE | sms KEY DEVICE \"command\"\n"
                    "    id | conf | ctl add LINE  (checks a line for config/control.conf)\n");
    return 2;
}
