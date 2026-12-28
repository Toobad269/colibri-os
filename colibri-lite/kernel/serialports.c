/* Colibri Lite -- serial ports for programs (an LTE/SIM modem, a sensor, a radio ...).

   THE INTERFACE: a driver (one per kind of chip) fills in a SerialDriver and calls
   serial_port_add(). Everything else is here and the same on every machine: the port
   numbers, who has a port open, a ring for what comes in (read in the timer interrupt,
   so nothing is lost), and the system call programs use (c_serial_* in the SDK).

     PC:  arch/x86_64/serial.c  -- COM2, COM3, COM4 (COM1 carries the kernel log)
     Pi:  none yet -- a modem HAT on the 40-pin header (RP1 UART), or a USB modem
          (CDC ACM), is a driver of a few dozen lines: docs/MODEM.md says how.

   The modem service (bin/modemd.c) uses the ports; other programs only with sudo.
   Port numbers start at 2 (so on the PC "port 2" is COM2). */

#define SER_PORTS 8
#define SER_RING 8192
typedef struct {
    const SerialDriver *drv;
    int open_pid;
    u8 ring[SER_RING];
    volatile u32 head, tail;                    /* head: written by the timer interrupt */
    u64 overflow;
} SerPort;
static SerPort ser[SER_PORTS];
static int ser_count;

/* a driver adds a port: its number (2, 3, ...), or -1 when there is no room */
int serial_port_add(const SerialDriver *d) {
    if (ser_count >= SER_PORTS) return -1;
    ser[ser_count].drv = d;
    klog("Serial: port %d = %s", ser_count + 2, d->name);
    return 2 + ser_count++;
}

/* from the timer interrupt: what came in goes into the rings */
void serial_poll(void) {
    for (int i = 0; i < ser_count; i++) {
        SerPort *p = &ser[i];
        if (!p->open_pid) continue;
        for (int k = 0; k < 64; k++) {
            int c = p->drv->rx(p->drv->ctx);
            u32 next;
            if (c < 0) break;
            next = (p->head + 1) % SER_RING;
            if (next == p->tail) { p->overflow++; continue; }
            p->ring[p->head] = (u8)c;
            p->head = next;
        }
    }
}

/* the system call: (op, port, buf, len)
   op 0: which ports there are (bit n = port n); 1: open (len = baud); 2: read (no waiting);
   3: write; 4: close; 5: the port's name into buf (len = room) */
i64 serial_syscall(int pid, int allowed, int op, int port, u8 *buf, int len) {
    SerPort *p;
    if (op == 0) {
        int bits = 0;
        for (int i = 0; i < ser_count; i++) bits |= 1 << (i + 2);
        return bits;
    }
    if (port < 2 || port >= 2 + ser_count) return -C_ENOENT;
    p = &ser[port - 2];
    if (op == 5) { format((char *)buf, len, "%s", p->drv->name); return 0; }
    if (op == 1) {
        if (!allowed) return -C_EPERM;
        if (p->open_pid && p->open_pid != pid && process_alive(p->open_pid)) return -C_EBUSY;
        p->open_pid = pid;
        p->drv->setup(p->drv->ctx, len > 0 ? len : 115200);
        p->head = p->tail = 0;
        return 0;
    }
    if (p->open_pid != pid) return -C_EBADF;
    if (op == 2) {
        int n = 0;
        while (n < len && p->tail != p->head) { buf[n++] = p->ring[p->tail]; p->tail = (p->tail + 1) % SER_RING; }
        return n;
    }
    if (op == 3) {
        for (int n = 0; n < len; n++) p->drv->tx(p->drv->ctx, buf[n]);
        return len;
    }
    if (op == 4) { p->open_pid = 0; return 0; }
    return -C_EINVAL;
}

void serial_process_gone(int pid) {
    for (int i = 0; i < ser_count; i++) if (ser[i].open_pid == pid) ser[i].open_pid = 0;
}
