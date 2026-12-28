/* Colibri Lite -- cryptography in the kernel.

   We do not write our own cryptography: it is the easiest place to make a
   system unsafe without noticing. Colibri Lite uses Monocypher (crypto/,
   version 4.0.3, BSD-2 or CC-0, audited by Cure53 in 2020): one small C
   file without any library underneath, the same code in the kernel and in
   the programs.

   What it gives us:
     XChaCha20-Poly1305   encryption with a check (storage, network)
     BLAKE2b              hashing
     Argon2i              turning a password into a key (slow on purpose)
     X25519               agreeing on a key over an open line (SSH)
     Ed25519              signatures (SSH keys, the owner's unlock message)

   Self-test at every start: known answers from the standards (RFC 7693,
   RFC 7748, RFC 8032) and an encryption round trip with a tampered copy.
   If one answer is wrong -- broken memory, a broken build, code changed
   underneath -- the kernel says so loudly and nothing that needs the
   cryptography may run (crypto_ok = 0). */
#include "kernel.h"
#include "../crypto/monocypher.c"
#undef FOR
#undef FOR_T
#undef COPY
#undef ZERO
#undef WIPE_CTX
#undef WIPE_BUFFER
#undef MIN
#undef MAX
#define hash_reduce ed25519_hash_reduce     /* both files have one: in one kernel file they need two names */
#include "../crypto/monocypher-ed25519.c"
#undef hash_reduce

int crypto_ok;

static int hex_val(char c) { return c <= '9' ? c - '0' : (c | 32) - 'a' + 10; }
static void from_hex(u8 *out, const char *hex, int n) {
    int i;
    for (i = 0; i < n; i++) out[i] = (u8)(hex_val(hex[2 * i]) << 4 | hex_val(hex[2 * i + 1]));
}
static int same(const u8 *a, const char *hex, int n) {
    u8 want[64];
    from_hex(want, hex, n);
    return memcmp(a, want, n) == 0;
}

/* -> how many tests failed (0 = all right) */
int crypto_selftest(void) {
    int bad = 0;
    u8 out[64], sk[64], pk[32], seed[32], key[32], nonce[24], mac[16], msg[40], ct[40], back[40];

    /* BLAKE2b-512 of "abc" (RFC 7693, appendix A) */
    crypto_blake2b(out, 64, (const u8 *)"abc", 3);
    if (!same(out, "ba80a53f981c4d0d6a2797b69f12f6e94c212f14685ac4b74b12bb6fdbffa2d1"
                   "7d87c5392aab792dc252d5de4533cc9518d38aa8dbf1925ab92386edd4009923", 64)) { bad++; klog("Crypto: BLAKE2b WRONG"); }

    /* X25519: Alice's public key (RFC 7748, 6.1) */
    from_hex(sk, "77076d0a7318a57d3c16c17251b26645df4c2f87ebc0992ab177fba51db92c2a", 32);
    crypto_x25519_public_key(pk, sk);
    if (!same(pk, "8520f0098930a754748b7ddcb43ef75a0dbf3a0d26381af4eba4a98eaa9b4e6a", 32)) { bad++; klog("Crypto: X25519 WRONG"); }

    /* Ed25519: test 1 of RFC 8032 (empty message) */
    from_hex(seed, "9d61b19deffd5a60ba844af492ec2cc44449c5697b326919703bac031cae7f60", 32);
    crypto_ed25519_key_pair(sk, pk, seed);
    if (!same(pk, "d75a980182b10ab7d54bfed3c964073a0ee172f3daa62325af021a68f707511a", 32)) { bad++; klog("Crypto: Ed25519 key WRONG"); }
    crypto_ed25519_sign(out, sk, 0, 0);
    if (!same(out, "e5564300c360ac729086e2cc806e828a84877f1eb8e5d974d873e06522490155"
                   "5fb8821590a33bacc61e39701cf9b46bd25bf5f0595bbe24655141438e7a100b", 64)) { bad++; klog("Crypto: Ed25519 signature WRONG"); }
    if (crypto_ed25519_check(out, pk, 0, 0) != 0) { bad++; klog("Crypto: Ed25519 check WRONG"); }
    out[0] ^= 1;
    if (crypto_ed25519_check(out, pk, 0, 0) == 0) { bad++; klog("Crypto: Ed25519 took a forged signature"); }

    /* XChaCha20-Poly1305: encrypt, decrypt, and a changed byte must be noticed */
    {
        int i;
        for (i = 0; i < 32; i++) key[i] = (u8)(i * 7 + 1);
        for (i = 0; i < 24; i++) nonce[i] = (u8)(i * 3 + 5);
        for (i = 0; i < 40; i++) msg[i] = (u8)("Colibri Lite keeps its secrets safe....."[i]);
        crypto_aead_lock(ct, mac, key, nonce, 0, 0, msg, 40);
        if (!memcmp(ct, msg, 40)) { bad++; klog("Crypto: encryption changed nothing"); }
        if (crypto_aead_unlock(back, mac, key, nonce, 0, 0, ct, 40) != 0 || memcmp(back, msg, 40)) { bad++; klog("Crypto: decryption WRONG"); }
        ct[17] ^= 0x20;
        if (crypto_aead_unlock(back, mac, key, nonce, 0, 0, ct, 40) == 0) { bad++; klog("Crypto: a changed message was NOT noticed"); }
    }
    crypto_wipe(sk, sizeof(sk));
    crypto_wipe(key, sizeof(key));
    crypto_wipe(seed, sizeof(seed));
    crypto_ok = bad == 0;
    klog("Crypto: self-test %s (Monocypher 4.0.3)", bad ? "FAILED" : "passed");
    return bad;
}

/* --- Random numbers ---------------------------------------------------------
   Keys, salts and nonces must be unguessable. Sources: the processor's own
   random generator (RDRAND, if it has one), the time-stamp counter at many
   moments (interrupts, key presses make it jitter) and the clock. All of it
   is stirred into a 64-byte pool with BLAKE2b; what comes out is BLAKE2b of
   the pool and a counter, and after every call the pool is replaced by a
   hash of itself (an old pool cannot be worked back from a new one). */
static u8 rnd_pool[64];
static u64 rnd_counter;
/* mix whatever is at hand into the pool (cheap: call it often) */
void random_stir(const void *extra, u64 n) {
    crypto_blake2b_ctx c;
    u64 v[6];
    Time t;
    v[0] = arch_cycles();
    v[1] = ticks;
    v[2] = v[3] = 0;
    if (arch_hw_random(&v[2])) arch_hw_random(&v[3]);
    rtc_read(&t);
    v[4] = (u64)time_seconds(&t);
    v[5] = arch_cycles();
    crypto_blake2b_init(&c, 64);
    crypto_blake2b_update(&c, rnd_pool, 64);
    crypto_blake2b_update(&c, (const u8 *)v, sizeof(v));
    if (extra && n) crypto_blake2b_update(&c, extra, n);
    crypto_blake2b_final(&c, rnd_pool);
    crypto_wipe(v, sizeof(v));
}

void random_bytes(void *out, u64 n) {
    u8 block[64], *o = out;
    random_stir(0, 0);
    while (n) {
        u64 take = n < 64 ? n : 64;
        rnd_counter++;
        crypto_blake2b_keyed(block, 64, rnd_pool, 64, (const u8 *)&rnd_counter, 8);
        memcpy(o, block, take);
        o += take;
        n -= take;
    }
    crypto_blake2b(rnd_pool, 64, rnd_pool, 64);       /* forward: the pool that made this is gone */
    crypto_wipe(block, sizeof(block));
}

/* --- Passwords ---------------------------------------------------------------
   A password is never stored, only its fingerprint: Argon2id with 16 MB of
   memory and 3 passes. Slow on purpose (a fraction of a second here, but a
   guesser with a graphics card gets few thousand tries per second instead of
   billions with a plain hash). 0 = done, -1 = no memory for it. */
#define PW_BLOCKS 16384                                /* x 1 KB = 16 MB */
int pw_argon2(const u8 salt[16], const char *pw, u8 out[32]) {
    crypto_argon2_config cfg = {CRYPTO_ARGON2_ID, PW_BLOCKS, 3, 1};
    crypto_argon2_inputs in;
    u64 pages = PW_BLOCKS * 1024 / PAGE_SIZE;
    u64 work = pages_alloc(pages);
    u64 n = strlen(pw);
    if (!work) { klog("Password: no 16 MB free for Argon2"); return -1; }
    if (n > 128) n = 128;
    in.pass = (const u8 *)pw;
    in.pass_size = (u32)n;
    in.salt = salt;
    in.salt_size = 16;
    crypto_argon2(out, 32, (void *)work, cfg, in, crypto_argon2_no_extras);
    memset((void *)work, 0, pages * PAGE_SIZE);
    pages_free(work, pages);
    return 0;
}
