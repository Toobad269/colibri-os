/* casewatch -- an example sensor service (docs/SENSORS.md): a switch in the case and,
   if there is one, a temperature sensor on I2C.

   Wiring (Raspberry Pi 5 header):
     case switch   between GPIO 17 (pin 11) and GND (pin 9). Closed while the case is shut.
                   The pin has a pull-up: shut = 0, open (or the wire cut) = 1.
     temperature   an LM75 / TMP102 on I2C: SDA pin 3, SCL pin 5, 3.3 V pin 1, GND pin 6;
                   address 0x48. Not there? Then it is simply left out.

   What it does:
     - the case opens (or the wire is cut): lockdown at once ("case opened");
     - every 10 s: "case shut, room 21.5 C" into the reports (only when it changed);
     - keeps running in a lockdown (it is a service), so the reports go on.

   Use it: config/colibri.conf -> own_service_2 = "/system/bin/casewatch", build, sign.
   Try it by hand first (sudo): casewatch test   -- shows what it sees, locks nothing.
   Change the numbers below for your own wiring. */
#include "common.h"

#define CASE_PIN      17
#define CASE_OPEN     1          /* the value that means "open" (pull-up + switch to GND) */
#define TEMP_ADDR     0x48       /* LM75 / TMP102; 0 = no temperature sensor */
#define EXTRA         "/system/control/report-extra"

static int read_case(void) {     /* the same value 3 times in a row (a shaky contact is not "open") */
    int a = c_gpio_read(CASE_PIN), b, c;
    usleep(20000); b = c_gpio_read(CASE_PIN);
    usleep(20000); c = c_gpio_read(CASE_PIN);
    return a == b && b == c ? a : -100;
}

static int read_temp(int *tenths) {
    unsigned char reg = 0, r[2];
    if (!TEMP_ADDR || c_i2c(TEMP_ADDR, &reg, 1, r, 2) != 0) return 0;
    int raw = (signed char)r[0] * 16 + (r[1] >> 4);           /* 12 bits, 1/16 degree */
    *tenths = raw * 10 / 16;
    return 1;
}

static void tell(const char *text) {                          /* into the reports, when it changed */
    static char last[160];
    FILE *f;
    if (!strcmp(text, last)) return;
    snprintf(last, sizeof(last), "%s", text);
    if ((f = fopen(EXTRA, "w"))) { fprintf(f, "%s\n", text); fclose(f); }
}

int main(int argc, char **argv) {
    int test = argc > 1 && !strcmp(argv[1], "test");
    cmd_start(argc, argv);
    if (!test && getppid() > 0) { fail("runs as a service (config: own_service_2); to try it: sudo casewatch test"); return 2; }
    if (c_gpio_mode(CASE_PIN, C_GPIO_IN_PULLUP) == -C_ENODEV) {
        if (test) { fail("this device has no header pins (only the Raspberry Pi 5)"); return 1; }
        tell("casewatch: no header pins on this device");
        for (;;) sleep(60);
    }
    for (;;) {
        int state = read_case(), t, have_t = read_temp(&t);
        char text[160];
        if (state < 0 && state != -100) snprintf(text, sizeof(text), "case: cannot read pin %d (gpio_pins?)", CASE_PIN);
        else snprintf(text, sizeof(text), "case %s", state == -100 ? "unsteady" : state == CASE_OPEN ? "OPEN" : "shut");
        if (have_t) snprintf(text + strlen(text), sizeof(text) - strlen(text), ", room %d.%d C", t / 10, (t < 0 ? -t : t) % 10);
        if (test) { printf("%s\n", text); fflush(stdout); sleep(1); continue; }
        tell(text);
        if (state == CASE_OPEN && !nls_locked()) c_nls_lock("case opened (casewatch)");
        sleep(state == CASE_OPEN ? 10 : 1);     /* look every second; reports pick it up */
    }
}
