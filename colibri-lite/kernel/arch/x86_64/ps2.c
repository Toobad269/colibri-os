/* Colibri OS -- keyboard and mouse over PS/2.
   The PS/2 controller is old, but almost every PC still has one -- or the
   firmware emulates it for USB keyboards ("Legacy USB"). A USB driver of
   our own comes later; then it works without this help too.
   (The keyboard layout and the queue: kernel/input.c) */
#include "kernel.h"

#define PS2_DATA   0x60
#define PS2_STATUS 0x64

/* --- Talking to the controller (always with a timeout) ----------------- */
static int ps2_write_ready(void) {
    int i;
    for (i = 0; i < 100000; i++) if (!(inb(PS2_STATUS) & 2)) return 1;
    return 0;
}
static int ps2_read_ready(void) {
    int i;
    for (i = 0; i < 100000; i++) if (inb(PS2_STATUS) & 1) return 1;
    return 0;
}
static void ps2_command(u8 b) { if (ps2_write_ready()) outb(PS2_STATUS, b); }
static void ps2_write_data(u8 b) { if (ps2_write_ready()) outb(PS2_DATA, b); }
static int ps2_read(void) { return ps2_read_ready() ? inb(PS2_DATA) : -1; }
static void ps2_flush(void) { int i; for (i = 0; i < 64 && (inb(PS2_STATUS) & 1); i++) { inb(PS2_DATA); io_wait(); } }

static int mouse_send(u8 b) {
    ps2_command(0xD4);
    ps2_write_data(b);
    return ps2_read() == 0xFA;
}

static void keyboard_irq(void) { input_scancode(inb(PS2_DATA)); }

/* --- Mouse ------------------------------------------------------------- */
static u8 mouse_packet[4];
static int mouse_packet_pos, mouse_packet_size = 3;

static void mouse_irq(void) {
    u8 b = inb(PS2_DATA);
    InputEvent e;
    if (mouse_packet_pos == 0 && !(b & 8)) return;     /* out of sync: wait */
    mouse_packet[mouse_packet_pos++] = b;
    if (mouse_packet_pos < mouse_packet_size) return;
    mouse_packet_pos = 0;
    if (mouse_packet[0] & 0xC0) return;                /* overflow: discard */
    memset(&e, 0, sizeof(e));
    e.type = IN_MOUSE;
    e.dx = mouse_packet[1] - ((mouse_packet[0] & 0x10) ? 256 : 0);
    e.dy = -(mouse_packet[2] - ((mouse_packet[0] & 0x20) ? 256 : 0));
    e.buttons = mouse_packet[0] & 7;
    e.ctrl = kbd_ctrl;                                 /* Shift/Ctrl/Alt held during the click */
    e.alt = kbd_alt;
    e.shift = kbd_shift_l || kbd_shift_r;
    if (mouse_packet_size == 4) {
        int r = mouse_packet[3] & 15;
        if (r > 7) r -= 16;
        e.wheel = r > 0 ? -1 : r < 0 ? 1 : 0;      /* turning upwards = +1 */
    }
    input_enqueue(&e);
}

int input_init(void) {
    int config, found = 0;

    if (inb(PS2_STATUS) == 0xFF) return 0;      /* no controller */
    ps2_command(0xAD);
    ps2_command(0xA7);
    ps2_flush();

    ps2_command(0x20);
    config = ps2_read();
    if (config < 0) return 0;
    config &= ~(1 | 2);                         /* no interrupts for now */
    config |= 0x40;                             /* translation to set 1 */
    ps2_command(0x60);
    ps2_write_data(config);

    ps2_command(0xAE);                          /* keyboard on */
    ps2_write_data(0xF4);
    if (ps2_read() == 0xFA) found |= 1;
    ps2_flush();

    ps2_command(0xA8);                          /* mouse on */
    if (mouse_send(0xF6)) {
        /* Unlock the mouse wheel: secret sample rates 200, 100, 80 */
        if (mouse_send(0xF3) && mouse_send(200) && mouse_send(0xF3) && mouse_send(100) && mouse_send(0xF3) &&
            mouse_send(80) && mouse_send(0xF2) && ps2_read() == 3)
            mouse_packet_size = 4;
        if (mouse_send(0xF4)) found |= 2;
    }
    ps2_flush();

    ps2_command(0x20);
    config = ps2_read();
    if (config >= 0) {
        config |= 1 | 0x40;
        if (found & 2) config |= 2;
        config &= ~0x30;                        /* clock on for both */
        ps2_command(0x60);
        ps2_write_data(config);
    }
    /* Some firmware gives no answer even though the keyboard works --
       so listen in any case. */
    irq_set(1, keyboard_irq);
    irq_set(12, mouse_irq);
    irq_unmask(1);
    irq_unmask(12);
    return found;
}

/* With interrupts off (crash screen, emergency console): fetch keys and
   mouse moves ourselves */
void input_poll_hardware(void) {
    int i;
    for (i = 0; i < 32; i++) {
        u8 st = inb(PS2_STATUS);
        if (!(st & 1) || st == 0xFF) break;
        if (st & 0x20) mouse_irq(); else keyboard_irq();
    }
    usb_poll();
}

/* Restart: via the PS/2 controller, otherwise via the chipset */
void reboot(void) {
    int i;
    cli();
    for (i = 0; i < 1000 && (inb(PS2_STATUS) & 2); i++) io_wait();
    outb(PS2_STATUS, 0xFE);
    for (i = 0; i < 10000; i++) io_wait();
    outb(0xCF9, 0x06);
    for (i = 0; i < 10000; i++) io_wait();
    /* Last resort: empty IDT and an interrupt -> restart */
    {
        struct __attribute__((packed)) { u16 limit; u64 base; } p = {0, 0};
        __asm__ volatile("lidt %0; int $3" ::"m"(p));
    }
    halt_forever();
}
