/* The PC's serial ports for programs: COM2, COM3, COM4 (COM1 carries the kernel log),
   as drivers for kernel/serialports.c (which does the rest, the same on every machine).

   An LTE modem shows up as one or more serial ports: one for AT commands
   (network, signal, SMS), often a second one for data (PPP). The modem
   service (bin/modemd.c) uses them; other programs only with sudo.

   The ports are read in the timer interrupt (every millisecond) into a ring,
   so nothing is lost while the kernel loop is busy (115200 baud = 11.5 bytes
   a millisecond, the chip holds 16). */
#include "kernel.h"

/* the COM chips (16550): one SerialDriver each, for serialports.c */
typedef struct { u16 base; } Com;
static Com com[3] = { { 0x2F8 }, { 0x3E8 }, { 0x2E8 } };
static const char *const com_name[3] = { "COM2", "COM3", "COM4" };
static SerialDriver com_drv[3];

static void com_setup(void *ctx, int baud) {
    u16 b = ((Com *)ctx)->base;
    int div = 115200 / (baud > 0 ? baud : 115200);
    if (div < 1) div = 1;
    outb(b + 1, 0);                             /* no interrupts from the chip: we read it */
    outb(b + 3, 0x80);
    outb(b + 0, (u8)div);
    outb(b + 1, (u8)(div >> 8));
    outb(b + 3, 3);                             /* 8 bits, no parity, 1 stop */
    outb(b + 2, 0xC7);                          /* FIFO on, cleared */
    outb(b + 4, 3);                             /* DTR + RTS: "a computer is here" */
}
static int com_rx(void *ctx) {
    u16 b = ((Com *)ctx)->base;
    return inb(b + 5) & 1 ? inb(b) : -1;
}
static void com_tx(void *ctx, u8 c) {
    u16 b = ((Com *)ctx)->base;
    for (int w = 0; w < 100000 && !(inb(b + 5) & 0x20); w++) ;
    outb(b, c);
}

void serial_ports_init(void) {
    for (int i = 0; i < 3; i++) {
        u16 b = com[i].base;
        outb(b + 7, 0x5A);                      /* the scratch register: is there a chip? */
        if (inb(b + 7) != 0x5A) continue;
        outb(b + 7, 0xA5);
        if (inb(b + 7) != 0xA5) continue;
        com_drv[i] = (SerialDriver){ com_name[i], &com[i], com_setup, com_rx, com_tx };
        com_setup(&com[i], 115200);
        serial_port_add(&com_drv[i]);
    }
}
