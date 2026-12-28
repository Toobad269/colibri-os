/* Colibri Lite -- what the parts of the kernel know about each other. */
#pragma once
#include "base.h"
#include "../sdk/abi.h"

/* What boot.c brings along from the firmware */
typedef struct {
    u64 fb_addr;                /* framebuffer address */
    u64 fb_size;
    int width, height, pitch;   /* pitch = pixels per line */
    int bgr;                    /* 1 = pixels are stored blue-green-red */
    u8 *mmap;                   /* firmware memory map */
    u64 mmap_size, desc_size;
    u64 rsdp;                   /* ACPI tables (for later) */
    struct StickFile *files;    /* everything from \COLIBRI on the stick */
    int file_count;
    int native;                 /* screen mode = the monitor's own resolution (from EDID) */
    u32 edid_w, edid_h;         /* what the monitor said, if no mode matched */
    u8 *rescue;                 /* \EFI\BOOT\RESCUE.PAK: copy of the system apps (F8: restore) */
    u64 rescue_size;
} BootInfo;

/* A file from the stick, loaded into memory at boot */
typedef struct StickFile {
    char path[160];             /* e.g. "/apps/calculator/program" */
    u8 *data;
    u64 size;
    int is_dir;
} StickFile;

void kernel_main(BootInfo *info);
void panic_screen_ready(void);    /* panic.c: from now on the crash screen may draw */

/* cpu.c: segments, interrupts, timer */
void cpu_init(void);
void interrupts_init(void);
void timer_init(int hz);
typedef void (*IrqHandler)(void);
void irq_set(int irq, IrqHandler h);
void irq_unmask(int irq);
extern char cpu_name[49];
void sleep_ms(u64 ms);
u64 time_ms(void);               /* also with interrupts off */
void delay_ms(u64 ms);           /* busy wait */
void tss_set_rsp0(u64 rsp);

/* The processor's part of running programs (kernel/arch/<processor>/cpu.c) */
void arch_processes_init(u8 *fpu_template);    /* floating point on, system call entry; fpu_template: 512 bytes */
void arch_first_frame(Frame *f, u64 pc, u64 sp, int user);   /* a fresh state: as if just interrupted */
void arch_set_kernel_stack(u64 top);            /* where the next system call / interrupt of a program lands */
void arch_switch(u8 *prev_fpu, u8 *next_fpu, u64 *next_tables);   /* other process: registers, page tables (0 = same) */

/* memory.c: physical memory, page tables, kernel heap */
void memory_init(BootInfo *info);
void memory_release_boot_services(BootInfo *info);
u64 page_alloc(void);
u64 pages_alloc(u64 count);                 /* contiguous */
void pages_free(u64 addr, u64 count);
void *dma_alloc(int pages);                 /* zeroed memory a device reads and writes (Pi 5: uncached) */
void dma_free(void *p, int pages);
extern u64 dma_bus_offset;                  /* the device sees memory at address + this (Pi 5's RP1: 64 GB) */
void *kmalloc(u64 size);
u64 memory_total(void);
u64 memory_free(void);
void map_range(u64 addr, u64 size, int write_combining);
u64 *kernel_pml4(void);

/* gfx.c: drawing at full resolution with true colour */
#include "gfx.h"

/* input.c: keyboard and mouse (PS/2) */
enum { IN_KEY = 1, IN_MOUSE = 2 };
#define K_SUPER 0x120           /* Windows key: start panel */
typedef struct {
    int type;
    int key;                    /* Unicode character or K_... */
    int ctrl, alt, shift;
    int dx, dy, buttons, wheel; /* mouse */
} InputEvent;
int input_init(void);           /* bit 0 = keyboard present, bit 1 = mouse present */
int input_poll(InputEvent *e);
void input_poll_hardware(void);    /* with interrupts off */
void input_scancode(int byte);     /* a PS/2 set-1 scancode byte (also from USB keyboards) */
void input_f8(int down);
int input_f8_held_ms(void);
void input_mouse_event(int dx, int dy, int buttons, int wheel);
void input_key_event(int key, int ctrl, int alt, int shift);   /* a key that came another way */
int input_pending(void);
/* one part on the PCI bus, as the device manager (hardware.c) saw it at start */
typedef struct {
    u8 bus, dev, fn, rev;
    u16 vendor, device;
    u32 cls;                /* class << 16 | subclass << 8 | interface, e.g. 0x0C0330 = USB 3 */
    u32 subsystem;
    i8 driver;              /* index in the driver table, -1 = none */
    i8 started;             /* 1 = running, 0 = not (yet), -1 = failed */
} HwPci;

/* usb.c: our own USB driver */
u32 pci_read(int bus, int dev, int fn, int off);   /* PCI configuration space (PC: ports; QEMU virt: ECAM) */
void pci_write(int bus, int dev, int fn, int off, u32 v);
void usb_add_controller(const HwPci *p);   /* the device manager hands over a USB 3 controller */
int usb_controllers(void);         /* how many were taken over */
void usb_add_mmio(u64 base);
void net_add_cable(const char *name, const u8 *mac, int (*send)(const void *, int), int (*recv)(u8 *), int (*link)(void));       /* ... or one without PCI, at a known address (Pi 5) */
int usb_init(void);                /* then: wait for the devices; 0 = no controller */
int usb_poll(void);                /* 1 = something happened */
void usb_service(void);            /* plugged in / out (kernel loop) */
void usb_trust_answer(int yes);
void console_notice(const char *text);
void console_keyboard_check(const char *code, int wrong);   /* console.c: the check screen (code 0 = done) */
void usb_trust_remind(void);              /* usb.c: show the keyboard code again */   /* console.c: on the screen, not in the log */
int usb_devices_syscall(int what, char *out, int max, int allowed);
int net_debug_text(char *out, int max, int n);
int usb_list(char *out, int max);
/* hardware.c: the device manager -- the one way to everything that is hardware
   (except memory, processor and graphics card themselves). It reads the PCI
   list once at start, hands each part to the driver that wants it, and gives
   the sensors (temperature ...) to everyone who asks. */
void hardware_start(void);                    /* at start: read the PCI list, start the drivers */
int hardware_pci_count(void);
const HwPci *hardware_pci(int i);
int hardware_list(CHwDevice *out, int max);
int hardware_sensors(CHwSensor *out, int max);
void hardware_service(void);
/* the storage fat.c saves on (PC: USB stick, Pi: SD card) -- arch/<processor>/ */
int blk_find(int nth);             /* index, -1 = none */
int blk_read(int id, u64 lba, u32 count, void *buf);
int blk_write(int id, u64 lba, u32 count, const void *buf);
u32 blk_size(int id);
void boot_files_load(void);        /* at start, before fat_init: files the processor's way (Pi: SD card) */
int usb_disk_find(int nth);        /* USB sticks: index, -1 = none */
int usb_disk_read(int id, u64 lba, u32 count, void *buf);
int usb_disk_write(int id, u64 lba, u32 count, const void *buf);
u32 usb_disk_block_size(int id);

/* rescue.c: the emergency console */
int rescue_console(int crashed);   /* 2 = "repair" was chosen after a crash */
void rescue_crash_info(const char *reason, u64 rip, int culprit, const char *culprit_name);

/* base.c: the clock on the mainboard */
typedef struct { int year, month, day, hour, minute, second; } Time;
void rtc_read(Time *t);
int rtc_kept(void);                /* 1 = a clock that runs without power (PC), 0 = Pi without battery */
void rtc_set_floor(i64 utc);       /* Pi: the clock starts from the last known time */
void clock_boot(void);             /* prefs.c: after the settings are loaded */
void clock_service(void);
int clock_set_checked(i64 utc, int by_service);   /* 0 = set, -1 = refused (a jump) */         /* the PC's own clock, as it is */
/* The time to show: the PC clock moved into the chosen time zone (prefs
   system.clock_utc, system.tz_minutes, system.tz_dst: 0 none, 1 EU, 2 USA) */
void clock_read(Time *t);                    /* local time */
i64 clock_utc(void);                         /* seconds since 1970, UTC */
void clock_set_utc(i64 utc);                 /* ntp / date: remembers how far the PC clock is off */
i64 time_seconds(const Time *t);              /* seconds since 1970 */
void seconds_time(i64 s, Time *t);
int weekday(const Time *t);                   /* 0 = Sunday */

/* base.c: serial port for the log */
void serial_init(void);
void serial_putc(char c);
const u8 *arch_kernel_code(u64 *len);    /* where the kernel's code lies (nls.c watches it) */
int arch_chip_secret(u8 *out, int max);   /* the chip's secret for the vault: bytes, 0 = none */
int arch_power_button(void);            /* 1 once per press of the power button, 0 = none or no button */

void reboot(void);

/* files.c: files in memory */
typedef struct Node {
    char name[64];
    int is_dir;
    u8 *data;
    u64 size, capacity;         /* capacity = owned bytes (whole pages); 0 = data lives in stick memory */
    int dirty;                  /* changed: still has to be saved to the stick (fat.c) */
    int sealed;                 /* vault.c: 1 = encrypted, the vault is closed; 2 = ignored (changed or put there from outside) */
    int opens;                  /* programs that have it open (vault.c keeps it encrypted while 0) */
    int from_boot;              /* Pi: from the signed boot.img -- trusted, plain, never replaced from the card */
    struct Node *parent, *child, *next;
} Node;
void files_init(BootInfo *info);
void vault_node_open(Node *k);      /* vault.c: plain text in memory, for a moment */
void vault_reseal_idle(void);
void sudo_service(void);           /* sudo.c: saves what is left of a password wait */       /* vault.c: encrypt again what nobody uses (every 2 s) */
int node_rename(Node *k, const char *to);   /* mv: 0 or -C_E... */
/* fat.c: saving to the stick */
extern int fat_on;
void fat_init(void);
void fat_changed(Node *n);
void fat_deleted(Node *n);
int fat_flush(void);               /* save everything now; 0 = ok */
void fat_service(void);            /* from the kernel loop */
Node *node_find(const char *path);
Node *node_create(const char *path, int is_dir);
int node_delete(Node *n);
int node_write(Node *n, u64 pos, const u8 *src, u64 len);
void node_truncate(Node *n, u64 size);
Node *node_root(void);
void files_changed(Node *n);

/* acpi.c, sudo.c */
extern u64 acpi_rsdp;
void acpi_poweroff(void);
void sha256(const u8 *data, u64 n, u8 out[32]);
i64 sudo_call(u64 *until, const char *pw, const char *new_pw, int me);
int sudo_has_password(void);
void system_reset(void);            /* reset.c: erase everything of the user, restart (does not return) */
int sudo_check(const char *pw);     /* a sudo password: 1 right, 0 wrong, -1 wait, -2 locked (10 wrong) */
int sudo_check_user(int user, const char *pw);   /* lock screen: that user's password, same answers */
void pw_fingerprint(const u8 salt[16], const char *pw, u8 out[32]);
/* users.c */
void users_init(void);
void users_ensure(void);
int vault_lost(const char *path);                 /* a required file the owners let go (vault.c) */
void vault_lost_done(const char *path);
int users_count(void);
int users_current(void);
const char *users_name(int i);
u32 users_rights(int i);
int users_has_pw(int i);
int users_find(const char *name);
int users_sudo_protected(void);
int users_sudo_password(int me, const char *pw);
int users_login_password(int i, const char *pw);
void users_set_own_password(int me, const char *pw);
i64 users_add(const char *name, const char *pw, u32 rights);
i64 users_delete(const char *name, int files_too);
i64 users_set_rights(const char *name, u32 rights);
i64 users_set_password(const char *name, const char *pw);
void users_translate(char *path, int max, int user);   /* /documents -> /users/NAME/documents */
int users_denied(const char *path, int sudo, int user); /* another user's folder: 1 */
int users_remote_check(const char *name, const char *pw);  /* SSH: password -> user, <0 no */
int users_may_sign_in(const char *name);                 /* SSH key checked: -> user, <0 no */
i64 users_list(CUser *out, int max, int me);
void run_autostart(void);
void process_kill_all_programs(void);
int process_user(int pid);        /* who started it (users.c index), -1 unknown */
int sudo_rescue_check(const char *pw);   /* emergency console when locked: 1 right, 0 wrong, -2 no tries left */
int sudo_fails(void);
void sudo_note_wrong(void);
int sudo_locked_out(void);
int sudo_rescue_tries_left(void);
i64 sudo_wait_seconds(void);
int net_devices(u32 *out, int max); /* network cards found: pairs (vendor | device << 16, class) */

/* process.c: programs */
void processes_init(void);
int process_start(const char *path);
int process_start_with(const char *path, const char *arg);
int process_start_args(const char *path, int argc, const char *const *argv, const void *setup);   /* setup: StartSetup (process.c) or 0 */
typedef struct Pipe Pipe;
int process_start_on(const char *path, int argc, const char *const *argv, Pipe *pin, Pipe *pout);
int process_interrupt(int leader);
void process_sudo_forever(int pid);
void process_kill_all_but_services(void);
/* serial.c: COM2..4 for the modem */
/* serialports.c: serial ports for programs (modem). A driver fills in a SerialDriver
   and calls serial_port_add() -- that is all (docs/MODEM.md). */
typedef struct {
    const char *name;                   /* "COM2", "HAT UART", "USB modem" */
    void *ctx;                          /* the driver's own: handed back to it */
    void (*setup)(void *ctx, int baud); /* open: speed, 8N1 */
    int (*rx)(void *ctx);               /* one byte that came in, -1 = none (timer interrupt: no waiting) */
    void (*tx)(void *ctx, u8 c);        /* send one byte (may wait a little) */
} SerialDriver;
int serial_port_add(const SerialDriver *d);   /* its number (2, 3 ...), -1 = full */
void serial_ports_init(void);
void serial_poll(void);
i64 serial_syscall(int pid, int allowed, int op, int port, u8 *buf, int len);
int arch_gpio(int op, int pin, int val);                        /* the header pins (Pi 5), else -C_ENODEV */
int arch_i2c(int addr, const u8 *w, int wl, u8 *r, int rl);
void serial_process_gone(int pid);
i64 net_tun_syscall(int pid, int op, u64 a, u64 b, u64 c);
/* nls.c: the lockdown */
u64 clock_unix(void);
/* crash.c: crash reports in /system/crashes (config/colibri.conf crash_*) */
int arch_chip_status(void);          /* bit 1: chip secret there, bit 2: can burn one */
int arch_chip_burn(void);            /* burn a new random chip secret (OTP): 0 = done, FOREVER */
int crash_report(const char *kind, const char *who, int user, const char *what, u64 pc, u64 addr);
void crash_kernel(const char *what, u64 pc, u64 addr, void (*say)(const char *line));
void nls_init(void);
/* integrity.c: only programs from the signed list (or signed by a listed signer) run */
void integrity_init(void);
void integrity_service(void);
int integrity_program_ok(const char *path, Node *node);   /* 0 = may start, else -C_EKEYREJECTED */
int integrity_protected(const char *path);               /* listed program, the list, or a folder above */
u64 integrity_release(void);                           /* the list's version (A.B.C.D packed), 0 = none */
int integrity_vault_policy(void);                        /* the signed rules: vault on (1) or off (0) */
int integrity_chip_policy(void);                         /* use the chip's secret (1) or not */
int integrity_vault_plain_extra(const char *lower_path); /* "plain PATH" lines from the rules */
/* vault.c: files on the stick encrypted; the key in the chip and split among the owners */
int net_capture_syscall(int pid, int op, u8 *buf, int max);   /* net.c: capture (like tcpdump) */
void vault_init(void);
void vault_seal(void);
void vault_require(const char *path);   /* this file must be there from now on (else lockdown) */
int vault_requires(const char *path);
void vault_forget_required(void);
void vault_deleted(const char *path);   /* a file or folder goes: its last copy must not open again */
int path_is_secret(const char *p);
int node_is_secret(Node *n);            /* ... by its real path ("/apps/../system/x" is no way around) */
Node *node_find_trusted(const char *path);
void vault_lockdown_count(void);        /* armed: count the lockdown in the chip */
int arch_chip_count(void);              /* lockdowns counted in the chip; -1 = cannot */
int arch_chip_count_add(void);          /* burn one more: 0 = done (FOREVER) */
int vault_unseal(void);
int vault_on(void);
int vault_plain(const char *path);
int vault_write_plan(Node *k, const char *path, int *encrypt);
u8 *vault_encrypt(const char *path, const u8 *data, u64 size, u64 *out_size, u64 *out_pages);
int vault_set_owners(int needs, int n, const CVaultOwner *list);
int vault_get_part(const char *name, u8 out[81]);
int vault_give_part(const char *name, const u8 part[33]);
void vault_forget_parts(void);
void vault_status(CVaultStatus *s);
void nls_service(void);
int nls_locked(void);
const char *nls_reason(void);
void nls_lock(const char *reason);
void nls_unlock(void);
void nls_new_challenge(void);
void nls_test_tamper(void);
void nls_status(CNlsStatus *s);
void console_nls_changed(void);
struct Process;
int process_is_service(struct Process *p);
int process_alive(int pid);
void process_kill(int pid, const char *reason);
void process_reap(void);
Frame *schedule(Frame *f);
Frame *syscall_dispatch(Frame *f);
int user_fault(Frame *f);
void kernel_wait(u64 until);
void kernel_wake(void);
int process_count(void);
extern const char *const service_programs[];   /* process.c: the services, 0 at the end */
int process_list(CProcess *list, int max);
extern int current_pid;
u64 user_map(u64 *pml4, u64 virt, u64 pages, int executable);
u64 user_unmap(u64 *pml4, u64 virt, u64 pages);
int process_current(char *name, int max);   /* running program, 0 = kernel */
void scheduler_start(void);       /* cpu.c: timer interrupt may now switch processes */
int schedule_needed(void);        /* process.c */

/* crypto.c */
int crypto_selftest(void);                     /* known answers; 0 = all right */
void random_stir(const void *extra, u64 n);   /* crypto.c: mix in (key timing etc.) */
void random_bytes(void *out, u64 n);          /* unguessable bytes (keys, salts) */
int pw_argon2(const u8 salt[16], const char *pw, u8 out[32]);   /* 0 ok, -1 no memory */
#define PW_MIN CFG_PASSWORD_MIN_LENGTH        /* shortest password (config/colibri.conf) */
i64 users_sign_in(const char *name, const char *pw);   /* 0 in, >0 wait seconds, <0 no */
void users_sign_out(void);
int users_signed_in(void);
i64 users_first(const char *name, const char *pw, int by_owners);     /* the very first account (login, first start) */
extern int crypto_ok;
/* console.c: the text screen, the shell, the services */
void console_init(void);
void console_loop(void);
/* prefs.c: the settings store (/system/settings.db) */
void prefs_load(void);
int prefs_get(const char *key, int *type, void *out, int max);
i64 prefs_get_int(const char *key, i64 fallback);
int prefs_set(const char *key, int type, const void *value, int len);
void prefs_set_int(const char *key, int type, i64 value);
int prefs_entry(int index, char *key, int *type);
void prefs_reset(void);
i64 prefs_syscall_get(const char *proc, const char *key, void *buf, int max);
i64 prefs_syscall_set(const char *proc, int sudo, const char *key, int type, const void *buf, int len);
void toast(const char *text);
/* network (net.c) */
void net_init(void);
void net_service(void);
void net_use_wifi(const char *name, const u8 *mac, int (*send)(const void *, int), int (*recv)(u8 *), int (*link)(void));
int net_cable_up(void);
void wifi_service(void);                                     /* wifi.c */
int wifi_syscall(int what, char *buf, int max);
void module_catch(Frame *f);                 /* module.c: a crash inside a driver module */
int net_busy(void);
void net_info(CNetInfo *o);
int net_dns(const char *name, u32 *ip);
int net_ping_start(u32 ip, int ttl);
int net_ping_result(int seq, u32 *from, int *kind);
int net_probe_start(int pid, u32 ip, int port);
int net_probe_result(int pid, int n);
int net_tcp_listen(int pid, int port);
int net_tcp_accept(int pid, int l, u32 *ip, int *port);
void net_tcp_unlisten(int pid, int l);
int net_udp_open(int pid, int port);
int net_udp_send(int pid, int h, u32 ip, int port, const u8 *data, int len);
int net_udp_recv(int pid, int h, CUdpPacket *out);
void net_udp_close(int pid, int h);
int net_table(int what, void *buf, int max);
int net_config(int what, const void *buf, int count);
int net_tcp_open(int pid, u32 ip, int port);
int net_tcp_status(int pid, int h);
int net_tcp_send(int pid, int h, const u8 *data, int len);
int net_tcp_recv(int pid, int h, u8 *out, int max);
void net_tcp_close(int pid, int h);
void net_process_gone(int pid);
void notify_from_program(const char *program_path, const char *name, const char *text);
int console_power_later(int mode, int seconds);
void console_set_devices(int devices);
void console_redraw_all(void);

/* guard.c: crash protection -- crash report, hardware errors, watchdog, self-tests */
typedef void (*GuardSay)(const char *line);
typedef int (*GuardBusy)(int percent);      /* show progress; 1 = stop (Esc) */
void guard_init(void);                      /* machine checks on (right after the IDT) */
void guard_boot(void);                      /* after files_init: bad memory pages, function names */
void guard_heartbeat(void);                 /* the kernel loop is alive (compositor loop) */
void guard_pet(void);                       /* long legit work: "not frozen" */
int guard_tick(Frame *f);                   /* timer interrupt: the watchdog; 1 = repaired, schedule */
int guard_msr_fault(Frame *f);              /* a probed MSR is missing: skip it */
void guard_hw_fault(Frame *f);              /* machine check (18) / NMI (2): what broke */
const char *guard_hw_reason(void);          /* 0 = this is no hardware crash */
const char *guard_hw_text(void);
void guard_where(u64 addr, char *out, int max);
void guard_nested_fault(void);              /* a fault inside the crash screen's own work */
void guard_report_make(const char *reason, Frame *f, int culprit, const char *culprit_name);
const char *guard_report(int *len);
int guard_report_save(void);                /* 0 = saved in /system/crashes */
const char *guard_report_name(void);
int guard_simulate(int kind, const char *who);
void guard_test(const char *what, GuardSay out, GuardBusy busy);
int guard_disk_info(CDiskInfo *o);
void guard_status(GuardSay out);
