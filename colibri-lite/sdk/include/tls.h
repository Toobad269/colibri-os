/* Colibri Lite -- secure connections (TLS), for any program: curl, and whatever comes.

     char err[160];
     CTls *t = tls_connect("example.com", 443, 10000, err, sizeof(err));
     if (!t) { puts(err); ... }
     tls_send(t, "GET / ...", n);
     n = tls_recv(t, buf, sizeof(buf), 15000);      // > 0 bytes, 0 = the other side ended, < 0 error
     tls_close(t);

   The server's certificate is checked against the trusted authorities in
   /system/core/cacert.pem (Mozilla's list; it is part of the signed system list, so nobody
   can slip in their own) and against the name asked for. The clock must be right
   (sudo ntp set). Made with BearSSL (crypto/bearssl): TLS 1.2. */
#pragma once

typedef struct CTls CTls;

#define TLS_CA_FILE "/system/core/cacert.pem"

CTls *tls_connect(const char *host, int port, int timeout_ms, char *err, int errmax);
/* the same, but check against this PEM file instead of the system's list (a server of your own) */
CTls *tls_connect_ca(const char *host, int port, int timeout_ms, const char *ca_file, char *err, int errmax);
int tls_send(CTls *t, const void *buf, int len);          /* all of it; < 0 = error */
int tls_recv(CTls *t, void *buf, int max, int timeout_ms); /* > 0 bytes, 0 = closed, -1 = error, -2 = nothing in time */
void tls_close(CTls *t);
const char *tls_info(CTls *t);                            /* "TLS 1.2, ECDHE_ECDSA_WITH_CHACHA20_POLY1305, ..." */
