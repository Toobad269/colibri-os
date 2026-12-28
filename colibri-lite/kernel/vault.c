/* Colibri Lite -- the vault: data on the stick is encrypted.

   One random data key encrypts every file that changes on the device (accounts, settings,
   control.conf, documents ...) with XChaCha20-Poly1305: unreadable without the key, and any
   change to such a file on the stick is noticed. What must work before the key is there stays
   plain (programs, the signed list, network and modem settings, the device's control key,
   the log -- see vault_plain).

   The data key itself is kept in /system/vault.key, locked several times ("slots"):
   - chip:   with a secret only this computer's chip knows (Raspberry Pi 5: OTP; in the
             emulator a pretend chip via QEMU fw_cfg). The device opens itself at start.
   - owners: split with Shamir's method into one part per owner; any K of them together give
             the key back. Each part is locked for its owner (X25519), so only they can read it.
   - setup:  the key itself, plain -- only while neither a chip nor owners exist, and said loudly.

   A lockdown seals the vault: everything is saved, the files in memory are encrypted again,
   the key is wiped and the chip slot deleted. Only K owners, each sending their part over the
   control line (ctl unlock), bring the key back.

   The rules (on/off, use the chip, more plain paths) are in the signed list (integrity.c). */

#define VAULT_FILE "/system/vault.key"
#define VAULT_MAX_OWNERS 16
#define VAULT_BLOB 81                     /* e_pub 32 + mac 16 + part 33 */
#define VAULT_MAGIC "CVF1"                /* an encrypted file: magic, nonce 24, mac 16, text */
#define VAULT_HEAD 44

static u8 vk[32];                         /* the data key, while the vault is open */
static int vk_open;
static u8 v_check[16];                    /* BLAKE2b(key, "check"): is a key the right one? */
static int v_exists, v_needs, v_nowners, v_has_chip_slot, v_has_setup;
static int v_chip_new;                     /* this start: a chip that vault.key does not know yet (sudo arm chip) */
static int v_slot_opens;                   /* the chip slot is known to open with this chip */
static u8 v_chip_blob[72];                /* nonce 24 + mac 16 + key 32 */
static struct { char name[33]; u8 x[32]; u8 blob[VAULT_BLOB]; u8 part_hash[16]; } v_owners[VAULT_MAX_OWNERS];
static struct { u8 part[33]; int owner; } v_given[VAULT_MAX_OWNERS];
static int v_ngiven;
static u8 chip_key[32];
static int chip_have;
static int v_sealed_files, v_outside_files;
static char v_tampered[120];              /* an encrypted file that does not open: lockdown after the walk */
/* Files that must be there once they were made (users.key, settings.db): a missing one is
   someone deleting it on the stick (to start over as "a new device") -> lockdown. The list
   and the owners are signed with the data key ("mac") and, with a chip, with a key only this
   chip gives ("chipmac"): a vault.key written elsewhere does not pass. */
#define VAULT_NEED_MAX 24
#define VAULT_NEED_PATH 96
static char v_need[VAULT_NEED_MAX][VAULT_NEED_PATH];
/* 1 = it may go missing, only an older copy must not come back ("kept" in vault.key): the lists of
   SSH keys that may sign in -- else a key taken out would work again with last month's file */
static int v_need_soft[VAULT_NEED_MAX];
static int v_nneed, v_fresh, v_has_mac, v_has_chipmac, v_file_bad;

/* each required file's version: counts up with every save and is sealed into the file
   (with the path). vault.key keeps the newest, so an older copy of the file no longer
   opens. 0 = an older file without one. */
static u32 v_need_gen[VAULT_NEED_MAX];
/* the newest system version (signed program list) this stick has run: an older one = lockdown */
static u64 v_release;
static char v_lost[4][48];                  /* required files the owners let go missing (S1): users.key ... */
static int v_nlost;
static int v_need_index(const char *path) {
    for (int i = 0; i < v_nneed; i++) if (same_name(v_need[i], path)) return i;
    return -1;
}
/* what the encryption binds a file to: its path, and for a required file its version */
static void v_ad(char *ad, int max, const char *path, u32 gen) {
    int n = format(ad, max, "%s", path);
    for (char *p = ad; *p; p++) if (*p >= 'A' && *p <= 'Z') *p += 32;
    if (gen) format(ad + n, max - n, "#%u", gen);
}
/* v_need: a new entry; -1 = the list is full */
static int v_need_add(const char *path, int soft, u32 gen) {
    if (v_nneed >= VAULT_NEED_MAX || strlen(path) >= VAULT_NEED_PATH) return -1;
    format(v_need[v_nneed], VAULT_NEED_PATH, "%s", path);
    v_need_soft[v_nneed] = soft;
    v_need_gen[v_nneed] = gen;
    return v_nneed++;
}
static void v_need_remove(int i) {
    for (v_nneed--; i < v_nneed; i++) {
        memcpy(v_need[i], v_need[i + 1], VAULT_NEED_PATH);
        v_need_soft[i] = v_need_soft[i + 1];
        v_need_gen[i] = v_need_gen[i + 1];
    }
}
/* the lines for vault.key (and for its seal) */
static int v_need_lines(char *t, int max) {
    int n = 0;
    for (int i = 0; i < v_nneed; i++) {
        n += format(t + n, max - n, "%s %s", v_need_soft[i] ? "kept" : "need", v_need[i]);
        n += v_need_gen[i] ? format(t + n, max - n, " %u\n", v_need_gen[i]) : format(t + n, max - n, "\n");
    }
    return n;
}
/* (a path in small letters) a list of SSH keys that may sign in (bin/sshd.c) */
static int v_is_keylist(const char *p) {
    static const char tail[] = "/documents/.ssh/authorized_keys";
    int l = (int)strlen(p), k = (int)sizeof(tail) - 1;
    for (int i = 0; i < l; i++) if (p[i] == ' ' || p[i] == '\n') return 0;      /* (vault.key separates with them) */
    return l > k + 7 && !memcmp(p, "/users/", 7) && !strcmp(p + l - k, tail);
}
static u8 v_mac[32], v_chipmac[32];
static u8 fk[32];                         /* from the chip: signs vault.key (never changes) */
static int chip_count = -1;               /* lockdowns counted in the chip (Pi 5 customer OTP); -1 = none */

/* --- the chip ----------------------------------------------------------------------- */
/* The chip's secret comes from the processor's part (arch_chip_secret): the Pi 5's OTP,
   or in the emulator a pretend chip. It is never used as it is: a hash makes our key. */
/* The device's control key (/system/control/device.key) gets its own lock with the chip:
   dk. Unlike the vault's chip slot a lockdown does not delete it -- the control line must
   keep working while the vault is sealed. Without a chip it stays plain, as before. */
static u8 dk[32];
static int dk_have;
/* also the owners' message counters: they must keep working in a lockdown, and nobody may
   set them back (that would let an old, recorded command count again) */
static int v_is_devkey(const char *p) {
    return same_name(p, "/system/control/device.key") || same_name(p, "/system/control/counters") || same_name(p, "/system/control/silence") ||
           same_name(p, "/system/modem.conf") ||   /* the SIM PIN: locked with the chip, but modemd still reads it in a lockdown */
           same_name(p, "/system/control/report-extra");   /* your services' values: the reports go on in a lockdown */
}

/* The chip's key for the vault also takes the chip's lockdown count: every lockdown on an
   armed device burns one more bit (arch_chip_count_add), so a copy of the stick made before
   the lockdown no longer opens by itself -- the chip has moved on, the copy cannot. */
static int chip_read(void) {
    u8 b[68];
    int n = arch_chip_secret(b, 64);
    if (n < 16) { crypto_wipe(b, sizeof(b)); return 0; }
    if (!dk_have) { crypto_blake2b_keyed(dk, 32, (const u8 *)"colibri-device-key-1", 20, b, (u64)n); dk_have = 1; }
    crypto_blake2b_keyed(fk, 32, (const u8 *)"colibri-vault-file-1", 20, b, (u64)n);
    chip_count = CFG_CHIP_COUNTER ? arch_chip_count() : -1;
    if (chip_count > 0) {
        b[n] = (u8)chip_count; b[n + 1] = (u8)(chip_count >> 8); b[n + 2] = 0; b[n + 3] = 0;
        crypto_blake2b_keyed(chip_key, 32, (const u8 *)"colibri-chip-1", 14, b, (u64)n + 4);
    } else crypto_blake2b_keyed(chip_key, 32, (const u8 *)"colibri-chip-1", 14, b, (u64)n);
    crypto_wipe(b, sizeof(b));
    return 1;
}
static int v_bound(void) { return chip_have && chip_count > 0; }    /* armed: this stick belongs to this chip */

/* --- small helpers -------------------------------------------------------------------- */
static void v_hex(char *out, const u8 *b, int n) {
    static const char d[] = "0123456789abcdef";
    for (int i = 0; i < n; i++) { out[2 * i] = d[b[i] >> 4]; out[2 * i + 1] = d[b[i] & 15]; }
    out[2 * n] = 0;
}
static void v_make_check(const u8 key[32], u8 out[16]) {
    crypto_blake2b_keyed(out, 16, key, 32, (const u8 *)"colibri-vault-check", 19);
}
static void v_lower_path(char *p) { for (; *p; p++) if (*p >= 'A' && *p <= 'Z') *p += 32; }

/* GF(256), the AES field: for Shamir's method */
static u8 gf_mul(u8 a, u8 b) {
    u8 r = 0;
    while (b) { if (b & 1) r ^= a; a = (u8)((a << 1) ^ (a & 0x80 ? 0x1b : 0)); b >>= 1; }
    return r;
}
static u8 gf_inv(u8 a) { u8 r = a; for (int i = 0; i < 6; i++) { r = gf_mul(r, r); r = gf_mul(r, a); } return gf_mul(r, r); }

/* part for owner x (1..255): the polynomial with the key byte as value at 0 */
static void shamir_split(const u8 key[32], int k, int n, u8 parts[][33]) {
    u8 coef[VAULT_MAX_OWNERS];
    for (int b = 0; b < 32; b++) {
        coef[0] = key[b];
        random_bytes(coef + 1, (u64)(k - 1));
        for (int j = 0; j < n; j++) {
            u8 x = (u8)(j + 1), y = 0;
            for (int c = k - 1; c >= 0; c--) y = (u8)(gf_mul(y, x) ^ coef[c]);
            parts[j][0] = x;
            parts[j][1 + b] = y;
        }
    }
    crypto_wipe(coef, sizeof(coef));
}
static void shamir_join(u8 parts[][33], int k, u8 key[32]) {
    for (int b = 0; b < 32; b++) {
        u8 s = 0;
        for (int i = 0; i < k; i++) {
            u8 num = 1, den = 1;
            for (int j = 0; j < k; j++) if (j != i) { num = gf_mul(num, parts[j][0]); den = gf_mul(den, (u8)(parts[i][0] ^ parts[j][0])); }
            s ^= gf_mul(parts[i][1 + b], gf_mul(num, gf_inv(den)));
        }
        key[b] = s;
    }
}

/* a part locked for one owner: only their X25519 secret opens it (ctl unlock) */
static void seal_part(const u8 owner_x[32], const u8 part[33], u8 out[VAULT_BLOB]) {
    u8 e[32], shared[32], key[32], nonce[24];
    crypto_blake2b_ctx c;
    random_bytes(e, 32);
    crypto_x25519_public_key(out, e);
    crypto_x25519(shared, e, owner_x);
    crypto_blake2b_init(&c, 32);
    crypto_blake2b_update(&c, (const u8 *)"colibri-vault-part-1", 20);
    crypto_blake2b_update(&c, shared, 32);
    crypto_blake2b_update(&c, out, 32);
    crypto_blake2b_update(&c, owner_x, 32);
    crypto_blake2b_final(&c, key);
    memset(nonce, 0, 24);                           /* a fresh key every time */
    crypto_aead_lock(out + 48, out + 32, key, nonce, 0, 0, part, 33);
    crypto_wipe(e, 32); crypto_wipe(shared, 32); crypto_wipe(key, 32);
}

/* --- vault.key ------------------------------------------------------------------------- */
/* what the macs cover: the key check, the owners, the required files (not the chip slot or
   the setup key: those are locked themselves, and they change while the vault is sealed) */
static void v_mac_make(u8 out[32], const u8 *key) {
    static char t[8192];
    char h[200];
    int n = 0;
    v_hex(h, v_check, 16);
    n += format(t + n, sizeof(t) - n, "%s %d\n", h, v_needs);
    for (int i = 0; i < v_nowners; i++) {
        v_hex(h, v_owners[i].x, 32);
        n += format(t + n, sizeof(t) - n, "%s %s ", v_owners[i].name, h);
        v_hex(h, v_owners[i].part_hash, 16);
        n += format(t + n, sizeof(t) - n, "%s\n", h);
    }
    if (v_release) n += format(t + n, sizeof(t) - n, "release %lx\n", v_release);
    n += v_need_lines(t + n, sizeof(t) - n);
    for (int i = 0; i < v_nlost; i++) n += format(t + n, sizeof(t) - n, "lost %s\n", v_lost[i]);
    crypto_blake2b_keyed(out, 32, key, 32, (const u8 *)t, (u64)n);
    crypto_wipe(t, sizeof(t));
}
static void v_save(void) {
    static char t[12288];
    char h[200];
    int n = 0;
    Node *k;
    /* this chip opens it: the plain setup key must not be in the same file, not even once */
    if (v_slot_opens && v_has_chip_slot) v_has_setup = 0;
    n += format(t + n, sizeof(t) - n, "colibri-vault 1\n# the data key, locked several ways (kernel/vault.c). Only the kernel reads this.\n");
    v_hex(h, v_check, 16);
    n += format(t + n, sizeof(t) - n, "check %s\nneeds %d\n", h, v_needs);
    if (v_has_chip_slot) { v_hex(h, v_chip_blob, 72); n += format(t + n, sizeof(t) - n, "chip %s\n", h); }
    if (v_has_setup && vk_open) { v_hex(h, vk, 32); n += format(t + n, sizeof(t) - n, "setup %s\n", h); }
    for (int i = 0; i < v_nowners; i++) {
        char hx[70], hp[40];
        v_hex(hx, v_owners[i].x, 32);
        v_hex(hp, v_owners[i].part_hash, 16);
        v_hex(h, v_owners[i].blob, VAULT_BLOB);
        n += format(t + n, sizeof(t) - n, "owner %s %s %s %s\n", v_owners[i].name, hx, hp, h);
    }
    if (v_release) n += format(t + n, sizeof(t) - n, "release %lx\n", v_release);
    n += v_need_lines(t + n, sizeof(t) - n);
    for (int i = 0; i < v_nlost; i++) n += format(t + n, sizeof(t) - n, "lost %s\n", v_lost[i]);
    if (vk_open) { v_mac_make(v_mac, vk); v_has_mac = 1; }          /* sealed: nothing it covers changed */
    if (v_has_mac) { v_hex(h, v_mac, 32); n += format(t + n, sizeof(t) - n, "mac %s\n", h); }
    if (chip_have) { v_mac_make(v_chipmac, fk); v_has_chipmac = 1; v_hex(h, v_chipmac, 32); n += format(t + n, sizeof(t) - n, "chipmac %s\n", h); }
    k = node_find(VAULT_FILE);
    if (!k) k = node_create(VAULT_FILE, 0);
    if (!k) { klog("Vault: cannot write %s", VAULT_FILE); return; }
    node_truncate(k, 0);
    node_write(k, 0, (const u8 *)t, (u64)n);
    crypto_wipe(t, sizeof(t));
}

static int v_word(const char **s, const char *end, char *w, int max) {
    int k = 0;
    while (*s < end && (**s == ' ' || **s == '\t')) (*s)++;
    while (*s < end && **s != ' ' && **s != '\t' && **s != '\n' && **s != '\r') { if (k < max - 1) w[k++] = **s; (*s)++; }
    w[k] = 0;
    return k;
}
static int v_load(u8 setup_key[32], int *have_setup) {
    Node *k = node_find(VAULT_FILE);
    const char *p, *end;
    *have_setup = 0;
    v_release = 0;
    v_nlost = 0;
    v_nowners = 0; v_has_chip_slot = 0; v_needs = 1; v_nneed = 0; v_has_mac = 0; v_has_chipmac = 0;
    if (!k || k->is_dir || k->size < 16 || memcmp(k->data, "colibri-vault 1\n", 16)) return 0;
    p = (const char *)k->data; end = p + k->size;
    while (p < end) {
        char w0[16], w1[40], w2[80], w3[40], w4[180];
        const char *eol = p;
        while (eol < end && *eol != '\n') eol++;
        v_word(&p, eol, w0, sizeof(w0));
        if (!strcmp(w0, "check")) { v_word(&p, eol, w4, sizeof(w4)); int_hex(w4, v_check, 16); }
        else if (!strcmp(w0, "needs")) { v_word(&p, eol, w1, sizeof(w1)); v_needs = 0; for (char *q = w1; *q >= '0' && *q <= '9'; q++) v_needs = v_needs * 10 + (*q - '0'); }
        else if (!strcmp(w0, "chip")) { v_word(&p, eol, w4, sizeof(w4)); v_has_chip_slot = int_hex(w4, v_chip_blob, 72); }
        else if (!strcmp(w0, "setup")) { v_word(&p, eol, w4, sizeof(w4)); *have_setup = int_hex(w4, setup_key, 32); }
        else if (!strcmp(w0, "release")) {
            v_word(&p, eol, w1, sizeof(w1));
            v_release = 0;
            for (char *q = w1; *q; q++) {
                int dg = *q >= '0' && *q <= '9' ? *q - '0' : *q >= 'a' && *q <= 'f' ? *q - 'a' + 10 : -1;
                if (dg < 0) break;
                v_release = (v_release << 4) | (u64)dg;
            }
        }
        else if (!strcmp(w0, "lost") && v_nlost < 4) {
            v_word(&p, eol, w2, sizeof(w2));
            if (w2[0] == '/' && strlen(w2) < 48) format(v_lost[v_nlost++], 48, "%s", w2);
        }
        else if (!strcmp(w0, "mac")) { v_word(&p, eol, w4, sizeof(w4)); v_has_mac = int_hex(w4, v_mac, 32); }
        else if (!strcmp(w0, "chipmac")) { v_word(&p, eol, w4, sizeof(w4)); v_has_chipmac = int_hex(w4, v_chipmac, 32); }
        else if (!strcmp(w0, "need") || !strcmp(w0, "kept")) {
            v_word(&p, eol, w4, sizeof(w4));
            v_word(&p, eol, w3, sizeof(w3));
            if (w4[0] == '/') {
                u32 g = 0;
                for (char *q = w3; *q >= '0' && *q <= '9'; q++) g = g * 10 + (u32)(*q - '0');
                v_need_add(w4, w0[0] == 'k', g);
            }
        }
        else if (!strcmp(w0, "owner") && v_nowners < VAULT_MAX_OWNERS) {
            v_word(&p, eol, w1, sizeof(w1)); v_word(&p, eol, w2, sizeof(w2)); v_word(&p, eol, w3, sizeof(w3)); v_word(&p, eol, w4, sizeof(w4));
            if (strlen(w1) < 33 && int_hex(w2, v_owners[v_nowners].x, 32) && int_hex(w3, v_owners[v_nowners].part_hash, 16) &&
                int_hex(w4, v_owners[v_nowners].blob, VAULT_BLOB)) {
                format(v_owners[v_nowners].name, 33, "%s", w1);
                v_nowners++;
            }
        }
        p = eol + 1;
    }
    if (v_needs < 1) v_needs = 1;
    return 1;
}

static void chip_slot_make(void) {
    u8 nonce[24];
    random_bytes(nonce, 24);
    memcpy(v_chip_blob, nonce, 24);
    crypto_aead_lock(v_chip_blob + 40, v_chip_blob + 24, chip_key, nonce, (const u8 *)"colibri-vault-chip", 18, vk, 32);
    v_has_chip_slot = v_slot_opens = 1;
}
static int chip_slot_open(u8 key[32]) {
    return crypto_aead_unlock(key, v_chip_blob + 24, chip_key, v_chip_blob, (const u8 *)"colibri-vault-chip", 18, v_chip_blob + 40, 32) == 0;
}

/* --- which files: everything but what must work before the key is there ------------------ */
int vault_on(void) { return integrity_vault_policy() != 0; }
int vault_plain(const char *path) {
    static const char *const plain[] = {
        "/system/bin/", "/system/core/", "/system/manifest.txt", "/system/vault.key", "/system/nls.state",
        "/system/vault-owners.conf", "/system/control/device.pub",
        "/system/control/counters", "/system/modem/",
        "/system/kernel.sym", "/system/net.conf", "/system/modem.conf", 0 };
    char p[256];
    int n;
    if (!vault_on()) return 1;
    format(p, sizeof(p), "%s", path);
    v_lower_path(p);
    n = (int)strlen(p);
    if (n > 4 && !strcmp(p + n - 4, ".sig")) return 1;
    /* config/colibri.conf: the log and incoming SMS encrypted too (then, while the vault is
       sealed, they stay in memory and are not saved) */
    if (!strcmp(p, "/system/log.txt")) return !CFG_ENCRYPT_LOG;
    if (v_is_devkey(p)) return !dk_have;                     /* with a chip: its own lock (dk) */
    if (!memcmp(p, "/system/control/sms-in/", 23)) return !CFG_ENCRYPT_SMS;
    for (int i = 0; plain[i]; i++) {
        int l = (int)strlen(plain[i]);
        if (plain[i][l - 1] == '/' ? (strlen(p) >= (u64)l && !memcmp(p, plain[i], (u64)l)) : !strcmp(p, plain[i])) return 1;
    }
    return integrity_vault_plain_extra(p);
}

static int v_node_path(Node *n, char *out, int max) {
    int len;
    if (!n->parent) { out[0] = 0; return 0; }
    len = v_node_path(n->parent, out, max);
    return len + format(out + len, max - len, "/%s", n->name);
}

/* encrypt size bytes for the stick: a new buffer (pages), or 0 */
static u8 *v_encrypt(const char *path, const u8 *data, u64 size, u64 *out_size, u64 *out_pages, int to_stick);
/* for the stick: a required file gets its next version */
u8 *vault_encrypt(const char *path, const u8 *data, u64 size, u64 *out_size, u64 *out_pages) {
    return v_encrypt(path, data, size, out_size, out_pages, 1);
}
static u8 *v_encrypt(const char *path, const u8 *data, u64 size, u64 *out_size, u64 *out_pages, int to_stick) {
    char ad[256];
    u8 *b;
    u64 pages = (size + VAULT_HEAD + PAGE_SIZE - 1) / PAGE_SIZE;
    const u8 *key = vk;
    int need = v_need_index(path);
    u32 gen;
    format(ad, sizeof(ad), "%s", path);
    v_lower_path(ad);
    if (need < 0 && vk_open && to_stick && v_is_keylist(ad) && (need = v_need_add(ad, 1, 0)) < 0)
        klog("Vault: too many key lists -- an older copy of %s would still open", path);
    gen = need >= 0 ? v_need_gen[need] : 0;
    if (dk_have && v_is_devkey(ad)) key = dk;
    else if (!vk_open) return 0;
    if (need >= 0 && vk_open && to_stick) {     /* a new version on the stick: older copies stop opening */
        v_need_gen[need] = ++gen;
        v_save();
    }
    v_ad(ad, sizeof(ad), path, gen);
    b = (u8 *)pages_alloc(pages);
    if (!b) return 0;
    memcpy(b, VAULT_MAGIC, 4);
    random_bytes(b + 4, 24);
    crypto_aead_lock(b + VAULT_HEAD, b + 28, key, b + 4, (const u8 *)ad, strlen(ad), data, size);
    *out_size = size + VAULT_HEAD;
    *out_pages = pages;
    return b;
}
/* 1 = may be written now (and encrypt or not); 0 = not now (the vault is closed) */
int vault_write_plan(Node *k, const char *path, int *encrypt) {
    *encrypt = 0;
    if (k->sealed == 1) return 1;                    /* already encrypted in memory: as it is */
    if (k->sealed) return 0;                         /* an ignored outside file */
    if (vault_plain(path)) return 1;
    if (!vk_open && !(dk_have && v_is_devkey(path))) return 0;
    *encrypt = 1;
    return 1;
}

static int v_decrypt_node(Node *k, const char *path) {
    char ad[256];
    u64 n;
    int need = v_need_index(path), tries;
    const u8 *key;
    if (k->size < VAULT_HEAD || memcmp(k->data, VAULT_MAGIC, 4)) return -1;
    format(ad, sizeof(ad), "%s", path);
    v_lower_path(ad);
    key = dk_have && v_is_devkey(ad) ? dk : vk;
    n = k->size - VAULT_HEAD;
    /* a required file: the version vault.key names -- or the next one (the power went
       between saving the file and saving vault.key). Anything older does not open. */
    tries = need >= 0 ? 2 : 1;
    for (int t = 0; t < tries; t++) {
        u32 gen = need >= 0 ? v_need_gen[need] + (u32)t : 0;
        u8 mac[16];
        v_ad(ad, sizeof(ad), path, gen);
        memcpy(mac, k->data + 28, 16);
        if (!crypto_aead_unlock(k->data + VAULT_HEAD, mac, key, k->data + 4, (const u8 *)ad, strlen(ad), k->data + VAULT_HEAD, n)) {
            /* (vault.key itself does not check out: it must not get a new seal) */
            if (t && vk_open && !v_tampered[0]) { v_need_gen[need] = gen; v_save(); }
            else if (need < 0 && vk_open && !v_tampered[0] && v_is_keylist(ad)) fat_changed(k);   /* from before it had a version: gets one now */
            goto opened;
        }
    }
    return -2;
opened:
    memmove(k->data, k->data + VAULT_HEAD, n);
    k->size = n;
    k->sealed = 0;
    return 0;
}

/* every file node: open the encrypted ones (key there) or keep them sealed */
/* a file that is not genuine: nobody reads its content -- not programs, not the kernel
   (it stays on the stick as it is, for whoever looks into it later) */
static void v_drop(Node *k) {
    k->sealed = 2;
    if (k->data && k->size) memset(k->data, 0, k->size);
    k->size = 0;
}
/* a required file: there, and opened by the vault (not ignored) */
static int v_have(const char *path) {
    Node *n = node_find(path);
    return n && n->sealed != 2;
}

static void v_walk_open(Node *d, int first_time) {
    for (Node *k = d->child; k; k = k->next) {
        char path[256];
        if (k->is_dir) { v_walk_open(k, first_time); continue; }
        if (k->sealed == 2 || k->from_boot) continue;             /* boot.img: signed, stays plain */
        v_node_path(k, path, sizeof(path));
        if (vault_plain(path)) continue;
        if (k->size >= VAULT_HEAD && !memcmp(k->data, VAULT_MAGIC, 4)) {
            if (!vk_open && !(dk_have && v_is_devkey(path))) { k->sealed = 1; v_sealed_files++; continue; }
            if (k->sealed == 0 && first_time < 0) continue;         /* already open */
            if (v_decrypt_node(k, path) < 0) {
                format(v_tampered, sizeof(v_tampered), "an encrypted file was changed on the stick: %s", path);
                klog("Vault: %s", v_tampered);
                v_drop(k);
                v_outside_files++;
            }
        } else if (k->sealed == 0 && first_time < 0) {
            continue;                                               /* made in memory since */
        } else if (first_time > 0) {
            fat_changed(k);                                         /* the first start: encrypt it */
        } else if (v_chip_new && v_is_devkey(path)) {
            fat_changed(k);                                         /* plain until now, there was no chip to lock it with: locked from now on */
        } else {
            /* plain where everything is encrypted: put there from outside -- not trusted */
            klog("Vault: ignored %s -- a plain file where only encrypted ones belong (put on the stick from outside?)", path);
            v_drop(k);
            v_outside_files++;
        }
    }
}

/* the files in memory: encrypted again, the plain text wiped (idle: only what no program has open) */
static void v_walk_seal_how(Node *d, int idle) {
    for (Node *k = d->child; k; k = k->next) {
        char path[256];
        u64 size, pages;
        u8 *b;
        if (k->is_dir) { v_walk_seal_how(k, idle); continue; }
        if (k->sealed || k->from_boot || (idle && (k->opens > 0 || k->dirty))) continue;   /* (changed: saved first, that gives it its next version) */
        v_node_path(k, path, sizeof(path));
        if (vault_plain(path) || v_is_devkey(path)) continue;   /* the device key keeps its own lock */
        b = v_encrypt(path, k->data, k->size, &size, &pages, 0);   /* in memory only: same version */
        if (!b) { memset(k->data, 0, k->size); k->size = 0; k->sealed = 2; continue; }   /* no memory: wipe it */
        memset(k->data, 0, k->size);
        if (k->capacity) pages_free((u64)k->data, k->capacity / PAGE_SIZE);
        k->data = b; k->size = size; k->capacity = pages * PAGE_SIZE;
        k->sealed = 1;                               /* stays dirty if it was: then it is saved like this */
        if (!idle) v_sealed_files++;
    }
}
static void v_walk_seal(Node *d) { v_walk_seal_how(d, 0); }

/* config/colibri.conf seal_in_memory: the vault's files stay encrypted in memory too.
   Whoever looks one up (node_find: a program opening it, the kernel reading it) gets it
   opened; once no program has it open, it is encrypted again within 2 seconds. So the
   plain text is in memory only while it is used. */
void vault_node_open(Node *k) {
    char path[256];
    if (!CFG_SEAL_IN_MEMORY || !k || k->sealed != 1 || !vk_open) return;
    v_node_path(k, path, sizeof(path));
    if (v_decrypt_node(k, path) < 0) klog("Vault: %s does not check out in memory", path);
}
void vault_reseal_idle(void) {
    static u64 next;
    if (!CFG_SEAL_IN_MEMORY || !vk_open || !vault_on() || ticks < next) return;
    next = ticks + 2000;
    v_walk_seal_how(node_root(), 1);
}

/* --- start ------------------------------------------------------------------------------ */
void vault_init(void) {
    u8 setup_key[32];
    int have_setup, in_file = 0, first = 0;
    if (!vault_on()) { klog("Vault: off (the signed rules say so) -- data on the stick is NOT encrypted"); return; }
    chip_have = integrity_chip_policy() ? chip_read() : 0;
    if (!v_load(setup_key, &have_setup)) {
        if (node_find(VAULT_FILE)) { nls_lock("the vault file (/system/vault.key) is damaged"); v_walk_open(node_root(), 0); return; }
        if (v_bound()) {                       /* this chip had a vault: the file was deleted, not "a new device" */
            nls_lock("the vault file (/system/vault.key) is missing on an armed device");
            v_walk_open(node_root(), 0);
            return;
        }
        if (CFG_ARMED && chip_have && chip_count == 0 && arch_chip_count_add() == 0) {
            chip_read();                                        /* bound now: count 1 */
            klog("Vault: this chip now belongs to this stick (lockdown count %d)", chip_count);
        }
        random_bytes(vk, 32);                                   /* the very first start */
        vk_open = 1;
        v_fresh = 1;
        v_make_check(vk, v_check);
        if (chip_have) chip_slot_make();
        v_has_setup = !chip_have;
        v_save();
        first = 1;
        klog("Vault: new data key made%s", chip_have ? ", locked with the chip" : " -- NOT protected yet (no chip, no owners)");
    } else if (chip_have && (v_has_chipmac ? ({ u8 m[32]; v_mac_make(m, fk); crypto_verify32(m, v_chipmac); })
                                          : (v_bound() || v_has_chip_slot))) {
        /* with a chip: vault.key carries the chip's own seal ("chipmac"). Missing is only fine
           for a vault.key from before the chip had its secret (no chip slot yet) */
        v_file_bad = 1;                        /* written elsewhere: never opened, not even by owners */
        nls_lock("the vault file (/system/vault.key) was not made on this device");
    } else if (!nls_locked()) {
        u8 key[32], c[16];
        in_file = have_setup;
        if (v_bound()) have_setup = 0;          /* armed: only the chip or the owners, never a key on the stick */
        if (v_has_chip_slot && chip_have && chip_slot_open(key)) {
            v_make_check(key, c);
            if (!crypto_verify16(c, v_check)) { memcpy(vk, key, 32); vk_open = 1; v_slot_opens = 1; }
        }
        if (!vk_open && have_setup) {
            v_make_check(setup_key, c);
            if (!crypto_verify16(c, v_check)) { memcpy(vk, setup_key, 32); vk_open = 1; v_has_setup = 1; }
        }
        crypto_wipe(key, 32);
    }
    crypto_wipe(setup_key, 32);
    if (vk_open && v_has_mac) {                 /* the owners and the required files: as the data key made them? */
        u8 m[32];
        v_mac_make(m, vk);
        if (crypto_verify32(m, v_mac)) format(v_tampered, sizeof(v_tampered), "the vault file was changed on the stick (owners or required files)");
    } else if (vk_open && !first && (CFG_ARMED || v_nneed || v_nowners)) {
        /* no seal on a vault.key that lists owners or required files, or on a finished device:
           removed on purpose (an older vault.key without any of these gets one now) */
        format(v_tampered, sizeof(v_tampered), "the vault file lost its seal (mac) on the stick");
    }
    v_chip_new = !first && chip_have && !v_has_chip_slot && !v_has_chipmac && !v_bound();   /* (else v_file_bad) */
    v_walk_open(node_root(), first);
    for (int i = 0; vk_open && !v_tampered[0] && i < v_nneed; i++)
        if (!v_need_soft[i] && !v_have(v_need[i])) format(v_tampered, sizeof(v_tampered), "a required file is missing or not genuine: %s", v_need[i]);
    if (vk_open && !v_tampered[0] && integrity_release()) {
        u64 r = integrity_release();
        if (r < v_release)
            format(v_tampered, sizeof(v_tampered), "an older system version was put on the stick (%lu.%lu.%lu.%lu, it ran %lu.%lu.%lu.%lu)",
                   r >> 48, (r >> 32) & 0xFFFF, (r >> 16) & 0xFFFF, r & 0xFFFF,
                   v_release >> 48, (v_release >> 32) & 0xFFFF, (v_release >> 16) & 0xFFFF, v_release & 0xFFFF);
        else if (r > v_release) { v_release = r; v_save(); }    /* an update: from now on at least this one */
    }
    if (v_tampered[0]) nls_lock(v_tampered);
    else if (vk_open) {                         /* from now on these must stay (deleting them = starting over) */
        if (node_find("/system/control/counters")) vault_require("/system/control/counters");
        if (node_find("/system/control/silence")) vault_require("/system/control/silence");
        if (node_find("/system/control/device.key")) vault_require("/system/control/device.key");
    }
    if (vk_open && nls_locked()) vault_seal();
    if (vk_open && !v_tampered[0] && CFG_ARMED && CFG_CHIP_COUNTER && chip_have && chip_count == 0) {
        /* armed, the chip burned after the first start (sudo arm chip): bind it now */
        if (arch_chip_count_add() == 0) {
            chip_read();
            chip_slot_make();
            v_save();
            if (fat_on) fat_flush();             /* at once: the chip cannot go back, so the stick must follow */
            klog("Vault: this chip now belongs to this stick (lockdown count %d)", chip_count);
        } else klog("Vault: the chip's lockdown count could not be started -- older copies of the stick may still open");
    }
    if (vk_open && CFG_ARMED && chip_count >= ARCH_CHIP_COUNT_MAX && v_has_chip_slot) {
        /* every lockdown bit used: the chip no longer opens it by itself -- only the owners */
        v_has_chip_slot = 0;
        v_save();
        klog("Vault: the chip's lockdown count is full -- from now on the owners open it at every start");
    }
    if (vk_open) {
        if (chip_have && !v_has_chip_slot && !(CFG_ARMED && chip_count >= ARCH_CHIP_COUNT_MAX)) { chip_slot_make(); v_save(); }
        if (in_file && v_has_chip_slot && v_slot_opens) {        /* the plain setup key goes (v_save leaves it out) */
            v_save();
            klog("Vault: the chip opens it now -- the setup key is deleted");
        }
        klog("Vault: open (%s)%s", v_has_chip_slot && chip_have ? "chip" : "setup key -- NOT protected: add owners or use a chip",
             v_outside_files ? " -- some outside files ignored" : "");
    } else {
        klog("Vault: SEALED -- %d files stay encrypted until %d of %d owners unlock", v_sealed_files, v_needs, v_nowners);
        if (v_nowners && (v_has_chip_slot || have_setup)) { v_has_chip_slot = 0; v_has_setup = 0; v_save(); }   /* a lockdown: never again by itself */
        nls_lock("the storage is sealed: the owners must unlock it");
    }
}

/* a lockdown: encrypt what is in memory, wipe the key, forget the chip slot.
   (What was not saved yet is saved later as it is now: encrypted.) */
void vault_seal(void) {
    u64 f;
    if (!vault_on() || !vk_open) return;
    if (!v_nowners) {                                /* nobody could open it again: keep it as it is */
        klog("Vault: lockdown, but there are no owners -- the data stays readable for the device (add owners!)");
        return;
    }
    f = irq_save();
    v_sealed_files = 0;
    v_walk_seal(node_root());
    v_has_chip_slot = 0;
    v_has_setup = 0;
    v_save();
    irq_restore(f);
    crypto_wipe(vk, 32);
    vk_open = 0;
    v_ngiven = 0;
    klog("Vault: sealed -- %d files encrypted in memory, the key is gone; %d of %d owners must unlock", v_sealed_files, v_needs, v_nowners);
}

/* the owners' parts brought together: 0 = open (or was open), else -C_EACCES */
int vault_unseal(void) {
    u8 parts[VAULT_MAX_OWNERS][33], key[32], c[16];
    if (!vault_on() || vk_open) return 0;
    if (v_file_bad) { klog("Vault: not unsealed -- the vault file was not made on this device"); return -C_EACCES; }
    if (v_ngiven < v_needs) return -C_EACCES;
    for (int i = 0; i < v_needs; i++) memcpy(parts[i], v_given[i].part, 33);
    shamir_join(parts, v_needs, key);
    crypto_wipe(parts, sizeof(parts));
    v_make_check(key, c);
    if (crypto_verify16(c, v_check)) { crypto_wipe(key, 32); klog("Vault: the parts do not give the right key"); return -C_EACCES; }
    memcpy(vk, key, 32);
    crypto_wipe(key, 32);
    vk_open = 1;
    v_ngiven = 0;
    crypto_wipe(v_given, sizeof(v_given));
    v_sealed_files = 0;
    v_tampered[0] = 0;
    if (v_has_mac) {
        u8 m[32];
        v_mac_make(m, vk);
        if (crypto_verify32(m, v_mac)) format(v_tampered, sizeof(v_tampered), "the vault file was changed (owners or required files)");
    } else format(v_tampered, sizeof(v_tampered), "the vault file lost its seal (mac)");   /* there are owners: it had one */
    if (!v_tampered[0]) v_walk_open(node_root(), -1);
    /* a required file missing or damaged (a power cut, a broken card): the owners decide --
       their parts are the highest proof there is. The file is dropped and the log says so;
       it is made again. vault.key remembers it as "lost": lost accounts only the owners make
       again, over the control line (users.c, S1 in SECURITY.md). */
    for (int i = 0; !v_tampered[0] && i < v_nneed; i++)
        if (!v_need_soft[i] && !v_have(v_need[i])) {
            klog("Vault: the owners open it although %s is missing or damaged -- it starts empty", v_need[i]);
            if (v_nlost < 4) format(v_lost[v_nlost++], 48, "%s", v_need[i]);   /* remembered: see vault_lost */
            v_need_remove(i--);
        }
    if (v_tampered[0]) {                     /* the parts fit this vault.key, but the data is not its data */
        klog("Vault: NOT unsealed -- %s", v_tampered);
        { u64 f = irq_save(); v_walk_seal(node_root()); irq_restore(f); }
        crypto_wipe(vk, 32);
        vk_open = 0;
        return -C_EACCES;
    }
    if (chip_have && integrity_chip_policy()) chip_slot_make();
    v_save();
    klog("Vault: open again -- %d owners brought their parts", v_needs);
    prefs_load();                                    /* the settings and accounts were sealed */
    users_init();
    return 0;
}

/* a file that must be there from now on (users.c, prefs.c) */
void vault_require(const char *path) {
    if (!vault_on() || !vk_open || strlen(path) >= 48) return;
    for (int i = 0; i < v_nneed; i++) if (same_name(v_need[i], path)) return;
    if (v_need_add(path, 0, 0) >= 0) v_save();
}
/* a file or folder is deleted (fat.c): a list of SSH keys in it counts on, so its last copy does not open either */
void vault_deleted(const char *path) {
    int l = (int)strlen(path), any = 0;
    char p[256];
    if (!vault_on() || !vk_open || l >= VAULT_NEED_PATH) return;
    format(p, sizeof(p), "%s", path);
    v_lower_path(p);
    for (int i = 0; i < v_nneed; i++)
        if (v_need_soft[i] && !memcmp(v_need[i], p, (u64)l) && (!v_need[i][l] || v_need[i][l] == '/')) {
            v_need_gen[i] += 2;         /* (one further still opens: v_decrypt_node) */
            any = 1;
        }
    if (any) v_save();
}
void vault_forget_required(void) {          /* a reset: the files go on purpose (reset.c) */
    if (!vault_on() || !vk_open) return;
    for (int i = v_nneed - 1; i >= 0; i--) if (!v_need_soft[i]) v_need_remove(i);
    v_save();
}
/* A required file the owners let go (it was missing when they opened the vault). For the
   accounts this means: nobody at the device may make the first account again -- only the
   owners, over the control line (users.c). Kept in vault.key, under its seal. */
int vault_lost(const char *path) {
    for (int i = 0; i < v_nlost; i++) if (same_name(v_lost[i], path)) return 1;
    return 0;
}
void vault_lost_done(const char *path) {
    for (int i = 0; i < v_nlost; i++)
        if (same_name(v_lost[i], path)) {
            for (int j = i; j + 1 < v_nlost; j++) memcpy(v_lost[j], v_lost[j + 1], 48);
            v_nlost--;
            if (vk_open) v_save();
            return;
        }
}
int vault_requires(const char *path) {
    for (int i = 0; i < v_nneed; i++) if (!v_need_soft[i] && same_name(v_need[i], path)) return 1;
    return 0;
}
/* a lockdown on an armed device: one more bit in the chip, so no older copy of the stick
   opens by itself again (nls.c, before vault_seal) */
void vault_lockdown_count(void) {
    /* only a lockdown that really closes something counts (the vault open, owners there to open
       it again) -- else restarting with a stick that has no lockdown note would use up the bits,
       or the chip key would change with nobody able to open the data afterwards */
    if (!CFG_ARMED || !v_bound() || !vk_open || !v_nowners) return;
    if (arch_chip_count_add() == 0) { chip_read(); klog("Vault: lockdown counted in the chip (%d)", chip_count); }
    else klog("Vault: the chip's lockdown count could not grow (full or broken) -- older copies of the stick may still open");
}

/* --- for ctld (SYS_VAULT) ------------------------------------------------------------------ */
/* the owners and how many must agree: new parts for all (only while open) */
int vault_set_owners(int needs, int n, const CVaultOwner *list) {
    u8 parts[VAULT_MAX_OWNERS][33];
    int same = needs == v_needs && n == v_nowners;
    if (!vault_on()) return 0;
    if (!vk_open) return -C_EACCES;
    if (n < 0 || n > VAULT_MAX_OWNERS || needs < 1 || (n && needs > n)) return -C_EINVAL;
    for (int i = 0; same && i < n; i++) same = !strcmp(v_owners[i].name, list[i].name) && !memcmp(v_owners[i].x, list[i].x, 32);
    if (same) return 0;
    v_needs = n ? needs : 1;
    v_nowners = n;
    if (n) {
        shamir_split(vk, needs, n, parts);
        for (int i = 0; i < n; i++) {
            format(v_owners[i].name, 33, "%s", list[i].name);
            memcpy(v_owners[i].x, list[i].x, 32);
            seal_part(list[i].x, parts[i], v_owners[i].blob);
            crypto_blake2b_keyed(v_owners[i].part_hash, 16, (const u8 *)"colibri-vault-part", 18, parts[i], 33);
        }
        crypto_wipe(parts, sizeof(parts));
    }
    v_has_setup = !n && !v_has_chip_slot;
    v_save();
    klog("Vault: the key is split for %d owners, %d must agree%s", n, v_needs, v_has_setup ? " -- still NOT protected" : "");
    return 0;
}
/* an owner's locked part (only they can open it) */
int vault_get_part(const char *name, u8 out[VAULT_BLOB]) {
    for (int i = 0; i < v_nowners; i++) if (!strcmp(v_owners[i].name, name)) { memcpy(out, v_owners[i].blob, VAULT_BLOB); return VAULT_BLOB; }
    return -C_ENOENT;
}
/* an owner's opened part, sent back: kept until enough are there */
int vault_give_part(const char *name, const u8 part[33]) {
    u8 h[16];
    int o;
    for (o = 0; o < v_nowners && strcmp(v_owners[o].name, name); o++) ;
    if (o == v_nowners) return -C_ENOENT;
    crypto_blake2b_keyed(h, 16, (const u8 *)"colibri-vault-part", 18, part, 33);
    if (crypto_verify16(h, v_owners[o].part_hash)) return -C_EINVAL;      /* not this owner's part */
    for (int i = 0; i < v_ngiven; i++) if (v_given[i].owner == o) return 0;
    if (v_ngiven < VAULT_MAX_OWNERS) { memcpy(v_given[v_ngiven].part, part, 33); v_given[v_ngiven].owner = o; v_ngiven++; }
    return 0;
}
void vault_forget_parts(void) { v_ngiven = 0; crypto_wipe(v_given, sizeof(v_given)); }

void vault_status(CVaultStatus *s) {
    memset(s, 0, sizeof(*s));
    s->on = vault_on();
    s->open = vk_open;
    s->chip = chip_have;
    s->chip_slot = v_has_chip_slot;
    s->setup = v_has_setup;
    s->needs = v_needs;
    s->owners = v_nowners;
    s->given = v_ngiven;
    s->sealed_files = v_sealed_files;
    s->outside_files = v_outside_files;
}
