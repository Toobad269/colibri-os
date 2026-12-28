/* Colibri Lite -- the control channel: what goes over the line.

   Shared by ctld (the device) and ctl (the operator, on Colibri Lite or on a
   Mac/Linux computer). Plain C plus Monocypher, nothing else.

   Keys
     Every owner has an Ed25519 key (signs commands) and an X25519 key
     (reports to them are encrypted for it). The device has the same pair.
     Public keys travel as base64 text lines:
         owner  NAME <ed25519> <x25519>
         device NAME <ed25519> <x25519>

   A command (operator -> device), one UDP packet:
       "CCQ1" | eph(32) | nonce(24) | mac(16) | sealed(inner)
       key   = BLAKE2b-256(X25519(eph, device) | eph | device_x)
       inner = device_fp(8) counter(8) flags(1) name_len(1) name cmd_len(2) cmd sig(64)
       sig   = Ed25519 of the owner over "CCQ1" | inner-without-sig
     -> only the device can open it (X25519), only the owner can have made it
        (Ed25519), it is for this one device (device_fp) and it counts only
        once: the counter must be higher than the last one of that owner.

   The answer (device -> operator), one packet per part:
       "CCA1" | nonce(24) | mac(16) | sealed(counter(8) part(1) parts(1) code(4) len(2) text sig(64))
       sealed with the same key; sig = Ed25519 of the device.

   A report (device -> owner, regularly):
       "CCR1" | eph(32) | nonce(24) | mac(16) | sealed(device_fp(8) seq(8) len(2) text sig(64))
       key = BLAKE2b-256(X25519(eph, owner_x) | eph | owner_x)

   Anything that does not open or does not check out gets no answer at all. */
#pragma once
#include "b64.h"
#include <stdint.h>
#include <string.h>
#include <monocypher.h>
#include <monocypher-ed25519.h>

#define CTL_PORT      4455
#define CTL_MAX_CMD   1024
#define CTL_PART      1100          /* answer text per packet */
#define CTL_PACKET    1472

enum { CTL_RUN = 0, CTL_RESEND = 1 };
#define CTL_CODE_OLD     (-1001)    /* the counter was not higher than the last one */
#define CTL_CODE_FAILED  (-1002)    /* the command could not be started */
#define CTL_CODE_TIMEOUT (-1003)    /* still running after the time limit: ended */
#define CTL_CODE_LOCKED  (-1004)    /* the device is in lockdown: only lockdown commands work */

typedef struct { uint8_t ed[32], x[32]; } CtlPublic;
typedef struct { uint8_t ed_secret[64], x_secret[32]; CtlPublic pub; } CtlSecret;

static void ctl_put64(uint8_t *p, uint64_t v) { for (int i = 0; i < 8; i++) p[i] = (uint8_t)(v >> (8 * i)); }
static uint64_t ctl_get64(const uint8_t *p) { uint64_t v = 0; for (int i = 7; i >= 0; i--) v = v << 8 | p[i]; return v; }
static void ctl_put32(uint8_t *p, uint32_t v) { for (int i = 0; i < 4; i++) p[i] = (uint8_t)(v >> (8 * i)); }
static uint32_t ctl_get32(const uint8_t *p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }
static void ctl_put16(uint8_t *p, int v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }
static int ctl_get16(const uint8_t *p) { return p[0] | p[1] << 8; }

/* --- base64 (bin/b64.h) ----------------------------------------------------- */
static void ctl_b64_encode(const uint8_t *in, int n, char *out) { b64_encode(in, n, out); }
static int ctl_b64_decode(const char *in, uint8_t *out, int n) { return b64_decode(in, out, n) == n; }   /* exactly n bytes */

/* "NAME <ed> <x>" after the first word ("owner"/"device") */
static int ctl_parse_public(const char *ed64, const char *x64, CtlPublic *p) {
    return ctl_b64_decode(ed64, p->ed, 32) && ctl_b64_decode(x64, p->x, 32);
}
static void ctl_public_line(const char *what, const char *name, const CtlPublic *p, char *out, int max) {
    char a[48], b[48];
    ctl_b64_encode(p->ed, 32, a); ctl_b64_encode(p->x, 32, b);
    snprintf(out, (size_t)max, "%s %s %s %s", what, name, a, b);
}
/* 8 bytes that name a key (for humans: compare these) */
static void ctl_fingerprint(const CtlPublic *p, uint8_t fp[8]) { crypto_blake2b(fp, 8, p->ed, 32); }
static void ctl_fingerprint_text(const CtlPublic *p, char *out) {
    uint8_t fp[8];
    static const char hx[] = "0123456789abcdef";
    ctl_fingerprint(p, fp);
    for (int i = 0, o = 0; i < 8; i++) {
        out[o++] = hx[fp[i] >> 4]; out[o++] = hx[fp[i] & 15];
        if (i == 1 || i == 3 || i == 5) out[o++] = '-';
        out[o] = 0;
    }
}

/* a new key from 64 random bytes (wiped afterwards) */
static void ctl_make_secret(CtlSecret *s, uint8_t random[64]) {
    crypto_ed25519_key_pair(s->ed_secret, s->pub.ed, random);
    memcpy(s->x_secret, random + 32, 32);
    crypto_x25519_public_key(s->pub.x, s->x_secret);
    crypto_wipe(random, 64);
}

static void ctl_session_key(uint8_t key[32], const uint8_t my_x_secret[32], const uint8_t their_x[32],
                            const uint8_t eph_pub[32], const uint8_t receiver_x[32]) {
    uint8_t shared[32];
    crypto_blake2b_ctx c;
    crypto_x25519(shared, my_x_secret, their_x);
    crypto_blake2b_init(&c, 32);
    crypto_blake2b_update(&c, shared, 32);
    crypto_blake2b_update(&c, eph_pub, 32);
    crypto_blake2b_update(&c, receiver_x, 32);
    crypto_blake2b_final(&c, key);
    crypto_wipe(shared, 32);
}

/* --- a command ------------------------------------------------------------------ */
/* operator: build it. random: 32 + 24 fresh random bytes. Returns the length, 0 = too long */
static int ctl_command_make(uint8_t *pkt, uint8_t key[32], const CtlSecret *owner, const char *name,
                            const CtlPublic *device, uint64_t counter, int flags, const char *cmd, uint8_t random[56]) {
    uint8_t inner[CTL_PACKET], eph_secret[32];
    int nl = (int)strlen(name), cl = (int)strlen(cmd), n = 0;
    if (nl > 32 || cl > CTL_MAX_CMD || 76 + 8 + 8 + 1 + 1 + nl + 2 + cl + 64 > CTL_PACKET) return 0;
    ctl_fingerprint(device, inner); n = 8;
    ctl_put64(inner + n, counter); n += 8;
    inner[n++] = (uint8_t)flags;
    inner[n++] = (uint8_t)nl; memcpy(inner + n, name, nl); n += nl;
    ctl_put16(inner + n, cl); n += 2; memcpy(inner + n, cmd, cl); n += cl;
    {   /* sign "CCQ1" | inner */
        uint8_t msg[CTL_PACKET + 4];
        memcpy(msg, "CCQ1", 4); memcpy(msg + 4, inner, n);
        crypto_ed25519_sign(inner + n, owner->ed_secret, msg, (size_t)n + 4);
        n += 64;
    }
    memcpy(eph_secret, random, 32);
    memcpy(pkt, "CCQ1", 4);
    crypto_x25519_public_key(pkt + 4, eph_secret);
    memcpy(pkt + 36, random + 32, 24);
    ctl_session_key(key, eph_secret, device->x, pkt + 4, device->x);
    crypto_aead_lock(pkt + 76, pkt + 60, key, pkt + 36, pkt, 60, inner, (size_t)n);
    crypto_wipe(eph_secret, 32); crypto_wipe(random, 56);
    return 76 + n;
}

typedef struct {
    uint64_t counter;
    int flags;
    char name[33];
    char cmd[CTL_MAX_CMD + 1];
    uint8_t signed_part[CTL_PACKET + 4];    /* "CCQ1" | inner without sig: what the owner signed */
    int signed_len;
    uint8_t sig[64];
} CtlCommand;

/* device: open it. 1 = opened and well formed (the signature is checked by the caller,
   who looks the owner up by name); 0 = not for us / broken */
static int ctl_command_open(const uint8_t *pkt, int len, const CtlSecret *dev, uint8_t key[32], CtlCommand *c) {
    uint8_t inner[CTL_PACKET], fp[8];
    int n = len - 76, p = 0, nl, cl;
    if (len < 76 + 8 + 8 + 1 + 1 + 2 + 64 || len > CTL_PACKET || memcmp(pkt, "CCQ1", 4)) return 0;
    ctl_session_key(key, dev->x_secret, pkt + 4, pkt + 4, dev->pub.x);
    if (crypto_aead_unlock(inner, pkt + 60, key, pkt + 36, pkt, 60, pkt + 76, (size_t)n)) return 0;
    ctl_fingerprint(&dev->pub, fp);
    if (memcmp(inner, fp, 8)) return 0;                     /* meant for another device */
    p = 8;
    c->counter = ctl_get64(inner + p); p += 8;
    c->flags = inner[p++];
    nl = inner[p++];
    if (nl > 32 || p + nl + 2 > n - 64) return 0;
    memcpy(c->name, inner + p, nl); c->name[nl] = 0; p += nl;
    cl = ctl_get16(inner + p); p += 2;
    if (cl > CTL_MAX_CMD || p + cl != n - 64) return 0;
    memcpy(c->cmd, inner + p, cl); c->cmd[cl] = 0; p += cl;
    memcpy(c->sig, inner + p, 64);
    memcpy(c->signed_part, "CCQ1", 4); memcpy(c->signed_part + 4, inner, p);
    c->signed_len = p + 4;
    crypto_wipe(inner, sizeof(inner));
    return 1;
}

/* --- an answer part ------------------------------------------------------------- */
static int ctl_answer_make(uint8_t *pkt, const uint8_t key[32], const CtlSecret *dev, uint64_t counter,
                           int part, int parts, int code, const char *text, int tl, const uint8_t nonce[24]) {
    uint8_t inner[CTL_PACKET + 4];
    int n = 4;
    if (tl > CTL_PART) tl = CTL_PART;
    memcpy(inner, "CCA1", 4);
    ctl_put64(inner + n, counter); n += 8;
    inner[n++] = (uint8_t)part; inner[n++] = (uint8_t)parts;
    ctl_put32(inner + n, (uint32_t)code); n += 4;
    ctl_put16(inner + n, tl); n += 2;
    memcpy(inner + n, text, tl); n += tl;
    crypto_ed25519_sign(inner + n, dev->ed_secret, inner, (size_t)n);
    n += 64;
    memcpy(pkt, "CCA1", 4);
    memcpy(pkt + 4, nonce, 24);
    crypto_aead_lock(pkt + 44, pkt + 28, key, pkt + 4, pkt, 28, inner + 4, (size_t)(n - 4));
    return 44 + n - 4;
}
/* the vault (kernel/vault.c): an owner's key part, locked for their X25519 key: e_pub | mac | part */
static int ctl_open_part(const CtlSecret *me, const uint8_t blob[81], uint8_t part[33]) {
    uint8_t shared[32], key[32], nonce[24] = {0};
    crypto_blake2b_ctx c;
    int ok;
    crypto_x25519(shared, me->x_secret, blob);
    crypto_blake2b_init(&c, 32);
    crypto_blake2b_update(&c, (const uint8_t *)"colibri-vault-part-1", 20);
    crypto_blake2b_update(&c, shared, 32);
    crypto_blake2b_update(&c, blob, 32);
    crypto_blake2b_update(&c, me->pub.x, 32);
    crypto_blake2b_final(&c, key);
    ok = crypto_aead_unlock(part, blob + 32, key, nonce, 0, 0, blob + 48, 33) == 0;
    crypto_wipe(shared, 32); crypto_wipe(key, 32);
    return ok;
}

typedef struct { uint64_t counter; int part, parts, code, len; char text[CTL_PART + 1]; } CtlAnswer;
/* 1 = genuine answer from the device */
static int ctl_answer_open(const uint8_t *pkt, int len, const uint8_t key[32], const CtlPublic *dev, CtlAnswer *a) {
    uint8_t inner[CTL_PACKET + 4];
    int n = len - 44, p = 4;
    if (len < 44 + 16 + 64 || len > CTL_PACKET || memcmp(pkt, "CCA1", 4)) return 0;
    memcpy(inner, "CCA1", 4);
    if (crypto_aead_unlock(inner + 4, pkt + 28, key, pkt + 4, pkt, 28, pkt + 44, (size_t)n)) return 0;
    n += 4;
    a->counter = ctl_get64(inner + p); p += 8;
    a->part = inner[p++]; a->parts = inner[p++];
    a->code = (int)ctl_get32(inner + p); p += 4;
    a->len = ctl_get16(inner + p); p += 2;
    if (a->len > CTL_PART || p + a->len + 64 != n) return 0;
    if (crypto_ed25519_check(inner + p + a->len, dev->ed, inner, (size_t)(p + a->len))) return 0;
    memcpy(a->text, inner + p, a->len); a->text[a->len] = 0;
    return 1;
}

/* --- a report ------------------------------------------------------------------- */
static int ctl_report_make(uint8_t *pkt, const CtlSecret *dev, const CtlPublic *owner, uint64_t seq,
                           const char *text, uint8_t random[56]) {
    uint8_t inner[CTL_PACKET + 4], eph[32], key[32], fp[8];
    int tl = (int)strlen(text), n = 4;
    if (tl > CTL_PART) tl = CTL_PART;
    memcpy(inner, "CCR1", 4);
    ctl_fingerprint(&dev->pub, fp);
    memcpy(inner + n, fp, 8); n += 8;
    ctl_put64(inner + n, seq); n += 8;
    ctl_put16(inner + n, tl); n += 2;
    memcpy(inner + n, text, tl); n += tl;
    crypto_ed25519_sign(inner + n, dev->ed_secret, inner, (size_t)n);
    n += 64;
    memcpy(eph, random, 32);
    memcpy(pkt, "CCR1", 4);
    crypto_x25519_public_key(pkt + 4, eph);
    memcpy(pkt + 36, random + 32, 24);
    ctl_session_key(key, eph, owner->x, pkt + 4, owner->x);
    crypto_aead_lock(pkt + 76, pkt + 60, key, pkt + 36, pkt, 60, inner + 4, (size_t)(n - 4));
    crypto_wipe(eph, 32); crypto_wipe(key, 32); crypto_wipe(random, 56);
    return 76 + n - 4;
}
/* owner: 1 = genuine report from dev */
static int ctl_report_open(const uint8_t *pkt, int len, const CtlSecret *owner, const CtlPublic *dev, uint64_t *seq, char *text) {
    uint8_t inner[CTL_PACKET + 4], key[32], fp[8];
    int n = len - 76, p = 4, tl;
    if (len < 76 + 8 + 8 + 2 + 64 || len > CTL_PACKET || memcmp(pkt, "CCR1", 4)) return 0;
    ctl_session_key(key, owner->x_secret, pkt + 4, pkt + 4, owner->pub.x);
    memcpy(inner, "CCR1", 4);
    if (crypto_aead_unlock(inner + 4, pkt + 60, key, pkt + 36, pkt, 60, pkt + 76, (size_t)n)) return 0;
    n += 4;
    ctl_fingerprint(dev, fp);
    if (memcmp(inner + p, fp, 8)) return 0;
    p += 8;
    *seq = ctl_get64(inner + p); p += 8;
    tl = ctl_get16(inner + p); p += 2;
    if (tl > CTL_PART || p + tl + 64 != n) return 0;
    if (crypto_ed25519_check(inner + p + tl, dev->ed, inner, (size_t)(p + tl))) return 0;
    memcpy(text, inner + p, tl); text[tl] = 0;
    return 1;
}

/* --- Commands by SMS ---------------------------------------------------------------
   An SMS is not secret (the operator can read it), but it must be genuine:
       C1 <96 letters: counter (8 bytes) + Ed25519 signature (64), base64> <command>
   The signature covers "CCS1" | device fingerprint | counter | command, so it works
   for this device only and only once (the same counters as the UDP commands).
   One SMS holds 160 letters: the command may be up to 59. */
#define CTL_SMS_CMD 59
static int ctl_sms_signed_part(uint8_t *m, const CtlPublic *dev, uint64_t counter, const char *cmd) {
    int n = (int)strlen(cmd);
    memcpy(m, "CCS1", 4);
    ctl_fingerprint(dev, m + 4);
    ctl_put64(m + 12, counter);
    memcpy(m + 20, cmd, (size_t)n);
    return 20 + n;
}
/* the text to send from any phone; 0 = the command is too long */
static int ctl_sms_make(char *out, const CtlSecret *owner, const CtlPublic *dev, uint64_t counter, const char *cmd) {
    uint8_t m[20 + CTL_SMS_CMD], raw[72];
    int n;
    if (strlen(cmd) > CTL_SMS_CMD) return 0;
    n = ctl_sms_signed_part(m, dev, counter, cmd);
    ctl_put64(raw, counter);
    crypto_ed25519_sign(raw + 8, owner->ed_secret, m, (size_t)n);
    memcpy(out, "C1 ", 3);
    ctl_b64_encode(raw, 72, out + 3);
    out[99] = ' ';
    strcpy(out + 100, cmd);
    return 1;
}
/* 1 = signed by this owner for this device; *counter and the command come out */
static int ctl_sms_check(const char *text, const CtlPublic *dev, const CtlPublic *owner, uint64_t *counter, char cmd[CTL_SMS_CMD + 1]) {
    uint8_t raw[72], m[20 + CTL_SMS_CMD];
    char b64[97];
    int n;
    while (*text == ' ' || *text == '\r' || *text == '\n') text++;
    if (strncmp(text, "C1 ", 3) || strlen(text) < 101 || text[99] != ' ') return 0;
    memcpy(b64, text + 3, 96); b64[96] = 0;
    if (!ctl_b64_decode(b64, raw, 72)) return 0;
    snprintf(cmd, CTL_SMS_CMD + 1, "%s", text + 100);
    cmd[strcspn(cmd, "\r\n")] = 0;
    *counter = ctl_get64(raw);
    n = ctl_sms_signed_part(m, dev, *counter, cmd);
    return crypto_ed25519_check(raw + 8, owner->ed, m, (size_t)n) == 0;
}
