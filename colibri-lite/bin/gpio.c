/* gpio -- the header pins of the Raspberry Pi 5 (with sudo) -- e.g. to try a switch or an LED
   before you write a service for it. Allowed pins: gpio_pins in config/colibri.conf.

     gpio read 17               0 or 1
     gpio mode 17 pullup        in | pullup | pulldown | out
     gpio write 17 1            the pin becomes an output, 1 = 3.3 V
     gpio watch 17              shows every change until Ctrl+C (e.g. a door switch) */
#include "common.h"

static int check(int r, int pin) {
    if (r == -C_ENODEV) { fail("this device has no header pins (only the Raspberry Pi 5)"); return 1; }
    if (r == -C_EPERM) { fprintf(stderr, "gpio: pin %d is not allowed (config/colibri.conf: gpio_pins), or this needs sudo\n", pin); return 1; }
    if (r < 0) { fail("did not work"); return 1; }
    return 0;
}

int main(int argc, char **argv) {
    int pin, r;
    cmd_start(argc, argv);
    if (argc < 3) { fail("what? e.g. gpio read 17, gpio mode 17 pullup, gpio write 17 1, gpio watch 17"); return 2; }
    pin = atoi(argv[2]);
    if (!strcmp(argv[1], "read")) {
        if (check(r = c_gpio_read(pin), pin)) return 1;
        printf("%d\n", r);
        return 0;
    }
    if (!strcmp(argv[1], "mode") && argc == 4) {
        const char *m = argv[3];
        int mode = !strcmp(m, "in") ? C_GPIO_IN : !strcmp(m, "pullup") ? C_GPIO_IN_PULLUP : !strcmp(m, "pulldown") ? C_GPIO_IN_PULLDOWN
                 : !strcmp(m, "out") ? C_GPIO_OUT_LOW : -1;
        if (mode < 0) { fail("in, pullup, pulldown or out"); return 2; }
        return check(c_gpio_mode(pin, mode), pin);
    }
    if (!strcmp(argv[1], "write") && argc == 4) return check(c_gpio_write(pin, atoi(argv[3]) != 0), pin);
    if (!strcmp(argv[1], "watch")) {
        int last = -1;
        for (;;) {
            if (check(r = c_gpio_read(pin), pin)) return 1;
            if (r != last) { printf("pin %d: %d\n", pin, r); fflush(stdout); last = r; }
            usleep(50000);
        }
    }
    fail("read, mode, write or watch");
    return 2;
}
