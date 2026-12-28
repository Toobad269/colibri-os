/* Colibri Lite -- asking a time server (SNTP, RFC 4330); shared by ntp and netd. */
#pragma once
#include "common.h"
#include <time.h>

/* how far this clock is behind (offset_ms > 0) or ahead; 0 = ok, -1 no answer, -2 the server does not know */
static int sntp_ask(unsigned ip, long long *offset_ms, int *rtt_ms, int *stratum) {
    int h, r = -1;
    if ((h = c_udp_open(0)) < 0) return -1;
    for (int tries = 0; tries < 3 && r == -1; tries++) {
        unsigned char q[48];
        static CUdpPacket pk;
        struct timespec t1;
        uint64_t m0;
        memset(q, 0, 48);
        q[0] = 0x23;                                          /* version 4, I am a client */
        clock_gettime(CLOCK_REALTIME, &t1);
        m0 = c_millis();
        c_udp_send(h, q, 48, ip, 123);
        while (c_millis() - m0 < 2000) {
            const unsigned char *d = pk.data;
            long long rx, tx, a, rtt;
            int l = c_udp_recv(h, &pk, 500);
            if (l < 48 || pk.ip != ip || pk.port != 123 || (d[0] & 7) != 4) continue;
            if (d[1] == 0 || d[1] > 15) { r = -2; break; }
#define NTP_MS(o) (((long long)((unsigned)d[o] << 24 | d[o + 1] << 16 | d[o + 2] << 8 | d[o + 3]) - 2208988800LL) * 1000 + \
                   (long long)(((unsigned long long)((unsigned)d[o + 4] << 24 | d[o + 5] << 16 | d[o + 6] << 8 | d[o + 7])) * 1000 >> 32))
            rx = NTP_MS(32); tx = NTP_MS(40);
#undef NTP_MS
            a = (long long)t1.tv_sec * 1000 + t1.tv_nsec / 1000000;
            rtt = (long long)(c_millis() - m0);
            *offset_ms = ((rx - a) + (tx - (a + rtt))) / 2;
            *rtt_ms = (int)rtt;
            *stratum = d[1];
            r = 0;
            break;
        }
    }
    c_udp_close(h);
    return r;
}

/* move the clock by offset_ms (needs sudo or a service) */
static int sntp_apply(long long offset_ms) {
    struct timespec now;
    clock_gettime(CLOCK_REALTIME, &now);
    now.tv_sec += (offset_ms + (offset_ms >= 0 ? 500 : -500)) / 1000;
    return clock_settime(CLOCK_REALTIME, &now);
}
