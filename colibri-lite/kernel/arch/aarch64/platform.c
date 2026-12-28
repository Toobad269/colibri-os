/* Colibri Lite -- small parts on ARM64 boards:
   - the serial port (PL011): the log goes out, and for now the keys come in
     from it (a terminal on the other end; QEMU: the run script). On the
     Pi 5 it is the 3-pin "UART" connector between the two HDMI sockets.
   - the clock: QEMU has a PL031 clock chip; the Pi 5's clock (in its power
     chip) is read through the firmware -- that comes later, until then the
     time starts at a fixed date.
   - switching off and restarting: PSCI, the firmware's standard interface. */
#include "kernel.h"

int fdt_stdout(void);
int fdt_find_compatible(const char *what, int from);
int fdt_is_compatible(int node, const char *what);
int fdt_reg(int node, int nr, u64 *addr, u64 *size);
int fdt_path(const char *path);
const u8 *fdt_prop(int node, const char *name, int *len);

/* --- Serial port (PL011) ------------------------------------------------- */
static u64 uart;
#define UART_DR   0x00
#define UART_FR   0x18                  /* bit 4: nothing received, bit 5: send buffer full */
#define UART_IBRD 0x24
#define UART_FBRD 0x28
#define UART_LCRH 0x2C
#define UART_CR   0x30
#define UART_IMSC 0x38

void serial_early(void) {
    int n = fdt_stdout();
    u64 size;
    if (n < 0 || !fdt_is_compatible(n, "arm,pl011")) n = fdt_find_compatible("arm,pl011", -1);
    if (n < 0 || !fdt_reg(n, 0, &uart, &size)) { uart = 0; return; }
    if (!mmio_read32(uart + UART_IBRD)) {        /* nobody set it up: 115200 baud from a 48 MHz clock */
        mmio_write32(uart + UART_CR, 0);
        mmio_write32(uart + UART_IBRD, 26);
        mmio_write32(uart + UART_FBRD, 3);
        mmio_write32(uart + UART_LCRH, 0x70);   /* 8 bits, FIFO on */
    }
    mmio_write32(uart + UART_IMSC, 0);           /* no interrupts: the timer asks it 1000 times a second */
    mmio_write32(uart + UART_CR, mmio_read32(uart + UART_CR) | 0x301);   /* on, send, receive */
}

void serial_init(void) {}                       /* (already done in boot.c) */

void serial_putc(char c) {
    int i;
    if (!uart) return;
    for (i = 0; i < 100000 && (mmio_read32(uart + UART_FR) & 0x20); i++) ;
    mmio_write32(uart + UART_DR, (u8)c);
}

/* Bytes from a terminal -> keys. Enter is \r, Backspace 127, Ctrl+A..Z are
   1..26, arrows are ESC [ A..D, umlauts come as UTF-8. */
static int uk_state, uk_utf_left;
static u32 uk_utf;

static void uart_byte(u8 b) {
    if (uk_state == 1) {                        /* after ESC */
        if (b == '[' || b == 'O') { uk_state = 2; return; }
        uk_state = 0;
        input_key_event(K_ESC, 0, 0, 0);
    }
    if (uk_state == 2) {                        /* ESC [ ... */
        int k = 0;
        if (b >= '0' && b <= '9') { uk_state = 3 + (b - '0'); return; }
        uk_state = 0;
        switch (b) {
        case 'A': k = K_UP; break;
        case 'B': k = K_DOWN; break;
        case 'C': k = K_RIGHT; break;
        case 'D': k = K_LEFT; break;
        case 'H': k = K_HOME; break;
        case 'F': k = K_END; break;
        }
        if (k) input_key_event(k, 0, 0, 0);
        return;
    }
    if (uk_state >= 3) {                        /* ESC [ 3 ~ and friends */
        int n = uk_state - 3, k = 0;
        uk_state = 0;
        if (b != '~') return;
        if (n == 3) k = K_DELETE;
        else if (n == 5) k = K_PAGE_UP;
        else if (n == 6) k = K_PAGE_DOWN;
        else if (n == 1) k = K_HOME;
        else if (n == 4) k = K_END;
        if (k) input_key_event(k, 0, 0, 0);
        return;
    }
    if (uk_utf_left) {
        uk_utf = uk_utf << 6 | (b & 63);
        if (--uk_utf_left == 0) input_key_event((int)uk_utf, 0, 0, 0);
        return;
    }
    if (b >= 0xC0) { uk_utf_left = b >= 0xF0 ? 3 : b >= 0xE0 ? 2 : 1; uk_utf = b & (b >= 0xF0 ? 7 : b >= 0xE0 ? 15 : 31); return; }
    if (b >= 0x80) return;
    if (b == 27) { uk_state = 1; return; }
    if (b == '\r' || b == '\n') input_key_event(K_ENTER, 0, 0, 0);
    else if (b == 127 || b == 8) input_key_event(K_BACKSPACE, 0, 0, 0);
    else if (b == '\t') input_key_event(K_TAB, 0, 0, 0);
    else if (b >= 1 && b <= 26) input_key_event('a' + b - 1, 1, 0, 0);   /* Ctrl+letter */
    else if (b >= 32) input_key_event(b, 0, 0, 0);
}

void uart_poll_input(void) {
    int i;
    if (!uart) return;
    for (i = 0; i < 64 && !(mmio_read32(uart + UART_FR) & 0x10); i++) {
        u8 b = mmio_read32(uart + UART_DR) & 0xFF;
        random_stir(&b, 1);
        uart_byte(b);
    }
    if (uk_state == 1 && (mmio_read32(uart + UART_FR) & 0x10)) { uk_state = 0; input_key_event(K_ESC, 0, 0, 0); }   /* ESC alone */
}

/* keys: bit 0 = a keyboard (here: the serial port) is there */
int input_init(void) { return uart ? 1 : 0; }
void input_poll_hardware(void) { uart_poll_input(); usb_poll(); }   /* also with interrupts off (emergency console) */

/* --- Clock ------------------------------------------------------------- */
static u64 rtc = 1;
static i64 rtc_floor = 1767225600;              /* 1 January 2026 */
void rtc_set_floor(i64 utc) { if (utc > rtc_floor) rtc_floor = utc - (i64)(time_ms() / 1000); }
void rtc_read(Time *t) {
    if (rtc == 1) {
        int n = fdt_find_compatible("arm,pl031", -1);
        u64 size;
        if (n < 0 || !fdt_reg(n, 0, &rtc, &size)) rtc = 0;
    }
    if (rtc) { seconds_time((i64)mmio_read32(rtc), t); return; }
    /* no clock that runs without power (Pi 5 without its battery): the last time Colibri
       knew (prefs.c clock_boot) plus the time since start -- never earlier than that */
    seconds_time(rtc_floor + (i64)(time_ms() / 1000), t);
}
int rtc_kept(void) { Time t; rtc_read(&t); return rtc != 0; }   /* 1 = a clock that keeps running */

/* --- Off and restart through PSCI ------------------------------------------ */
static u64 psci_call(u64 fn) {
    int len, n = fdt_path("/psci");
    const u8 *m = fdt_prop(n, "method", &len);
    register u64 x0 __asm__("x0") = fn;
    if (m && m[0] == 'h') __asm__ volatile("hvc #0" : "+r"(x0) :: "x1", "x2", "x3", "memory");
    else __asm__ volatile("smc #0" : "+r"(x0) :: "x1", "x2", "x3", "memory");
    return x0;
}

void reboot(void) {
    cli();
    psci_call(0x84000009);                      /* SYSTEM_RESET */
    halt_forever();
}

void acpi_poweroff(void) {
    cli();
    psci_call(0x84000008);                      /* SYSTEM_OFF */
    halt_forever();
}

/* --- the chip's secret (vault.c) -------------------------------------------
   The Pi 5 keeps a 256-bit device secret in its OTP ("private key" rows), read
   through the firmware mailbox. Not read yet (docs/PI5.md): until then the
   vault works without the chip -- the owners open it after every start. */
/* the vault's chip secret: the Pi 5's OTP private key (screen.c, through the firmware) */
int pi_otp_key(u8 out[32]);
int pi_otp_burn(void);
int arch_chip_status(void) {
    u8 k[32];
    int have = pi_otp_key(k);
    crypto_wipe(k, 32);
    return (have ? 1 : 0) | (fdt_find_compatible("brcm,bcm2835-mbox", -1) >= 0 ? 2 : 0);
}
int arch_chip_burn(void) { return pi_otp_burn(); }
int arch_chip_secret(u8 *out, int max) {
    u8 k[32];
    int n;
    if (max < 32 || !pi_otp_key(k)) return 0;
    for (n = 0; n < 32; n++) out[n] = k[n];
    for (n = 0; n < 32; n++) ((volatile u8 *)k)[n] = 0;
    return 32;
}

/* --- the kernel's own code (nls.c watches it): from the linker (kernel.ld) --- */
const u8 *arch_kernel_code(u64 *len) {
    extern char _text_start[], _text_end[];
    *len = (u64)(_text_end - _text_start);
    return (const u8 *)_text_start;
}
