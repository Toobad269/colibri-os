/* Colibri Lite -- what the Pi does not have yet. Each of these answers
   "nothing there" until its part is ported (docs/PI5.md has the plan). */
#include "kernel.h"


/* ACPI is a PC thing: the Pi has a device tree (fdt.c) */
u64 acpi_rsdp;

/* guard.c: crash report, machine checks, watchdog -- x86 for now */
void guard_init(void) {}
void guard_boot(void) {}
void guard_heartbeat(void) {}
void guard_pet(void) {}
int guard_tick(Frame *f) { return 0; }
int guard_simulate(int kind, const char *who) { return -C_ENOSYS; }
void guard_where(u64 addr, char *out, int max) { format(out, max, "%p", addr); }
void module_catch(Frame *f) {}
/* what the emergency console asks guard.c (crash report, hardware tests): not on the Pi yet */
const char *guard_hw_reason(void) { return 0; }
const char *guard_hw_text(void) { return 0; }
const char *guard_report(int *len) { *len = 0; return ""; }
int guard_report_save(void) { return -1; }
const char *guard_report_name(void) { return "-"; }
void guard_test(const char *what, GuardSay out, GuardBusy busy) { (void)what; (void)busy; out("  Hardware tests are not on the Raspberry Pi yet."); }
void guard_status(GuardSay out) { out("  Crash report, watchdog and machine checks: not on the Raspberry Pi yet."); }

/* hardware.c: the device manager -- on the Pi only USB so far (rp1.c finds it) */
void thermal_service(void);
int thermal_sensors(CHwSensor *out, int max);
void hardware_service(void) { thermal_service(); }        /* thermal.c: temperature and fan */
int hardware_list(CHwDevice *out, int max) { return 0; }
int hardware_sensors(CHwSensor *out, int max) { return thermal_sensors(out, max); }
int gpu_syscall(int what, char *user_out, int max, int sudo) { return -C_ENOSYS; }
int wifi_syscall(int what, char *buf, int max) { return -C_ENOSYS; }


/* serial ports for programs (modem): kernel/serialports.c does it all; a Pi driver
   (RP1 UART on the 40-pin header, or a USB modem) calls serial_port_add() -- docs/MODEM.md */
void serial_ports_init(void) {}

/* network cards found (hardware.c lists PCI): none yet */
int net_devices(u32 *out, int max) { return 0; }

/* WiFi (wifi.c, the Intel card driver): PCs only */
void wifi_service(void) {}
