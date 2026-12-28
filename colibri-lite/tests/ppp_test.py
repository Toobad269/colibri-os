#!/usr/bin/env python3
"""The PPP part of bin/modemd.c against a hostile network, on this computer:
    python3 tests/ppp_test.py [another modemd.c]
Takes the parser out of modemd.c, builds it with checks for memory slips (address and undefined-behaviour
sanitizers) and gives it the largest possible requests and 300000 random ones."""
import os, subprocess, sys, tempfile
HERE = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
source = open(sys.argv[1] if len(sys.argv) > 1 else os.path.join(HERE, "bin", "modemd.c")).read()
part = source[source.index("static int ppp_state;"):source.index("static void ppp_read(void)")]
TEST = r"""
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
static struct { char apn_user[64], apn_pass[64]; } cf = {"user", "password"};
static int data_port, sent, longest, bad_length;
static uint8_t last_code;
static void say(const char *f, ...) { (void)f; }
static long now_ms(void) { return 1000; }
static void c_tun_down(void) {}
static void c_tun_up(uint32_t a, uint32_t b, uint32_t c) { (void)a; (void)b; (void)c; }
static volatile uint8_t sink;
static void c_tun_in(const void *p, int n) { for (int i = 0; i < n; i++) sink = ((const uint8_t *)p)[i]; }
static void c_random(void *p, int n) { memset(p, 7, n); }
static void c_serial_write(int port, const void *p, int n) {     /* what goes out: undo the escaping, look at it */
    const uint8_t *b = p; uint8_t m[4000]; int k = 0;
    (void)port;
    for (int i = 1; i < n - 1; i++) m[k++] = b[i] == 0x7D ? b[++i] ^ 0x20 : b[i];
    sent++; last_code = m[4];
    if (k - 6 > longest) longest = k - 6;
    if ((m[6] << 8 | m[7]) != k - 6) bad_length++;
}
""" + part + r"""
static void feed(uint16_t proto, const uint8_t *m, int len) {
    static uint8_t raw[2000], out[4100];
    int n = 0, o = 0; uint16_t f;
    raw[n++] = 0xFF; raw[n++] = 3; raw[n++] = proto >> 8; raw[n++] = (uint8_t)proto;
    memcpy(raw + n, m, len); n += len;
    f = (uint16_t)~fcs16(raw, n); raw[n++] = (uint8_t)f; raw[n++] = f >> 8;
    for (int i = 0; i < n; i++) if (raw[i] < 0x20 || raw[i] == 0x7E || raw[i] == 0x7D) { out[o++] = 0x7D; out[o++] = raw[i] ^ 0x20; } else out[o++] = raw[i];
    out[o++] = 0x7E;
    ppp_bytes(out, o);
}
static int failed;
static void must(const char *what, int ok) { printf("%s  %s\n", ok ? "ok    " : "FAILED", what); if (!ok) failed++; }
int main(void) {
    static uint8_t m[1690];
    static const uint16_t protos[] = {0xC021, 0x8021, 0xC023, 0x0021, 0x80FD, 0x00FD};
    ppp_state = 2;
    {   /* a usual request, as every network sends it */
        uint8_t r[14] = {1, 9, 0, 14, 5, 6, 1, 2, 3, 4, 3, 4, 0xC0, 0x23};
        sent = 0; feed(0xC021, r, 14); must("a usual request is acknowledged", sent >= 1 && lcp_acked_them && pap_needed);
        uint8_t c[8] = {1, 10, 0, 8, 7, 2, 8, 2};
        sent = 0; feed(0xC021, c, 8); must("unknown options are rejected", sent == 1 && last_code == 4);
    }
    for (int kind = 0; kind < 3; kind++)                /* as many options as fit into a frame: accepted, rejected, "ask for PAP" */
        for (int len = 100; len <= 1690; len += 53) {
            m[0] = 1; m[1] = 3; m[2] = len >> 8; m[3] = (uint8_t)len;
            for (int i = 4; i + 4 <= len; i += 4) { m[i] = kind == 0 ? 5 : kind == 1 ? 99 : 3; m[i + 1] = 4; m[i + 2] = m[i + 3] = 1; }
            feed(0xC021, m, len); feed(0x8021, m, len);
        }
    must("the largest requests do not break anything", 1);
    srand(1);
    for (int t = 0; t < 300000; t++) {
        int len = rand() % (t % 10 ? 80 : 1690);
        for (int i = 0; i < len; i++) m[i] = rand() % 3 ? rand() % 8 : rand();
        if (len >= 4 && rand() % 4) { m[0] = 1 + rand() % 11; m[2] = len >> 8; m[3] = (uint8_t)len; }
        ppp_state = 1 + rand() % 5;
        feed(protos[rand() % 6], m, len);
    }
    must("300000 random packets do not break anything", 1);
    must("every answer says its own length", bad_length == 0);
    printf("longest answer %d bytes\n%s\n", longest, failed ? "FAILED" : "all fine");
    return failed != 0;
}
"""
with tempfile.TemporaryDirectory() as d:
    open(d + "/t.c", "w").write(TEST)
    subprocess.run(["clang", "-std=gnu17", "-O1", "-g", "-w", "-fsanitize=address,undefined", "-fno-sanitize-recover=undefined", "-o", d + "/t", d + "/t.c"], check=True)
    r = subprocess.run([d + "/t"], capture_output=True, text=True)
    print(r.stdout, end="")
    if r.returncode:
        print("\n".join(l for l in r.stderr.splitlines() if "ERROR" in l or "runtime error" in l or " in config_" in l)[:600] or "FAILED")
    sys.exit(1 if r.returncode else 0)
