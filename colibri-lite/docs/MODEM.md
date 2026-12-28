# Modems and other serial devices

A SIM/LTE modem talks over **serial ports**: one for AT commands (network, signal, SMS),
often a second one for mobile data (PPP). `bin/modemd.c` does all of that with standard
AT commands (`docs/CONTROL.md`). What it needs from the kernel is only: **ports**.

## The interface (`kernel/serialports.c`)

Everything about ports is there and the same on every machine: port numbers, who has a
port open, a ring for incoming bytes (read in the timer interrupt, nothing is lost), the
system call (`c_serial_*`). A **driver** only says how to talk to its chip:

```c
typedef struct {
    const char *name;                   /* "HAT UART", "USB modem" */
    void *ctx;                          /* the driver's own, handed back to it */
    void (*setup)(void *ctx, int baud); /* open: speed, 8N1 */
    int (*rx)(void *ctx);               /* one byte that came in, -1 = none -- never wait */
    void (*tx)(void *ctx, u8 c);        /* send one byte */
} SerialDriver;

int serial_port_add(const SerialDriver *d);   /* its port number: 2, 3 ... */
```

That is the whole interface. `modemd` finds the port that answers `AT` by itself
(`port auto` in `config/modem.conf`).

## On the PC

`kernel/arch/x86_64/serial.c`: COM2, COM3, COM4 (COM1 carries the kernel log). A modem on
an internal or USB-to-COM adapter just works.

## On the Raspberry Pi 5

**No driver is built in**: which modem, and how it is connected, is yours to choose. The
two usual ways:

1. **A modem HAT on the 40-pin header** (e.g. SIM7600, EG25): RP1's UART0 on GPIO 14/15.
   It is a PL011 UART at RP1 + 0x30000: switch the two pins to their UART function,
   set the speed, then `rx` = read the data register while the "receive empty" flag is
   clear, `tx` = wait for "transmit full" to clear, write. About 40 lines, like
   `kernel/arch/aarch64/gem.c` sets its pins up. Linux's `drivers/tty/serial/amba-pl011.c`
   and `pinctrl-rp1.c` have the details.
2. **A USB modem** (most LTE sticks): it shows up as CDC ACM serial ports. The driver
   goes into `kernel/usb.c` next to the keyboard: find the bulk endpoints, `rx` takes from
   what came in, `tx` queues a bulk transfer.

Call `serial_port_add()` from `hardware_start()` (`kernel/arch/aarch64/rp1.c`), build,
and `modemd` takes it from there.

## The mobile network (config/modem.conf)

    apn internet             the operator's access point name
    apn_user name            only for a private APN that asks for one (PAP; CHAP is not done)
    apn_password secret
    data on
    sms on

What to ask the operator for, and how to reach the device over a normal SIM: docs/REMOTE.md.
A wrong user or password: `modem` shows "the network refused the sign-in (PAP)".

## Test without hardware

`tools/fake_modem.py` is a pretend modem (AT, SMS, PPP). With the PC build:

```
python3 tools/fake_modem.py /tmp/fm
COLIBRI_SERIALS="tcp:127.0.0.1:5602 tcp:127.0.0.1:5603" python3 tools/run.py script.txt
```
