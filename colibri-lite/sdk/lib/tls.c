/* Colibri Lite -- secure connections (TLS) on top of BearSSL. See sdk/include/tls.h. */
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <time.h>
#include <errno.h>
#include "colibri.h"
#include "tls.h"
#include "bearssl.h"

struct CTls {
    int h, timeout_ms, timed_out;
    br_ssl_client_context sc;
    br_x509_minimal_context xc;
    br_sslio_context io;
    char info[160];
    unsigned char buf[BR_SSL_BUFSIZE_BIDI];
};

/* --- the trusted authorities: read once per program ------------------------------- */
typedef struct { unsigned char *data; size_t len, cap; } Bytes;
static void bytes_add(void *ctx, const void *b, size_t n) {
    Bytes *v = ctx;
    if (v->len + n > v->cap) {
        size_t c = v->cap ? v->cap * 2 : 1024;
        unsigned char *d;
        while (c < v->len + n) c *= 2;
        if (!(d = realloc(v->data, c))) return;
        v->data = d; v->cap = c;
    }
    memcpy(v->data + v->len, b, n);
    v->len += n;
}
static void *dup_bytes(const void *p, size_t n) { void *d = malloc(n ? n : 1); if (d) memcpy(d, p, n); return d; }

/* one certificate (DER) into an anchor; 0 = ok */
static int make_anchor(br_x509_trust_anchor *ta, const unsigned char *der, size_t len) {
    br_x509_decoder_context dc;
    Bytes dn = {0, 0, 0};
    br_x509_pkey *pk;
    br_x509_decoder_init(&dc, bytes_add, &dn);
    br_x509_decoder_push(&dc, der, len);
    if (!(pk = br_x509_decoder_get_pkey(&dc))) { free(dn.data); return -1; }
    memset(ta, 0, sizeof(*ta));
    ta->dn.data = dn.data;
    ta->dn.len = dn.len;
    ta->flags = br_x509_decoder_isCA(&dc) ? BR_X509_TA_CA : 0;
    ta->pkey.key_type = pk->key_type;
    if (pk->key_type == BR_KEYTYPE_RSA) {
        ta->pkey.key.rsa.n = dup_bytes(pk->key.rsa.n, pk->key.rsa.nlen); ta->pkey.key.rsa.nlen = pk->key.rsa.nlen;
        ta->pkey.key.rsa.e = dup_bytes(pk->key.rsa.e, pk->key.rsa.elen); ta->pkey.key.rsa.elen = pk->key.rsa.elen;
    } else if (pk->key_type == BR_KEYTYPE_EC) {
        ta->pkey.key.ec.curve = pk->key.ec.curve;
        ta->pkey.key.ec.q = dup_bytes(pk->key.ec.q, pk->key.ec.qlen); ta->pkey.key.ec.qlen = pk->key.ec.qlen;
    } else { free(dn.data); return -1; }
    return 0;
}

/* all certificates in a PEM file -> anchors; how many (0 = none / no file) */
static int load_anchors(const char *file, br_x509_trust_anchor **out) {
    FILE *f = fopen(file, "r");
    br_pem_decoder_context pc;
    Bytes der = {0, 0, 0};
    br_x509_trust_anchor *list = 0;
    int n = 0, cap = 0, in_cert = 0;
    unsigned char chunk[2048];
    size_t got;
    *out = 0;
    if (!f) return 0;
    br_pem_decoder_init(&pc);
    while ((got = fread(chunk, 1, sizeof(chunk), f)) > 0) {
        size_t off = 0;
        while (off < got) {
            off += br_pem_decoder_push(&pc, chunk + off, got - off);
            switch (br_pem_decoder_event(&pc)) {
            case BR_PEM_BEGIN_OBJ:
                in_cert = !strcmp(br_pem_decoder_name(&pc), "CERTIFICATE") || !strcmp(br_pem_decoder_name(&pc), "X509 CERTIFICATE");
                der.len = 0;
                br_pem_decoder_setdest(&pc, in_cert ? bytes_add : 0, in_cert ? &der : 0);
                break;
            case BR_PEM_END_OBJ:
                if (in_cert && der.len) {
                    if (n == cap) {
                        br_x509_trust_anchor *l = realloc(list, sizeof(*l) * (cap = cap ? cap * 2 : 128));
                        if (!l) break;
                        list = l;
                    }
                    if (make_anchor(&list[n], der.data, der.len) == 0) n++;
                }
                in_cert = 0;
                break;
            case BR_PEM_ERROR:
                fclose(f); free(der.data);
                *out = list;
                return n;
            }
        }
    }
    fclose(f);
    free(der.data);
    *out = list;
    return n;
}

/* --- the line underneath: our TCP ---------------------------------------------------------- */
static int sock_read(void *ctx, unsigned char *buf, size_t len) {
    CTls *t = ctx;
    int r = c_tcp_recv(t->h, buf, (int)(len > 65536 ? 65536 : len), t->timeout_ms);
    if (r > 0) return r;
    if (r == 0) t->timed_out = 1;
    return -1;
}
static int sock_write(void *ctx, const unsigned char *buf, size_t len) {
    CTls *t = ctx;
    return c_tcp_send(t->h, buf, (int)len) < 0 ? -1 : (int)len;
}

static const char *error_text(int e, int timed_out) {
    static char other[64];
    if (timed_out) return "no answer in time";
    switch (e) {
    case BR_ERR_X509_EXPIRED: return "the certificate is expired or not valid yet (or this clock is wrong: sudo ntp set)";
    case BR_ERR_X509_NOT_TRUSTED: return "the certificate is not from a trusted authority";
    case BR_ERR_X509_BAD_SERVER_NAME: return "the certificate is for another name";
    case BR_ERR_X509_BAD_SIGNATURE: return "a signature in the certificate chain is wrong";
    case BR_ERR_X509_TIME_UNKNOWN: return "this clock is not set (sudo ntp set)";
    case BR_ERR_X509_WEAK_PUBLIC_KEY: return "the server's key is too weak";
    case BR_ERR_X509_NOT_CA: case BR_ERR_X509_FORBIDDEN_KEY_USAGE: return "the certificate chain is not right";
    case BR_ERR_BAD_VERSION: case BR_ERR_UNSUPPORTED_VERSION: return "the server does not speak TLS 1.2";
    case BR_ERR_BAD_CIPHER_SUITE: return "no common encryption with the server";
    case BR_ERR_IO: return "the connection broke";
    }
    if (e >= BR_ERR_RECV_FATAL_ALERT && e < BR_ERR_RECV_FATAL_ALERT + 256) {
        snprintf(other, sizeof(other), "the server refused (alert %d)", e - BR_ERR_RECV_FATAL_ALERT);
        return other;
    }
    snprintf(other, sizeof(other), "TLS error %d", e);
    return other;
}

static const char *suite_name(unsigned s) {
    static const struct { unsigned s; const char *n; } t[] = {
        {BR_TLS_ECDHE_ECDSA_WITH_CHACHA20_POLY1305_SHA256, "ECDHE-ECDSA, ChaCha20-Poly1305"},
        {BR_TLS_ECDHE_RSA_WITH_CHACHA20_POLY1305_SHA256, "ECDHE-RSA, ChaCha20-Poly1305"},
        {BR_TLS_ECDHE_ECDSA_WITH_AES_128_GCM_SHA256, "ECDHE-ECDSA, AES-128-GCM"},
        {BR_TLS_ECDHE_RSA_WITH_AES_128_GCM_SHA256, "ECDHE-RSA, AES-128-GCM"},
        {BR_TLS_ECDHE_ECDSA_WITH_AES_256_GCM_SHA384, "ECDHE-ECDSA, AES-256-GCM"},
        {BR_TLS_ECDHE_RSA_WITH_AES_256_GCM_SHA384, "ECDHE-RSA, AES-256-GCM"}, {0, 0}};
    for (int i = 0; t[i].n; i++) if (t[i].s == s) return t[i].n;
    return "other cipher";
}

CTls *tls_connect_ca(const char *host, int port, int timeout_ms, const char *ca_file, char *err, int errmax) {
    static br_x509_trust_anchor *sys_tas;
    static int sys_n = -1;
    br_x509_trust_anchor *tas;
    int ntas, h;
    unsigned ip;
    unsigned char seed[32];
    struct timespec now;
    CTls *t;
    if (!strcmp(ca_file, TLS_CA_FILE)) {
        if (sys_n < 0) sys_n = load_anchors(TLS_CA_FILE, &sys_tas);
        tas = sys_tas; ntas = sys_n;
    } else ntas = load_anchors(ca_file, &tas);
    if (ntas <= 0) { snprintf(err, errmax, "no trusted authorities in %s", ca_file); return 0; }
    clock_gettime(CLOCK_REALTIME, &now);
    if (now.tv_sec < 1735689600) { snprintf(err, errmax, "this clock says it is before 2025 -- set it first: sudo ntp set"); return 0; }
    if (c_dns_lookup(host, &ip, 5000) < 0) { snprintf(err, errmax, "%s: no such name (or no network)", host); return 0; }
    if ((h = c_tcp_connect(ip, port, timeout_ms)) < 0) { snprintf(err, errmax, "%s port %d: no connection", host, port); return 0; }
    if (!(t = calloc(1, sizeof(*t)))) { c_tcp_close(h); snprintf(err, errmax, "not enough memory"); return 0; }
    t->h = h;
    t->timeout_ms = timeout_ms;
    br_ssl_client_init_full(&t->sc, &t->xc, tas, (size_t)ntas);
    br_x509_minimal_set_time(&t->xc, (uint32_t)(now.tv_sec / 86400 + 719528), (uint32_t)(now.tv_sec % 86400));
    br_ssl_engine_set_buffer(&t->sc.eng, t->buf, sizeof(t->buf), 1);
    c_random(seed, sizeof(seed));
    br_ssl_engine_inject_entropy(&t->sc.eng, seed, sizeof(seed));
    memset(seed, 0, sizeof(seed));
    br_ssl_client_reset(&t->sc, host, 0);
    br_sslio_init(&t->io, &t->sc.eng, sock_read, t, sock_write, t);
    br_sslio_flush(&t->io);                     /* runs the handshake (certificate check included) */
    if (!(br_ssl_engine_current_state(&t->sc.eng) & BR_SSL_SENDAPP)) {
        snprintf(err, errmax, "%s: %s", host, error_text(br_ssl_engine_last_error(&t->sc.eng), t->timed_out));
        tls_close(t);
        return 0;
    }
    {
        br_ssl_session_parameters sp;
        br_ssl_engine_get_session_parameters(&t->sc.eng, &sp);
        snprintf(t->info, sizeof(t->info), "TLS 1.%d, %s, certificate checked (%d trusted authorities)",
                 (sp.version & 0xff) - 1, suite_name(sp.cipher_suite), ntas);
    }
    return t;
}

CTls *tls_connect(const char *host, int port, int timeout_ms, char *err, int errmax) {
    return tls_connect_ca(host, port, timeout_ms, TLS_CA_FILE, err, errmax);
}

int tls_send(CTls *t, const void *buf, int len) {
    if (br_sslio_write_all(&t->io, buf, (size_t)len) < 0 || br_sslio_flush(&t->io) < 0) return -1;
    return len;
}
int tls_recv(CTls *t, void *buf, int max, int timeout_ms) {
    int r;
    t->timeout_ms = timeout_ms;
    t->timed_out = 0;
    r = br_sslio_read(&t->io, buf, (size_t)max);
    if (r > 0) return r;
    if (t->timed_out) return -2;
    {
        int e = br_ssl_engine_last_error(&t->sc.eng);
        return e == BR_ERR_OK ? 0 : -1;     /* closed properly, or broken */
    }
}
void tls_close(CTls *t) {
    if (!t) return;
    if (br_ssl_engine_current_state(&t->sc.eng) != BR_SSL_CLOSED) br_sslio_close(&t->io);
    c_tcp_close(t->h);
    memset(t, 0, sizeof(*t));
    free(t);
}
const char *tls_info(CTls *t) { return t->info; }
