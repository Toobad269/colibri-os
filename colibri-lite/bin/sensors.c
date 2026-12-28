/* sensors -- temperatures and fans, as the device manager measures them.
   (The fan curve and the switch-off temperature are fixed in config/colibri.conf.) */
#include "common.h"

int main(int argc, char **argv) {
    CHwSensor s[16];
    int n;
    cmd_start(argc, argv);
    n = c_sensors(s, 16);
    if (n < 0) { fail("no answer from the kernel"); return 1; }
    if (!n) { printf("No sensors on this device.\n"); return 0; }
    for (int i = 0; i < n; i++) {
        if (s[i].kind == C_SENSOR_TEMP) {
            if (s[i].value <= -10000) printf("%-20s no reading\n", s[i].name);
            else printf("%-20s %d.%d C%s", s[i].name, s[i].value / 10, (s[i].value < 0 ? -s[i].value : s[i].value) % 10,
                        s[i].hot ? "" : "\n");
            if (s[i].hot && s[i].value > -10000) printf("   %s(switches off at %d C)%s\n", col(C_DIM), s[i].hot / 10, col(C_OFF));
        } else if (s[i].kind == C_SENSOR_FAN) printf("%-20s %d turns a minute\n", s[i].name, s[i].value);
        else if (s[i].kind == C_SENSOR_BATTERY) printf("%-20s %d %%\n", s[i].name, s[i].value);
        if (on_screen && s[i].device[0]) printf("%s%20s %s%s\n", col(C_DIM), "", s[i].device, col(C_OFF));
    }
    return 0;
}
