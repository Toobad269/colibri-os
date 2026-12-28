# Sensors: from a wire to a lockdown

You build the sensors in (a case switch, a motion sensor, temperature ...). Colibri Lite gives
you the parts to read them and to act: pins, I2C, the lockdown, the reports. You write a small
program (a service) that watches your sensors. `programs/casewatch.c` is a complete example.

## The pins (Raspberry Pi 5, 40-pin header)

Only the GPIO numbers in `config/colibri.conf` can be used, fixed when you build:

    gpio_pins = 4,5,6,12,13,16,17,18,19,20,21,22,23,24,25,26,27
    i2c_pins  = 2,3          # SDA, SCL (header pins 3 and 5)

GPIO numbers are not header pin numbers: GPIO 17 is pin 11 (see pinout.xyz). All pins are
3.3 V -- 5 V on a pin destroys the Pi.

Only a service or a user with sudo can use them. A PC has none (`-C_ENODEV`).

## Try it first, by hand (sudo)

    gpio mode 17 pullup       switch between GPIO 17 and GND: shut = 0, open = 1
    gpio watch 17             shows every change (Ctrl+C ends it)
    gpio write 18 1           an LED on GPIO 18 (with a resistor!)
    i2c scan                  which I2C devices answer
    i2c read 0x48 0x00 2      register 0 of the device at 0x48, 2 bytes

`info gpio` and `info i2c` show the details.

## In your program (C)

```c
#include "common.h"

c_gpio_mode(17, C_GPIO_IN_PULLUP);          /* C_GPIO_IN, _IN_PULLUP, _IN_PULLDOWN, _OUT_LOW, _OUT_HIGH */
int open = c_gpio_read(17);                 /* 0 or 1; negative = not allowed */
c_gpio_write(18, 1);

unsigned char reg = 0, r[2];
if (c_i2c(0x48, &reg, 1, r, 2) == 0) ...    /* write reg, then read 2 bytes; -C_EIO = no answer */

c_nls_lock("case opened");                  /* lockdown, with the reason in every report */
```

I2C runs at about 50 kHz, done by the processor itself: enough for sensors (temperature,
light, acceleration, distance), not for cameras or displays.

## Your values in the reports

Write one or more lines into `/system/control/report-extra`. Every report carries them after
a `|`, also in a lockdown:

    colibri up 3h | network up 10.0.0.7 | lockdown off | cpu 48.2 C | case shut, room 21.5 C

Only services and sudo may write the file. The built-in sensors (processor temperature, fan,
battery if there is one) are added by themselves. A change of the network sends a report at once.

## Make it a service

1. Put your program into `programs/` (e.g. `programs/casewatch.c`) -- PROGRAMS.md.
2. In `config/colibri.conf`: `own_service_2 = "/system/bin/casewatch"` (there are
   `own_service`, `own_service_2`, `own_service_3`).
3. Build and sign. The service starts with the system, starts again if it ends, and keeps
   running in a lockdown, so it can still report.

A service runs without a user. It may: read and write the pins and I2C, lock down, write
report-extra, use the serial ports. It can not unlock -- only the owners can (UNLOCK.md).

## Good practice

- **Fail closed.** Wire switches so that a cut wire reads like "open" (switch to GND + pull-up:
  cut = 1). casewatch locks down then.
- **Read three times** before you act, a few ms apart: a shaky contact is not an alarm.
- **One reason per sensor** in `c_nls_lock("...")`: the owners see it in the reports.
- **Power**: if the device has a battery (you build it in), a power cut is not a sensor alarm.
  Watch the battery value in the reports instead.
- Test every sensor in the test machine is not possible (QEMU has no header): test on the Pi with
  `gpio watch` and `sudo casewatch test` before you arm the device.
