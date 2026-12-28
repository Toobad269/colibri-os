/* Colibri Lite -- only genuine programs run.

   Whoever builds Colibri Lite has a root key (ctl keygen). Its public half is built into the
   kernel (rootkey_data.h, made by build.py). The build also writes /system/manifest.txt:
   every program in /system/bin and /system/core with its BLAKE2b fingerprint, the rules
   below, and at the end the root key's Ed25519 signature over all of it.

   The kernel
   - checks the signature when it starts: a missing or changed list = lockdown, nothing runs;
   - checks a program's fingerprint each time it starts it;
   - refuses any change to a listed program or to the list itself -- also with sudo
     (an update means a new signed list, made by whoever holds the root key);
   - looks at one listed program per second, so a change in memory is found too.

   A program that is not in the list may still run if a "signer" from the list signed it:
   a file next to it, NAME.sig = "colibri-sig 1 SIGNER <128 hex>" (made with: ctl sign).

   The rules are in the signed list, so nobody can change them on the device:
     policy unknown_program refuse|lockdown|allow    not listed and not signed (default refuse)
     policy bad_program lockdown|refuse               listed but changed, or a bad signature
     signer NAME <64 hex>                             may sign extra programs
   They come from system/integrity.conf when the list is made. */

#include "rootkey_data.h"           /* integrity_root_pub[32], made by build.py */

#define INT_FILES 512
typedef struct { char path[96]; u8 hash[32]; } IntFile;
static IntFile *int_files;
static int int_nfiles, int_ok, int_next;
static struct { char name[33]; u8 pub[32]; } int_signers[16];
static int int_nsigners;
static u64 int_release;               /* "release A.B.C.D" from the list, 0 = none */
static int int_unknown = 0;          /* 0 refuse, 1 lockdown, 2 allow */
static int int_bad = 1;              /* 0 refuse, 1 lockdown */
static int int_vault = 1, int_chip = 1;     /* vault.c: encrypt the data; use the chip's secret */
static char int_plain[8][96];        /* more paths the vault leaves plain */
static int int_nplain;
static u64 int_last_check;

static int int_hexval(int c) {
    c = lower(c);
    return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1;
}
static int int_hex(const char *s, u8 *out, int n) {           /* exactly 2n hex digits */
    for (int i = 0; i < n; i++) {
        int h = int_hexval(s[2 * i]), l = h < 0 ? -1 : int_hexval(s[2 * i + 1]);
        if (h < 0 || l < 0) return 0;
        out[i] = (u8)(h << 4 | l);
    }
    return int_hexval(s[2 * n]) < 0;
}
/* the next word of a line: copied into w, returns where the rest starts */
static const char *int_word(const char *s, const char *end, char *w, int max) {
    int k = 0;
    while (s < end && (*s == ' ' || *s == '\t')) s++;
    while (s < end && *s != ' ' && *s != '\t' && *s != '\r' && *s != '\n') { if (k < max - 1) w[k++] = *s; s++; }
    w[k] = 0;
    return s;
}

static void int_problem(const char *what, const char *path, int lockdown) {
    char why[96];
    format(why, sizeof(why), "%s: %s", what, path);
    klog("Integrity: %s%s", why, lockdown ? " -- lockdown" : " -- not started");
    if (lockdown) nls_lock(why);
}

/* read and check /system/manifest.txt; 1 = genuine */
static int int_load(void) {
    Node *m = node_find("/system/manifest.txt");
    const char *t, *end, *sig = 0, *p;
    u8 s[64];
    if (!m || m->is_dir || m->size < 30) { klog("Integrity: /system/manifest.txt is missing"); return 0; }
    t = (const char *)m->data;
    end = t + m->size;
    for (p = t; p + 5 < end; p++) if (p[0] == '\n' && !memcmp(p + 1, "sig ", 4)) sig = p + 1;
    if (!sig || memcmp(t, "colibri-manifest 1\n", 19)) { klog("Integrity: the list has no signature"); return 0; }
    {   /* the hex reader reads up to 129 characters: copy them first, never read past the file */
        char h[130];
        u64 have = (u64)(end - (sig + 4));
        if (have > 129) have = 129;
        memcpy(h, sig + 4, have);
        h[have] = 0;
        if (!int_hex(h, s, 64)) { klog("Integrity: the list's signature is malformed"); return 0; }
    }
    if (crypto_ed25519_check(s, integrity_root_pub, (const u8 *)t, (size_t)(sig - t))) {
        klog("Integrity: the list's signature is wrong (changed, or signed by another key)");
        return 0;
    }
    if (!int_files) int_files = kmalloc(sizeof(IntFile) * INT_FILES);
    if (!int_files) return 0;
    int_nfiles = int_nsigners = 0;
    for (p = t; p < sig; ) {
        const char *eol = p;
        char w0[16], w1[100], w2[140];
        while (eol < sig && *eol != '\n') eol++;
        {
            const char *r = int_word(p, eol, w0, sizeof(w0));
            r = int_word(r, eol, w1, sizeof(w1));
            int_word(r, eol, w2, sizeof(w2));
        }
        if (!strcmp(w0, "file") && int_nfiles < INT_FILES && w1[0] == '/' && strlen(w1) < 96 && int_hex(w2, int_files[int_nfiles].hash, 32)) {
            format(int_files[int_nfiles].path, 96, "%s", w1);
            int_nfiles++;
        } else if (!strcmp(w0, "signer") && int_nsigners < 16 && strlen(w1) < 33 && int_hex(w2, int_signers[int_nsigners].pub, 32)) {
            format(int_signers[int_nsigners].name, 33, "%s", w1);
            int_nsigners++;
        } else if (!strcmp(w0, "policy") && !strcmp(w1, "unknown_program")) {
            int_unknown = !strcmp(w2, "allow") ? 2 : !strcmp(w2, "lockdown") ? 1 : 0;
        } else if (!strcmp(w0, "policy") && !strcmp(w1, "bad_program")) {
            int_bad = !strcmp(w2, "refuse") ? 0 : 1;
        } else if (!strcmp(w0, "policy") && !strcmp(w1, "vault")) {
            int_vault = strcmp(w2, "off") != 0;
        } else if (!strcmp(w0, "policy") && !strcmp(w1, "vault_chip")) {
            int_chip = strcmp(w2, "ignore") != 0;
        } else if (!strcmp(w0, "release")) {          /* A.B.C.D -> one number that grows */
            u64 v = 0, part = 0;
            int dots = 0;
            for (const char *q = w1; ; q++) {
                if (*q >= '0' && *q <= '9') part = part * 10 + (u64)(*q - '0');
                else { v = (v << 16) | (part & 0xFFFF); part = 0; if (*q != '.' || ++dots > 3) break; }
            }
            int_release = dots == 3 ? v : 0;
        } else if (!strcmp(w0, "plain") && w1[0] == '/' && int_nplain < 8 && strlen(w1) < 96) {
            format(int_plain[int_nplain], 96, "%s", w1);
            for (char *q = int_plain[int_nplain]; *q; q++) *q = (char)lower(*q);
            int_nplain++;
        }
        p = eol + 1;
    }
    if (CFG_ARMED) {                   /* armed (docs/ARM.md): only what is in the list, nothing new */
        int_nsigners = 0;
        if (int_unknown == 2) int_unknown = 1;
        int_bad = 1;
        int_vault = 1;
    }
    return 1;
}

static IntFile *int_find(const char *path) {
    for (int i = 0; i < int_nfiles; i++) if (same_name(int_files[i].path, path)) return &int_files[i];
    return 0;
}
static int int_matches(const IntFile *f, Node *n) {
    u8 h[32];
    if (!n || n->is_dir) return 0;
    crypto_blake2b(h, 32, n->data, n->size);
    return crypto_verify32(h, f->hash) == 0;
}

void integrity_init(void) {
    int bad = 0;
    int_ok = int_load();
    if (!int_ok) {
        nls_lock("system files: the signed list (/system/manifest.txt) is missing or changed");
        return;
    }
    for (int i = 0; i < int_nfiles; i++) {
        Node *n = node_find(int_files[i].path);
        if (!int_matches(&int_files[i], n)) { int_problem(n ? "changed program" : "missing program", int_files[i].path, int_bad); bad++; }
    }
    klog("Integrity: %d programs checked against the signed list%s (%d signers; unknown programs: %s)",
         int_nfiles, bad ? ", PROBLEMS FOUND" : ", all genuine", int_nsigners,
         int_unknown == 2 ? "allowed" : int_unknown == 1 ? "lockdown" : "refused");
}

/* may this program start? 0 = yes, else -C_EKEYREJECTED (and maybe a lockdown) */
int integrity_program_ok(const char *path, Node *node) {
    IntFile *f;
    char sp[110];
    Node *s;
    if (!int_ok) {
        static int said;
        if (said++ < 6) klog("Integrity: %s not started -- no genuine signed list", path);
        return -C_EKEYREJECTED;
    }
    if ((f = int_find(path))) {
        if (int_matches(f, node)) return 0;
        int_problem("changed program", path, int_bad);
        return -C_EKEYREJECTED;
    }
    /* not listed: signed by a signer from the list? */
    format(sp, sizeof(sp), "%s.sig", path);
    s = node_find(sp);
    if (s && !s->is_dir && s->size >= 16 && s->size < 300) {
        char t[300], w0[16], w1[40], w2[140], w3[8], msg[200];
        const char *r;
        u8 sig[64], h[32];
        int i, n;
        memcpy(t, s->data, s->size);
        t[s->size] = 0;
        r = int_word(t, t + s->size, w0, sizeof(w0));
        r = int_word(r, t + s->size, w3, sizeof(w3));
        r = int_word(r, t + s->size, w1, sizeof(w1));
        int_word(r, t + s->size, w2, sizeof(w2));
        for (i = 0; i < int_nsigners && strcmp(int_signers[i].name, w1); i++) ;
        if (!strcmp(w0, "colibri-sig") && !strcmp(w3, "1") && i < int_nsigners && int_hex(w2, sig, 64)) {
            crypto_blake2b(h, 32, node->data, node->size);
            n = format(msg, sizeof(msg), "colibri-program 1\n");
            for (int k = 0; path[k] && n < 150; k++) msg[n++] = (char)lower(path[k]);
            msg[n++] = '\n';
            memcpy(msg + n, h, 32);
            if (!crypto_ed25519_check(sig, int_signers[i].pub, (const u8 *)msg, (size_t)n + 32)) return 0;
        }
        int_problem("bad signature", path, int_bad);
        return -C_EKEYREJECTED;
    }
    if (int_unknown == 2) return 0;
    int_problem("unsigned program", path, int_unknown == 1);
    return -C_EKEYREJECTED;
}

/* a listed program, the list itself, or a folder holding one: nobody may change it */
int integrity_protected(const char *path) {
    int n = (int)strlen(path);
    if (same_name(path, "/system/manifest.txt")) return 1;
    for (int i = 0; i < int_nfiles; i++) {
        const char *f = int_files[i].path;
        int k;
        if (same_name(f, path)) return 1;
        for (k = 0; k < n && f[k] && lower(f[k]) == lower(path[k]); k++) ;
        if (k == n && (f[k] == '/' || n == 1)) return 1;      /* a folder above it */
    }
    return 0;
}

int integrity_vault_policy(void) { return int_vault; }
u64 integrity_release(void) { return int_release; }
int integrity_chip_policy(void) { return int_chip; }
int integrity_vault_plain_extra(const char *p) {
    for (int i = 0; i < int_nplain; i++) {
        int l = (int)strlen(int_plain[i]);
        if (int_plain[i][l - 1] == '/' ? (strlen(p) >= (u64)l && !memcmp(p, int_plain[i], (u64)l)) : !strcmp(p, int_plain[i])) return 1;
    }
    return 0;
}

/* once a second: one listed program, round and round */
void integrity_service(void) {
    Node *n;
    if (!int_ok || !int_nfiles || time_ms() - int_last_check < 1000) return;
    int_last_check = time_ms();
    int_next = (int_next + 1) % int_nfiles;
    n = node_find(int_files[int_next].path);
    if (!int_matches(&int_files[int_next], n) && !nls_locked()) int_problem("program changed while running", int_files[int_next].path, 1);
}
