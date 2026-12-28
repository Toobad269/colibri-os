/* NLS -- "Never Leave the System": the lockdown.

   When something is wrong (an owner says so from afar, someone with sudo says so,
   the kernel's own code changed in memory, a service sees an attack), the device
   locks down:
     - every program ends, nobody is signed in, nothing new can start
       (not even with sudo, not from the emergency console),
     - only the kernel and its services keep running: the network (netd) and the
       control line (ctld), so the owners still get reports and can unlock,
     - the screen says so, the lock is saved on the stick: a restart does not
       end it.
   Unlocking: only the control service, after enough owners signed an answer to
   this lock's own random question (the "challenge") and a waiting time passed in
   which every owner could object (see bin/ctld.c).

   /system/nls.state is the kernel's alone (no program can read or write it). */
#include "kernel.h"

#define NLS_FILE "/system/nls.state"
#define NLS_MAGIC 0x31534C4Eu                  /* "NLS1" */

typedef struct {
    u32 magic, locked;
    u64 since;                                  /* unix seconds */
    u64 count;                                  /* how many lockdowns so far */
    char reason[96];
    u8 challenge[32];
} NlsState;

static NlsState nls;

u64 clock_unix(void) {
    Time t;
    int y, m, day;
    clock_read(&t);
    y = t.year; m = t.month; day = t.day;
    if (m <= 2) { y--; m += 12; }
    return ((u64)(365 * y + y / 4 - y / 100 + y / 400 + (153 * (m - 3) + 2) / 5 + day - 719469)) * 86400 +
           (u64)(t.hour * 3600 + t.minute * 60 + t.second);
}

static void nls_save(void) {
    Node *n = node_find(NLS_FILE);
    if (!n) n = node_create(NLS_FILE, 0);
    if (!n) { klog("NLS: cannot save the state"); return; }
    node_truncate(n, 0);
    node_write(n, 0, (const u8 *)&nls, sizeof(nls));
    files_changed(n);
    if (fat_on) fat_flush();                    /* on the stick at once */
}

int nls_locked(void) { return nls.locked == 1; }
const char *nls_reason(void) { return nls.reason; }

void nls_status(CNlsStatus *s) {
    memset(s, 0, sizeof(*s));
    s->locked = nls_locked();
    s->since = nls.since;
    s->count = nls.count;
    memcpy(s->reason, nls.reason, sizeof(s->reason));
    memcpy(s->challenge, nls.challenge, 32);
}

void nls_new_challenge(void) {
    random_bytes(nls.challenge, 32);
    nls_save();
}

void nls_lock(const char *reason) {
    if (nls_locked()) return;
    nls.magic = NLS_MAGIC;
    nls.locked = 1;
    nls.since = clock_unix();
    nls.count++;
    format(nls.reason, sizeof(nls.reason), "%s", reason && *reason ? reason : "no reason given");
    random_bytes(nls.challenge, 32);
    nls_save();
    klog("NLS: LOCKDOWN -- %s", nls.reason);
    process_kill_all_but_services();
    users_sign_out();
    vault_lockdown_count();                     /* armed: the chip moves on, old copies of the stick stay shut */
    vault_seal();                               /* the data: encrypted, the key gone */
    console_nls_changed();
}

void nls_unlock(void) {
    if (!nls_locked()) return;
    nls.locked = 0;
    random_bytes(nls.challenge, 32);            /* the old answers are worth nothing now */
    nls_save();
    klog("NLS: unlocked by the owners");
    console_nls_changed();
}

/* --- the kernel's own code must not change --------------------------------------
   The code part (.text) of the kernel is hashed at the start and checked every
   10 seconds. If it changed, something wrote into the kernel: lockdown. */
static const u8 *nls_text;
static u64 nls_text_len;
static u8 nls_text_hash[32];
static int nls_text_test;                       /* sudo nls test-tamper */

static void nls_text_hash_now(u8 out[32]) {
    crypto_blake2b(out, 32, nls_text, nls_text_len);
}

static void nls_text_find(void) { nls_text = arch_kernel_code(&nls_text_len); }

void nls_init(void) {
    Node *n = node_find(NLS_FILE);
    if (n && n->size == sizeof(NlsState) && ((NlsState *)n->data)->magic == NLS_MAGIC) {
        memcpy(&nls, n->data, sizeof(nls));
        if (nls_locked()) klog("NLS: still in lockdown since the last start -- %s", nls.reason);
    } else {
        memset(&nls, 0, sizeof(nls));
        nls.magic = NLS_MAGIC;
        random_bytes(nls.challenge, 32);
    }
    nls_text_find();
    if (nls_text && nls_text_len) {
        nls_text_hash_now(nls_text_hash);
        klog("NLS: watching the kernel's code (%d KB)", (int)(nls_text_len / 1024));
    } else klog("NLS: kernel code not found -- the code check is off");
}

void nls_test_tamper(void) { nls_text_test = 1; }

/* from the kernel loop */
void nls_service(void) {
    static u64 next;
    u8 h[32];
    if (ticks < next || !nls_text) return;
    next = ticks + CFG_NLS_CHECK_SECONDS * 1000;         /* config/colibri.conf */
    nls_text_hash_now(h);
    if (nls_text_test) h[0] ^= 1;
    if (crypto_verify32(h, nls_text_hash)) {
        nls_lock(nls_text_test ? "TEST (sudo nls test-tamper): the kernel's code changed in memory"
                               : "the kernel's code changed in memory");
        nls_text_test = 0;
        memcpy(nls_text_hash, h, 32);          /* one alarm, not one every 10 s */
    }
}
