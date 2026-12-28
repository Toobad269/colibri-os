/* i2c -- talk to sensors on the I2C pins (config/colibri.conf: i2c_pins; with sudo)

     i2c scan                   which addresses answer (0x08 .. 0x77)
     i2c read 0x48 0x00 2       write the register number 0x00 to 0x48, then read 2 bytes
     i2c write 0x48 0x01 0x60   write bytes to 0x48 */
#include "common.h"

static int num(const char *s) { return (int)strtol(s, 0, 0); }
static int check(int r) {
    if (r == -C_ENODEV) { fail("this device has no header pins (only the Raspberry Pi 5)"); return 1; }
    if (r == -C_EPERM) { fail("not allowed: needs sudo, and i2c_pins in config/colibri.conf"); return 1; }
    if (r == -C_EIO) { fail("no answer at that address (wiring? address? power?)"); return 1; }
    if (r < 0) { fail("did not work"); return 1; }
    return 0;
}

int main(int argc, char **argv) {
    unsigned char w[64], r[64];
    cmd_start(argc, argv);
    if (argc < 2) { fail("what? e.g. i2c scan, i2c read 0x48 0x00 2, i2c write 0x48 0x01 0x60"); return 2; }
    if (!strcmp(argv[1], "scan")) {
        int found = 0;
        for (int a = 0x08; a <= 0x77; a++) {
            int k = c_i2c(a, 0, 0, r, 1);
            if (k == -C_ENODEV || k == -C_EPERM) return check(k);
            if (k == 0) { printf("0x%02x answers\n", a); found++; }
        }
        if (!found) printf("nobody answers (wiring: SDA, SCL, 3.3 V, GND)\n");
        return 0;
    }
    if (!strcmp(argv[1], "read") && argc == 5) {
        int n = num(argv[4]);
        if (n < 1 || n > 64) { fail("1 to 64 bytes"); return 2; }
        w[0] = (unsigned char)num(argv[3]);
        if (check(c_i2c(num(argv[2]), w, 1, r, n))) return 1;
        for (int i = 0; i < n; i++) printf("%s0x%02x", i ? " " : "", r[i]);
        printf("\n");
        return 0;
    }
    if (!strcmp(argv[1], "write") && argc >= 4 && argc - 3 <= 64) {
        for (int i = 3; i < argc; i++) w[i - 3] = (unsigned char)num(argv[i]);
        return check(c_i2c(num(argv[2]), w, argc - 3, 0, 0));
    }
    fail("scan, read or write");
    return 2;
}
