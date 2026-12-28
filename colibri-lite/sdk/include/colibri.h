/* Colibri Lite -- what a program can ask the system for, beyond plain C.

   Plain C (stdio.h, stdlib.h, string.h, unistd.h, ...) works like on Linux.
   This file adds what is Colibri's own: programs and users, sudo, the
   network and its firewall, the serial ports and the mobile modem, the
   lockdown (NLS), the vault, hardware and power. Every function is one
   system call (sdk/abi.h has their numbers and structs, kernel/process.c
   their checks). How to write a command or a service: docs/EXTENDING.md. */
#pragma once
#include <stdint.h>
#include <stddef.h>
#include "../abi.h"

#ifdef __cplusplus
extern "C" {
#endif

/* --- Raw system call --------------------------------------------------------- */
long c_syscall(long nr, long a, long b, long c, long d, long e);

/* --- Programs ------------------------------------------------------------------ */
int c_spawn_ex(const CSpawn *s);            /* start a command: arguments, its 0/1/2, sudo (see CSpawn) -> pid */
int c_processes(CProcess *list, int max);   /* -> how many run */
int c_kill(int pid);
int c_sysinfo(CSysInfo *info);              /* memory, uptime, processor, version */
uint64_t c_millis(void);                    /* since the start */
long c_random(void *buf, unsigned long len);   /* unguessable bytes from the kernel */
int c_notify(const char *text);             /* a line on the console (and in the log) with the program's name */
int c_remove_all(const char *path);         /* a file, or a folder with everything in it */

/* --- Users and sudo ---------------------------------------------------------------
   c_sudo(password, 0): 0 = allowed for 5 minutes, 1 = no password set yet,
   negative = wrong (C_EPERM) or too fast after a wrong one (C_EAGAIN).
   c_sudo(0, new) sets the first password (or a new one while allowed). */
int c_sudo(const char *password, const char *new_password);
int c_sudo_ticket(const char *password);    /* only /system/bin/sudo: 0 = yes, -C_EPERM wrong/no, -C_EAGAIN wait, -C_EACCES locked */
int c_users(CUser *list, int max);          /* everyone with an account -> how many */
int c_user_add(const char *name, const char *password, unsigned rights);   /* sudo; rights: C_RIGHT_SUDO | C_RIGHT_LOGIN */
int c_user_delete(const char *name, int files_too);   /* sudo */
int c_user_rights(const char *name, unsigned rights);  /* sudo */
int c_user_password(const char *name, const char *password);   /* sudo; 0 / "" = no password */
int c_whoami(char *name, int max);          /* this program's user; 0 = ok */
int c_login(const char *name, const char *pw);   /* only /system/bin/login: 0 in, >0 wait seconds, <0 no; (0, 0) signs out */
int c_first_user(const char *name, const char *pw);   /* only /system/bin/login, first start */
int c_remote_login(int op, long a, long b); /* only sshd: 1 (name, pw) / 2 (name) -> user; 3 (user): next start is theirs; 4 (pid): Ctrl+C */

/* --- Settings store ------------------------------------------------------------------
   Remembered across restarts (/system/settings.db, with a checksum and a
   safety copy). A key without a dot belongs to your program: "interval" in
   netd is stored as "netd.interval". Keys with a dot can be read by
   everyone; writing someone else's keys needs sudo. */
long long c_pref_int(const char *key, long long fallback);        /* bool, int, colour */
int c_pref_text(const char *key, char *out, int size);            /* 0 = found */
int c_pref_set_int(const char *key, int type, long long value);   /* type C_PREF_BOOL / INT / COLOR */
int c_pref_set_text(const char *key, const char *text);
int c_pref_delete(const char *key);
int c_pref_list(int index, char key[48]);                         /* -> type, < 0 = no more */

/* --- Network (IPv4). Addresses: a.b.c.d = a<<24 | b<<16 | c<<8 | d ------------------- */
int c_net_info(CNetInfo *out);
int c_dns_lookup(const char *name, unsigned *ip, int timeout_ms);   /* 0 = ok; also takes "1.2.3.4" */
int c_tcp_connect(unsigned ip, int port, int timeout_ms);           /* handle >= 0, or < 0 */
int c_tcp_send(int h, const void *buf, int len);                    /* sends all of it; < 0 = error */
int c_tcp_recv(int h, void *buf, int max, int timeout_ms);          /* > 0 bytes, 0 = nothing in time, -1 = closed, < -1 error */
void c_tcp_close(int h);
int c_tcp_listen(int port);                                         /* listen handle; ports < 1024 need sudo */
int c_tcp_accept(int l, int timeout_ms, unsigned *ip, int *port);   /* a connection handle; -1 ms = wait forever */
void c_tcp_unlisten(int l);
int c_udp_open(int port);                                           /* 0 = any free port */
int c_udp_send(int h, const void *buf, int len, unsigned ip, int port);
int c_udp_recv(int h, CUdpPacket *p, int timeout_ms);               /* length, 0 = nothing in time */
void c_udp_close(int h);
int c_ping(unsigned ip, int timeout_ms);                            /* round trip in ms, < 0 = no answer */
int c_ping_ex(unsigned ip, int timeout_ms, int ttl, CPingResult *r);   /* ttl 0 = 64; r says who answered (traceroute) */
int c_probe_start(unsigned ip, int port);                           /* sudo: knock on a port (0 = ping) -> id */
int c_probe_result(int id);                                         /* 0 waiting, 1 open / there, 2 closed */
int c_net_table(int what, void *buf, int max);                      /* C_NT_*: connections, neighbours, rules, log, settings */
int c_net_config(int what, const void *buf, int count);             /* netd or sudo: 1 rules, 2 settings */
int c_net_capture(int op, void *buf, int max);                      /* sudo: 1 start, 2 read CCapture[] -> bytes, 0 stop */
typedef struct { uint16_t vendor, device; int wireless; } CNetCard;
int c_net_cards(CNetCard *list, int max);                           /* network cards in the device (with or without driver) */
int c_parse_ip(const char *s, unsigned *ip, unsigned *mask);        /* "1.2.3.4" or "10.0.0.0/8": 1 = ok */
void c_ip_to(unsigned ip, char *out);                               /* out: at least 16 chars */
const char *c_ip_text(unsigned ip);                                 /* "192.168.1.2" (shared buffer) */
/* WiFi (only with a driver for the card) */
int c_wifi(int what, char *text, int max);  /* as text: 0 status, 1 scan, 2 networks, 3 connect ("name\npassword"), 4 disconnect */
int c_wifi_status(CWifiStatus *st);
int c_wifi_networks(CWifiNet *list, int max);           /* strongest first -> how many */
int c_wifi_join(const char *name, const char *password);/* starts joining ("" = open network); 0 = started */
void c_wifi_off(void);
void c_wifi_forget(void);

/* --- Serial ports COM2..COM4 and the mobile network (the modem service) --------------- */
int c_serial_ports(void);                       /* bits: 1 << 2 = COM2 ... */
int c_serial_open(int port, int baud);          /* the modem service or sudo */
int c_serial_read(int port, void *buf, int max);   /* no waiting: 0 = nothing there */
int c_serial_write(int port, const void *buf, int len);
int c_serial_close(int port);
int c_tun_up(unsigned ip, unsigned peer, unsigned dns);   /* only the modem service hands IP packets to the kernel */
int c_tun_down(void);
int c_tun_in(const void *pkt, int len);         /* a packet from the modem */
int c_tun_out(void *pkt, int max);              /* a packet for the modem, 0 = none */

/* --- Lockdown (NLS) and the vault ------------------------------------------------------ */
int c_nls_status(CNlsStatus *s);            /* the challenge only for the control service */
int c_nls_lock(const char *reason);         /* sudo or a service */
int c_nls_unlock(void);                     /* the control service only */
int c_nls_new_challenge(void);              /* the control service only */
int c_nls_test(void);                       /* sudo: pretend the kernel's code changed */
int c_vault_status(CVaultStatus *s);        /* for everyone; the rest only for the control service */
int c_vault_owners(const CVaultOwners *o);  /* split the key for these owners */
int c_vault_part(const char *name, unsigned char out[81]);       /* an owner's locked part */
int c_vault_give(const char *name, const unsigned char part[33]);   /* an owner's opened part */
int c_vault_forget(void);                   /* forget the parts given so far */

/* --- Hardware and power ------------------------------------------------------------------ */
int c_hardware(CHwDevice *list, int max);   /* the device manager: every device and its driver */
int c_sensors(CHwSensor *list, int max);    /* temperatures, battery, fans */

/* The 40-pin header (Raspberry Pi 5; a PC answers -C_ENODEV). A service or sudo; only the pins
   named in config/colibri.conf (gpio_pins, i2c_pins). docs/SENSORS.md */
enum { C_GPIO_IN = 0, C_GPIO_IN_PULLUP = 1, C_GPIO_IN_PULLDOWN = 2, C_GPIO_OUT_LOW = 3, C_GPIO_OUT_HIGH = 4 };
int c_gpio_mode(int pin, int mode);
int c_gpio_read(int pin);                   /* 0 or 1, negative = not allowed / no such pin */
int c_gpio_write(int pin, int value);
/* I2C: write wlen bytes to the device at addr, then read rlen bytes (either may be 0).
   0 = done, -C_EIO = nobody answered at that address */
int c_i2c(int addr, const void *w, int wlen, void *r, int rlen);
int c_arm(int op);                          /* 0 status, 1 burn the chip secret (sudo, forever) */
int c_disk_info(CDiskInfo *info);           /* the stick: size, free space */
/* Keyboards and mice the user checked: 0 = text (check level, then "vvvv:pppp Name" per device);
   1 / 2 = remember the keyboard that typed last / the mouse that clicked last;
   3 / 4 / 5 = check level off / usual / strict; 6 = forget all. 1-6 need sudo. */
int c_devices(int what, char *text, int max);
void c_reboot(void);                        /* sudo */
int c_power_off(void);                      /* sudo */
int c_power_later(int mode, int seconds);   /* sudo: 1 = off, 2 = restart after seconds; 0 = cancel; -1 = seconds left */
int c_reset_pc(void);                       /* sudo: erase everything of the user, restart (returns only on error) */
int c_crash_system(void);                   /* sudo: a real kernel crash, to test the crash screen */
enum { C_CRASH_KERNEL, C_CRASH_HANG, C_CRASH_MCE, C_CRASH_RAM, C_CRASH_GPU, C_CRASH_CORRECTED, C_CRASH_NMI };
int c_crash_test(int kind);                 /* sudo: the fault simulator, to test the crash protection */

#ifdef __cplusplus
}
#endif
