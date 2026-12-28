/* Colibri Lite -- the system calls for programs (no windows, no drawing).
   One small function per system call (see colibri.h). */
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <dirent.h>
#include <sys/stat.h>
#include <unistd.h>
#include "colibri.h"
#include <errno.h>

/* --- System calls -------------------------------------------------------- */
int c_sysinfo(CSysInfo *i) { return (int)c_syscall(SYS_SYSINFO, (long)i, 0, 0, 0, 0); }
int c_processes(CProcess *l, int max) { return (int)c_syscall(SYS_PROCESSES, (long)l, max, 0, 0, 0); }
int c_kill(int pid) { return (int)c_syscall(SYS_KILL, pid, 0, 0, 0, 0); }
void c_reboot(void) { c_syscall(SYS_REBOOT, 0, 0, 0, 0, 0); }

/* --- Network --- */
int c_net_info(CNetInfo *out) { return (int)c_syscall(SYS_NET_INFO, (long)out, 0, 0, 0, 0); }
int c_dns_lookup(const char *name, unsigned *ip, int timeout_ms) { return (int)c_syscall(SYS_DNS, (long)name, (long)ip, timeout_ms, 0, 0); }
int c_tcp_connect(unsigned ip, int port, int timeout_ms) { return (int)c_syscall(SYS_TCP_CONNECT, ip, port, timeout_ms, 0, 0); }
int c_tcp_send(int h, const void *buf, int len) {
    const char *p = buf;
    while (len > 0) {
        int n = (int)c_syscall(SYS_TCP_SEND, h, (long)p, len, 0, 0);
        if (n < 0) return n;
        p += n; len -= n;
    }
    return 0;
}
int c_tcp_recv(int h, void *buf, int max, int timeout_ms) { return (int)c_syscall(SYS_TCP_RECV, h, (long)buf, max, timeout_ms, 0); }
void c_tcp_close(int h) { c_syscall(SYS_TCP_CLOSE, h, 0, 0, 0, 0); }
int c_ping(unsigned ip, int timeout_ms) { return (int)c_syscall(SYS_PING, ip, timeout_ms, 0, 0, 0); }
int c_ping_ex(unsigned ip, int timeout_ms, int ttl, CPingResult *r) { return (int)c_syscall(SYS_PING, ip, timeout_ms, ttl, (long)r, 0); }
int c_net_table(int what, void *buf, int max) { return (int)c_syscall(SYS_NET_TABLE, what, (long)buf, max, 0, 0); }
int c_net_config(int what, const void *buf, int count) { return (int)c_syscall(SYS_NET_CONFIG, what, (long)buf, count, 0, 0); }
int c_tcp_listen(int port) { return (int)c_syscall(SYS_TCP_LISTEN, port, 0, 0, 0, 0); }
int c_tcp_accept(int l, int timeout_ms, unsigned *ip, int *port) {
    unsigned peer[2] = { 0, 0 };
    int r = (int)c_syscall(SYS_TCP_ACCEPT, l, timeout_ms, (long)peer, 0, 0);
    if (r >= 0) { if (ip) *ip = peer[0]; if (port) *port = (int)peer[1]; }
    return r;
}
void c_tcp_unlisten(int l) { c_syscall(SYS_TCP_UNLISTEN, l, 0, 0, 0, 0); }
int c_udp_open(int port) { return (int)c_syscall(SYS_UDP_OPEN, port, 0, 0, 0, 0); }
int c_udp_send(int h, const void *buf, int len, unsigned ip, int port) {
    return (int)c_syscall(SYS_UDP_SEND, h, (long)buf, len, (long)((unsigned long)ip | (unsigned long)port << 32), 0);
}
int c_udp_recv(int h, CUdpPacket *p, int timeout_ms) { return (int)c_syscall(SYS_UDP_RECV, h, (long)p, timeout_ms, 0, 0); }
void c_udp_close(int h) { c_syscall(SYS_UDP_CLOSE, h, 0, 0, 0, 0); }
int c_probe_start(unsigned ip, int port) { return (int)c_syscall(SYS_NET_PROBE, 0, ip, port, 0, 0); }
int c_probe_result(int id) { return (int)c_syscall(SYS_NET_PROBE, 1, id, 0, 0, 0); }
int c_gpio_mode(int pin, int mode) { return (int)c_syscall(SYS_GPIO, 1, pin, mode, 0, 0); }
int c_gpio_read(int pin) { return (int)c_syscall(SYS_GPIO, 0, pin, 0, 0, 0); }
int c_gpio_write(int pin, int value) { return (int)c_syscall(SYS_GPIO, 2, pin, value, 0, 0); }
int c_i2c(int addr, const void *w, int wlen, void *r, int rlen) {
    CI2c t;
    int ret;
    if (wlen < 0 || wlen > 64 || rlen < 0 || rlen > 64) return -C_EINVAL;
    t.addr = addr; t.wlen = wlen; t.rlen = rlen;
    if (wlen) memcpy(t.w, w, (size_t)wlen);
    ret = (int)c_syscall(SYS_I2C, (long)&t, 0, 0, 0, 0);
    if (ret == 0 && rlen) memcpy(r, t.r, (size_t)rlen);
    return ret;
}
int c_serial_ports(void) { return (int)c_syscall(SYS_SERIAL, 0, 0, 0, 0, 0); }
int c_serial_open(int port, int baud) { return (int)c_syscall(SYS_SERIAL, 1, port, 0, baud, 0); }
int c_serial_read(int port, void *buf, int max) { return (int)c_syscall(SYS_SERIAL, 2, port, (long)buf, max, 0); }
int c_serial_write(int port, const void *buf, int len) { return (int)c_syscall(SYS_SERIAL, 3, port, (long)buf, len, 0); }
int c_serial_close(int port) { return (int)c_syscall(SYS_SERIAL, 4, port, 0, 0, 0); }
int c_tun_up(unsigned ip, unsigned peer, unsigned dns) { return (int)c_syscall(SYS_NET_TUN, 1, ip, peer, dns, 0); }
int c_tun_down(void) { return (int)c_syscall(SYS_NET_TUN, 2, 0, 0, 0, 0); }
int c_tun_in(const void *pkt, int len) { return (int)c_syscall(SYS_NET_TUN, 3, (long)pkt, len, 0, 0); }
int c_tun_out(void *pkt, int max) { return (int)c_syscall(SYS_NET_TUN, 4, (long)pkt, max, 0, 0); }
int c_nls_status(CNlsStatus *s) { return (int)c_syscall(SYS_NLS, 0, (long)s, 0, 0, 0); }
int c_nls_lock(const char *reason) { return (int)c_syscall(SYS_NLS, 1, (long)reason, 0, 0, 0); }
int c_nls_unlock(void) { return (int)c_syscall(SYS_NLS, 2, 0, 0, 0, 0); }
int c_nls_new_challenge(void) { return (int)c_syscall(SYS_NLS, 3, 0, 0, 0, 0); }
int c_nls_test(void) { return (int)c_syscall(SYS_NLS, 4, 0, 0, 0, 0); }
int c_remote_login(int op, long a, long b) {
    long r = c_syscall(SYS_REMOTE_LOGIN, op, a, b, 0, 0);
    return r < 0 ? (int)r : (int)r;
}
int c_net_capture(int op, void *buf, int max) {
    long r = c_syscall(SYS_NET_CAPTURE, op, (long)buf, max, 0, 0);
    if (r < 0) { errno = (int)-r; return -1; }
    return (int)r;
}
int c_vault_status(CVaultStatus *s) { return (int)c_syscall(SYS_VAULT, 0, (long)s, 0, 0, 0); }
int c_vault_owners(const CVaultOwners *o) { return (int)c_syscall(SYS_VAULT, 1, (long)o, 0, 0, 0); }
int c_vault_part(const char *name, unsigned char out[81]) { return (int)c_syscall(SYS_VAULT, 2, (long)name, (long)out, 0, 0); }
int c_vault_give(const char *name, const unsigned char part[33]) { return (int)c_syscall(SYS_VAULT, 3, (long)name, (long)part, 0, 0); }
int c_vault_forget(void) { return (int)c_syscall(SYS_VAULT, 4, 0, 0, 0, 0); }
/* "1.2.3.4" / "1.2.3.4/24" -> address (and mask); 1 = ok */
int c_parse_ip(const char *s, unsigned *ip, unsigned *mask) {
    unsigned v = 0, part = 0;
    int dots = 0, digits = 0;
    if (mask) *mask = 0xFFFFFFFFu;
    for (; *s && *s != '/'; s++) {
        if (*s >= '0' && *s <= '9') { part = part * 10 + (unsigned)(*s - '0'); if (part > 255 || ++digits > 3) return 0; }
        else if (*s == '.' && digits) { v = v << 8 | part; part = 0; digits = 0; dots++; }
        else return 0;
    }
    if (dots != 3 || !digits) return 0;
    *ip = v << 8 | part;
    if (*s == '/') {
        int bits = 0, n = 0;
        for (s++; *s >= '0' && *s <= '9'; s++) bits = bits * 10 + (*s - '0'), n++;
        if (!n || *s || bits > 32) return 0;
        if (mask) *mask = bits ? 0xFFFFFFFFu << (32 - bits) : 0;
    }
    return 1;
}
void c_ip_to(unsigned ip, char *out) {
    int n = 0;
    for (int k = 3; k >= 0; k--) {
        unsigned b = (ip >> (k * 8)) & 255;
        if (b >= 100) out[n++] = (char)('0' + b / 100);
        if (b >= 10) out[n++] = (char)('0' + b / 10 % 10);
        out[n++] = (char)('0' + b % 10);
        if (k) out[n++] = '.';
    }
    out[n] = 0;
}
const char *c_ip_text(unsigned ip) {
    static char t[20];
    snprintf(t, sizeof(t), "%u.%u.%u.%u", ip >> 24, (ip >> 16) & 255, (ip >> 8) & 255, ip & 255);
    return t;
}
int c_power_later(int mode, int seconds) { return (int)c_syscall(SYS_POWER_LATER, mode, seconds, 0, 0, 0); }
int c_notify(const char *text) {
    long n = 0;
    while (text[n] && n < 127) n++;
    return n ? (int)c_syscall(SYS_NOTIFY, (long)text, n, 0, 0, 0) : 0;
}
int c_wifi(int what, char *text, int max) { return (int)c_syscall(SYS_WIFI, what, (long)text, max, 0, 0); }
int c_wifi_status(CWifiStatus *st) { return c_wifi(7, (char *)st, sizeof(*st)) == (int)sizeof(*st) ? 0 : -1; }
int c_wifi_networks(CWifiNet *list, int max) { int n = c_wifi(8, (char *)list, max * (int)sizeof(CWifiNet)); return n < 0 ? 0 : n; }
int c_wifi_join(const char *name, const char *password) {
    char buf[128], out[512];
    snprintf(buf, sizeof(buf), "%s\n%s", name, password ? password : "");
    memcpy(out, buf, sizeof(buf));
    memset(buf, 0, sizeof(buf));
    int n = c_wifi(3, out, sizeof(out));
    int ok = n > 0 && strstr(out, "Connecting to") != 0;
    memset(out, 0, sizeof(out));
    return ok ? 0 : -1;
}
void c_wifi_off(void) { char t[128]; c_wifi(4, t, sizeof(t)); }
void c_wifi_forget(void) { char t[128]; c_wifi(9, t, sizeof(t)); }
int c_devices(int what, char *text, int max) { return (int)c_syscall(SYS_DEVICES, what, (long)text, max, 0, 0); }
int c_hardware(CHwDevice *list, int max) { return (int)c_syscall(SYS_HARDWARE, (long)list, max, 0, 0, 0); }
int c_reset_pc(void) { return (int)c_syscall(SYS_RESET_PC, 0, 0, 0, 0, 0); }
int c_sensors(CHwSensor *list, int max) { return (int)c_syscall(SYS_HW_SENSORS, (long)list, max, 0, 0, 0); }
int c_arm(int op) { return (int)c_syscall(SYS_ARM, op, 0, 0, 0, 0); }
int c_net_cards(CNetCard *list, int max) {
    uint32_t raw[16];
    int n = (int)c_syscall(SYS_NET_DEVICES, (long)raw, max > 8 ? 8 : max, 0, 0, 0), i;
    for (i = 0; i < n; i++) {
        list[i].vendor = raw[2 * i] & 0xFFFF;
        list[i].device = raw[2 * i] >> 16;
        list[i].wireless = ((raw[2 * i + 1] >> 8) & 255) != 0;
    }
    return n < 0 ? 0 : n;
}


int c_login(const char *name, const char *pw) { return (int)c_syscall(SYS_LOGIN, (long)name, (long)pw, 0, 0, 0); }
int c_first_user(const char *name, const char *pw) { return (int)c_syscall(SYS_FIRST_USER, (long)name, (long)pw, 0, 0, 0); }
long c_random(void *buf, unsigned long len) { return c_syscall(SYS_GETRANDOM, (long)buf, (long)len, 0, 0, 0); }
int c_sudo(const char *pw, const char *new_pw) { return (int)c_syscall(SYS_SUDO, (long)pw, (long)new_pw, 0, 0, 0); }
int c_users(CUser *list, int max) { return (int)c_syscall(SYS_USERS, (long)list, max, 0, 0, 0); }
int c_user_add(const char *name, const char *pw, unsigned rights) { return (int)c_syscall(SYS_USER_ADD, (long)name, (long)pw, rights, 0, 0); }
int c_user_delete(const char *name, int files_too) { return (int)c_syscall(SYS_USER_DELETE, (long)name, files_too, 0, 0, 0); }
int c_user_rights(const char *name, unsigned rights) { return (int)c_syscall(SYS_USER_RIGHTS, (long)name, rights, 0, 0, 0); }
int c_user_password(const char *name, const char *pw) { return (int)c_syscall(SYS_USER_PASSWORD, (long)name, (long)pw, 0, 0, 0); }
int c_whoami(char *name, int max) {
    CUser u[16];
    int n = c_users(u, 16);
    for (int i = 0; i < n && i < 16; i++)
        if (u[i].current) { snprintf(name, max, "%s", u[i].name); return 0; }
    return -1;
}
int c_power_off(void) { return (int)c_syscall(SYS_POWEROFF, 0, 0, 0, 0, 0); }
int c_crash_system(void) { return (int)c_syscall(SYS_CRASH, 0, 0, 0, 0, 0); }
int c_crash_test(int kind) { return (int)c_syscall(SYS_CRASH, kind, 0, 0, 0, 0); }
int c_disk_info(CDiskInfo *i) { return (int)c_syscall(SYS_DISK_INFO, (long)i, 0, 0, 0, 0); }

int c_remove_all(const char *path) {
    struct stat st;
    if (stat(path, &st) < 0) return -1;
    if (S_ISDIR(st.st_mode)) {
        for (;;) {                           /* again and again: the list changes while deleting */
            DIR *d = opendir(path);
            struct dirent *e;
            char q[600];
            int any = 0;
            if (!d) return -1;
            while ((e = readdir(d))) {
                if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
                snprintf(q, sizeof(q), "%s/%s", path, e->d_name);
                any = 1;
                break;
            }
            closedir(d);
            if (!any) break;
            if (c_remove_all(q) < 0) return -1;
        }
        return rmdir(path);
    }
    return unlink(path);
}

/* --- Settings store ---------------------------------------------------------- */
long long c_pref_int(const char *key, long long fallback) {
    long long v = 0;
    long t = c_syscall(SYS_PREF_GET, (long)key, (long)&v, 8, 0, 0);
    return t > 0 && t != C_PREF_TEXT ? v : fallback;
}
int c_pref_text(const char *key, char *out, int size) {
    long t;
    if (size <= 0) return -1;
    memset(out, 0, (size_t)size);
    t = c_syscall(SYS_PREF_GET, (long)key, (long)out, size - 1, 0, 0);
    return t == C_PREF_TEXT ? 0 : -1;
}
int c_pref_set_int(const char *key, int type, long long value) {
    return (int)c_syscall(SYS_PREF_SET, (long)key, type, (long)&value, 8, 0);
}
int c_pref_set_text(const char *key, const char *text) {
    return (int)c_syscall(SYS_PREF_SET, (long)key, C_PREF_TEXT, (long)text, (long)strlen(text), 0);
}
int c_pref_delete(const char *key) { return (int)c_syscall(SYS_PREF_SET, (long)key, 0, 0, 0, 0); }
int c_pref_list(int index, char key[48]) { return (int)c_syscall(SYS_PREF_LIST, index, (long)key, 0, 0, 0); }
