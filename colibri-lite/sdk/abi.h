/* Colibri Lite -- the interface between programs and the kernel.
   BOTH sides use this file (kernel and programs). Only numbers and
   structs, no code.

   System calls work like on Linux, through the "syscall" instruction:
     rax = number, rdi rsi rdx r10 r8 r9 = arguments, result in rax
     (negative = error, e.g. -2 = file not found)
   Numbers below 500 are the same as on Linux. */
#pragma once

/* --- Like Linux ----------------------------------------------------------- */
#define SYS_READ            0
#define SYS_WRITE           1
#define SYS_OPEN            2
#define SYS_CLOSE           3
#define SYS_FSTAT           5
#define SYS_LSEEK           8
#define SYS_IOCTL           16  /* (fd, request, arg): terminal size, echo on/off (TCGETS/TCSETS/TIOCGWINSZ) */
#define SYS_PIPE            22
#define SYS_DUP             32
#define SYS_DUP2            33
#define SYS_WAIT4           61  /* (pid, status*, options): wait for a program it started; status = code << 8 */
#define SYS_FCNTL           72
#define SYS_GETCWD          79
#define SYS_CHDIR           80
#define SYS_RENAME          82
#define SYS_GETPPID         110
#define SYS_PIPE2           293
#define SYS_MMAP            9
#define SYS_MUNMAP          11
#define SYS_BRK             12
#define SYS_NANOSLEEP       35
#define SYS_GETPID          39
#define SYS_EXIT            60
#define SYS_UNAME           63
#define SYS_MKDIR           83
#define SYS_UNLINK          87
#define SYS_GETTIMEOFDAY    96
#define SYS_GETDENTS64      217
#define SYS_CLOCK_SETTIME   227     /* (0, timespec): set the clock (UTC); sudo or a service */
#define SYS_CLOCK_GETTIME   228     /* clock 0: UTC, 1: since the start, 100: local time (Colibri's own) */
#define SYS_EXIT_GROUP      231

/* Error numbers (like Linux, returned negative) */
#define C_ENOENT    2
#define C_EBADF     9
#define C_ENOMEM    12
#define C_EPERM     1
#define C_EAGAIN    11  /* wait a moment (e.g. after wrong passwords) */
#define C_EACCES    13  /* not allowed at all right now (e.g. locked after 10 wrong passwords) */
#define C_EFAULT    14
#define C_EBUSY     16  /* a program that is open (close it, or use sudo) */
#define C_EEXIST    17
#define C_ENOTDIR   20
#define C_EISDIR    21
#define C_EINVAL    22
#define C_EMFILE    24
#define C_EIO       5   /* the hardware did not answer (e.g. no sensor at that I2C address) */
#define C_ENODEV    19  /* this device has no such hardware (e.g. GPIO on a PC) */
#define SYS_GPIO            589 /* (op, pin, val) a service or sudo, pins from config gpio_pins: 0 read -> 0/1;
                                       1 mode (0 in, 1 in + pull-up, 2 in + pull-down, 3 out low, 4 out high); 2 write */
#define SYS_I2C             590 /* (CI2c *) a service or sudo: on config i2c_pins -- write w, then read r */
typedef struct { int addr, wlen, rlen; unsigned char w[64], r[64]; } CI2c;
#define SYS_ARM             588 /* (op): 0 status (bit 1: chip secret burned, bit 2: this machine can burn one);
                                       1 sudo: burn a new chip secret into the OTP -- FOREVER (tools/arm.py, docs/ARM.md) */
#define SYS_REMOTE_LOGIN    587 /* only sshd: (1, name, pw) -> user; (2, name) -> user if allowed; (3, user) next start is theirs */
#define SYS_NET_CAPTURE     586 /* (op, buf, max) sudo: 1 start, 2 read CCapture[] -> bytes, 0 stop.
                                   Stops by itself 10 s after the last read (the program ended). */
typedef struct { unsigned long long ms; unsigned short len, caplen; unsigned char out, lte; unsigned char pad[2]; unsigned char data[256]; } CCapture;
#define SYS_VAULT           585 /* (op, a, b): 0 status(CVaultStatus*); ctld only: 1 owners(needs, CVaultOwners*),
                                   2 part(name, out[81]) -> 81, 3 give(name, part[33]), 4 forget the parts given */
typedef struct { int on, open, chip, chip_slot, setup, needs, owners, given, sealed_files, outside_files; } CVaultStatus;
typedef struct { char name[33]; unsigned char x[32]; } CVaultOwner;
typedef struct { int needs, n; CVaultOwner list[16]; } CVaultOwners;
#define C_EROFS     30  /* a signed system program (or the signed list): cannot be changed on the device */
#define C_EKEYREJECTED 129  /* not a signed program: this device only runs signed ones */
#define C_ENOTTY    25  /* not a terminal */
#define C_EPIPE     32  /* nobody reads the pipe any more */
#define C_ECHILD    10  /* no such child program */
#define C_E2BIG     7   /* too many arguments */
#define C_ENOTEMPTY 39
#define C_ENOSPC    28
#define C_ENOSYS    38
#define C_ENETUNREACH 101
#define C_ECONNRESET  104
#define C_ENOTCONN    107
#define C_ETIMEDOUT   110
#define C_ECONNREFUSED 111

/* open() flags (like Linux) */
#define C_O_RDONLY  0
#define C_O_WRONLY  1
#define C_O_RDWR    2
#define C_O_CREAT   0x40
#define C_O_TRUNC   0x200
#define C_O_APPEND  0x400
#define C_O_DIRECTORY 0x10000

/* --- Colibri: the system ----------------------------------------------------- */
#define SYS_SYSINFO         508 /* (&info) */
#define SYS_PROCESSES       509 /* (&list, max) -> count */
#define SYS_KILL            510 /* (pid): end another program */
#define SYS_REBOOT          515 /* () restart -- needs sudo */
#define SYS_SUDO            516 /* (password, new password) -> 0 ok for 5 min, 1 no password yet, <0 no */
#define SYS_POWEROFF        517 /* () switch the PC off -- needs sudo */
#define SYS_CRASH           518 /* () crash the whole system on purpose (test) -- needs sudo */
#define SYS_PREF_GET        519 /* (key, &value, size) -> C_PREF_* type, <0 = not there */
#define SYS_PREF_SET        520 /* (key, type, &value, length): type 0 deletes; others' keys need sudo */
#define SYS_PREF_LIST       521 /* (index, &key[48]) -> type, <0 = no more */
#define SYS_NET_DEVICES     523 /* (&pairs, max) -> count: network cards (vendor|device<<16, class<<8>>8) */
#define SYS_NOTIFY          525 /* (&text, length) a note on the console and in the log, with the program's name */
#define SYS_NET_INFO        531 /* (CNetInfo *) */
#define SYS_DNS             532 /* (name, unsigned *ip, timeout ms) waits for the answer */
#define SYS_TCP_CONNECT     533 /* (ip, port, timeout ms) -> handle */
#define SYS_TCP_SEND        534 /* (h, buf, len) -> bytes taken (waits while the buffer is full) */
#define SYS_TCP_RECV        535 /* (h, buf, max, timeout ms) -> bytes, 0 = none in time, -1 = closed */
#define SYS_TCP_CLOSE       536 /* (h) */
#define SYS_HARDWARE        551 /* (CHwDevice *list, max) -> count: every device in the PC and its driver (device manager) */
#define SYS_RESET_PC        553 /* () sudo: erase everything of the user and restart -- like a new PC (does not return) */
#define SYS_HW_SENSORS      552 /* (CHwSensor *list, max) -> count: temperatures, battery, fans (device manager) */
#define SYS_SPAWN_EX        561 /* (CSpawn *): start a command with arguments, its input/output, sudo, folder */
#define SYS_SUDO_TICKET     562 /* (password or 0 or -1): only /system/bin/sudo -- see kernel/process.c */
#define SYS_USERS           563 /* (CUser *list, max) -> count: everyone who has an account on this PC */
#define SYS_USER_ADD        564 /* sudo: (name, password or 0, rights) */
#define SYS_USER_DELETE     565 /* sudo: (name, 1 = their files too) -- not the signed-in one, not the last with sudo */
#define SYS_USER_RIGHTS     566 /* sudo: (name, rights) */
#define SYS_USER_PASSWORD   567 /* sudo: (name, new password or 0 = none) -- your own: c_sudo(old, new) */
#define SYS_LOGIN           570 /* only /system/bin/login: (name, password) -> 0 signed in, >0 wait seconds, <0 no; (0, 0) signs out */
#define SYS_FIRST_USER      571 /* only /system/bin/login, only when there is no account yet: (name, password) */
#define SYS_GETRANDOM       318 /* (buf, len, flags) -> len: unguessable bytes (like Linux getrandom) */
#define SYS_DISK_INFO       560 /* (CDiskInfo *) the stick Colibri saves to (df) */
#define SYS_DEVICES         550 /* (what, &text, max): keyboards and mice the user checked -- see c_devices_* */
#define SYS_WIFI            538 /* (what, &text, max) -> length: 0 status, 1 scan, 2 networks, 3 connect (text in: "name\npassword"), 4 disconnect */
#define SYS_PING            537 /* (ip, timeout ms) -> round trip in ms */
#define SYS_POWER_LATER     526 /* (mode, seconds) sudo: 1 = switch off, 2 = restart after that time; 0 = cancel; -1 = seconds left (0 = nothing planned) */

/* types in the settings store (numbers are 8 bytes, int64) */
#define C_PREF_BOOL     1
#define C_PREF_INT      2
#define C_PREF_COLOR    3   /* 0xRRGGBB */
#define C_PREF_TEXT     4

/* Keys held with a key (input) */
#define MOD_SHIFT       1
#define MOD_CTRL        2
#define MOD_ALT         4


/* --- Network: firewall, tables, servers (kernel/net.c) ----------------------
   Two sides ("zones"): LOCAL = the network the device lives in (the servers
   on site), OUTSIDE = everything else (the SIM/LTE line, public WiFi).
   Rules are checked for NEW traffic coming in (a ping, a connection to a
   listening port, a UDP packet); answers to what this device started pass. */
#define SYS_NET_TABLE   572     /* (what, buf, max) -> count: C_NT_* below */
#define SYS_NET_CONFIG  573     /* (what, buf, count) netd or sudo: 1 = CFwRule[count], 2 = CNetConf */
#define SYS_TCP_LISTEN  574     /* (port, 0 = stop: handle) -> listen handle; ports < 1024 need sudo */
#define SYS_TCP_ACCEPT  575     /* (listen handle, timeout ms, unsigned peer[2]: ip, port) -> connection handle */
#define SYS_TCP_UNLISTEN 576    /* (listen handle) */
#define SYS_UDP_OPEN    577     /* (port, 0 = any) -> handle; ports < 1024 need sudo */
#define SYS_UDP_SEND    578     /* (handle, buf, len, ip | port << 32) -> len */
#define SYS_UDP_RECV    579     /* (handle, CUdpPacket *, timeout ms) -> length, 0 = nothing in time */
#define SYS_UDP_CLOSE   580     /* (handle) */
#define SYS_NET_PROBE   581     /* sudo: (0, ip, port) start -> id; (1, id) -> 0 waiting, 1 open/alive, 2 closed. port 0 = ping */
#define SYS_NLS         582     /* the lockdown: (0, CNlsStatus *) status; (1, reason) lock: sudo or a service;
                                   (2) unlock: the control service only; (3) new challenge: control service; (4) sudo: test */
#define SYS_SERIAL      583     /* (op, port 2..4, buf, len): 0 which ports (bits), 1 open (len = baud; modem service or sudo),
                                   2 read (no waiting), 3 write, 4 close */
#define SYS_NET_TUN     584     /* the modem service hands IP packets of the mobile network: (1, ip, peer, dns) up,
                                   (2) down, (3, buf, len) a packet came in, (4, buf, max) a packet to send out (0 = none) */
enum { C_NT_CONNS, C_NT_NEIGH, C_NT_RULES, C_NT_LOG, C_NT_CONF };

typedef struct {
    int locked, pad;
    unsigned long long since;       /* unix seconds */
    unsigned long long count;       /* lockdowns so far */
    char reason[96];
    unsigned char challenge[32];    /* this lockdown's question: owners sign it to unlock */
} CNlsStatus;
enum { C_ZONE_LOCAL, C_ZONE_OUTSIDE, C_ZONE_BOTH };

typedef struct {
    unsigned char allow;            /* 1 allow, 0 deny */
    unsigned char proto;            /* 0 any, 1 icmp (ping), 6 tcp, 17 udp */
    unsigned char zone;             /* C_ZONE_* */
    unsigned char pad;
    unsigned ip, mask;              /* from where (mask 0 = from anyone) */
    unsigned short port_lo, port_hi;    /* 0, 0 = every port */
} CFwRule;

typedef struct {
    unsigned char zone_cable, zone_wifi, zone_lte;      /* C_ZONE_LOCAL or C_ZONE_OUTSIDE */
    unsigned char allow_local, allow_outside;           /* when no rule matches: 1 allow, 0 deny */
    unsigned char stealth_local, stealth_outside;       /* 1 = never answer what is not allowed (no "closed") */
    unsigned char static_addr;                          /* 1 = the address below, 0 = ask the router (DHCP) */
    unsigned ip, mask, gateway, dns;                    /* dns 0 = the router's */
} CNetConf;

typedef struct {                    /* something tried to come in */
    unsigned long long when_ms;
    unsigned ip;
    unsigned short port;
    unsigned char proto, zone, allowed, pad[3];
} CFwEvent;

typedef struct {
    unsigned char kind;             /* 1 TCP connection, 2 TCP listening, 3 UDP */
    unsigned char state;            /* TCP: 1 connecting, 2 open, 3 closing, 4 ended, 5 being accepted */
    unsigned short lport, rport;
    unsigned rip;
    int pid;
    unsigned long long rx, tx;      /* bytes */
} CNetConn;

typedef struct { unsigned ip; unsigned char mac[6]; unsigned short pad; unsigned age_ms; } CNetNeigh;

typedef struct { unsigned ip; unsigned short port, len; unsigned char data[1472]; } CUdpPacket;

/* SYS_PING with a result: (ip, timeout ms, ttl (0 = 64), CPingResult *) */
typedef struct { int ms; unsigned from; int kind; } CPingResult;   /* kind 0 answer, 11 TTL ran out on the way, 3 cannot reach */

/* Network state (SYS_NET_INFO). Addresses: a.b.c.d = a<<24 | b<<16 | c<<8 | d */
typedef struct {
    int state;                  /* 0 no network card, 1 no cable, 2 getting an address, 3 connected */
    int wifi;                   /* 1 = the connection goes over WiFi (not a cable) */
    unsigned ip, mask, gateway, dns;
    unsigned char mac[6];
    char card[42];
    unsigned long long rx, tx;  /* packets received / sent */
    int zone;                   /* C_ZONE_LOCAL or C_ZONE_OUTSIDE: the side this card is on */
    unsigned long long blocked; /* things the firewall kept out */
    int lte;                    /* 1 = the connection goes over the mobile network (the modem) */
} CNetInfo;

/* WiFi for menus and Settings (SYS_WIFI 7 = status, 8 = networks, 9 = forget the saved network) */
typedef struct {
    char ssid[33];
    unsigned char secure;       /* 0 open, 1 password (WPA2), 2 cannot be joined (WPA3 only, ...) */
    unsigned char signal;       /* 0..100 */
    unsigned char channel;
} CWifiNet;
typedef struct {
    int card;                   /* 0 no WiFi card, 1 card off, 2 card on, 3 card broken (see why) */
    int state;                  /* 0 off, 1 ready, 2 looking, 3 connecting, 4 connected */
    int signal;                 /* 0..100 */
    char ssid[33];              /* the network it is in (or joining) */
    char saved[33];             /* the network Colibri joins by itself at start */
    int off;                    /* switched off by the user (does not join by itself) */
    char why[96];
} CWifiStatus;

/* Special keys (everything below is a Unicode character) */
enum {
    K_ESC = 0x100, K_ENTER, K_BACKSPACE, K_TAB, K_LEFT, K_RIGHT, K_UP, K_DOWN,
    K_DELETE, K_HOME, K_END, K_F1, K_F2, K_F3, K_F4, K_F5, K_F6, K_F7, K_F8, K_F9,
    K_F10, K_F11, K_F12, K_PAGE_UP, K_PAGE_DOWN
};

typedef struct {
    unsigned long long mem_total, mem_free;
    unsigned long long uptime_ms;
    int screen_w, screen_h;
    int processes;
    char cpu[49];
    char version[16];
} CSysInfo;

typedef struct {
    int pid;
    int state;              /* 1 running/ready, 2 waiting */
    unsigned long long memory;      /* bytes */
    unsigned long long cpu_ms;
    char name[32];
    char user[32];          /* whose it is; "system" for the services */
    int remote;             /* started over SSH */
} CProcess;

/* The stick Colibri saves to (SYS_DISK_INFO) */
typedef struct {
    int found;                  /* a stick (USB disk) was found */
    int saving;                 /* FAT32 with a COLIBRI folder: changes are saved */
    int unsaved;                /* some changes are not on the stick yet */
    unsigned block, cluster;    /* bytes per block / per cluster */
    unsigned long long total, free;   /* bytes; free = ~0 if unknown */
} CDiskInfo;

/* the device manager (SYS_HARDWARE) */
enum { C_HW_DISPLAY = 1, C_HW_NETWORK, C_HW_WIFI, C_HW_USB, C_HW_INPUT, C_HW_STORAGE, C_HW_SOUND,
       C_HW_BLUETOOTH, C_HW_CAMERA, C_HW_OTHER, C_HW_SYSTEM };
enum { C_HW_WORKS = 1,      /* a driver runs it */
       C_HW_PARTLY,         /* works a little (e.g. picture without graphics driver) */
       C_HW_READY,          /* driver is there, not started yet */
       C_HW_PROBLEM,        /* driver is there, but it failed */
       C_HW_BLOCKED,        /* switched off on purpose */
       C_HW_NO_DRIVER,      /* Colibri has no driver for it yet */
       C_HW_NOT_NEEDED };   /* needs no driver */
typedef struct {
    int kind, state;
    int vendor, device;
    char where[16];         /* "PCI 00:14.0", "USB 3" */
    char name[48];
    char driver[64];
} CHwDevice;

/* sensors (SYS_HW_SENSORS): everything a PC measures about itself */
enum { C_SENSOR_TEMP = 1,   /* value in 1/10 degrees Celsius */
       C_SENSOR_BATTERY,    /* value in percent */
       C_SENSOR_FAN };      /* value in turns per minute */
typedef struct {
    int kind;
    int value;
    int hot;                /* temperature: from here it is too hot (1/10 degrees), 0 = unknown */
    char name[32];          /* "Processor" */
    char device[48];        /* "AMD Ryzen 5 7600X 6-Core Processor" */
} CHwSensor;

/* Starting a command (SYS_SPAWN_EX). fd_in/out/err: files of the starter that
   become the command's 0, 1, 2 (-1: none -- reading gives nothing, writing
   goes to the system log). */
enum { C_SPAWN_SUDO = 1 };              /* the starter's sudo goes along (only while it has it) */
typedef struct {
    const char *path;
    const char *const *argv;
    int argc;
    int fd_in, fd_out, fd_err;
    int flags;
    const char *cwd;                    /* 0 = the starter's folder */
} CSpawn;

/* Users (kernel/users.c). Rights: */
enum { C_RIGHT_SUDO = 1,                /* may use sudo: apps, system, users */
       C_RIGHT_LOGIN = 2 };             /* may sign in (off = account switched off) */
typedef struct {
    char name[32];
    unsigned rights;
    int has_password;
    int current;                        /* 1 = signed in now */
    int reserved;
} CUser;

