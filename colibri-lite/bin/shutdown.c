/* shutdown -- switch off or restart. Needs sudo.

     shutdown            switch off now           (also: poweroff)
     shutdown -r         restart now              (also: reboot)
     shutdown +10        switch off in 10 minutes (-r +10: restart then)
     shutdown -c         cancel what was planned
     shutdown -s         what is planned

   Everything is written to the stick first. A planned one is announced on
   the console a minute before. */
#include "common.h"

int main(int argc, char **argv) {
    int restart = !strcmp(prog, "reboot"), minutes = -1, cancel = 0, status = 0;
    cmd_start(argc, argv);
    restart = !strcmp(prog, "reboot");
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "-r")) restart = 1;
        else if (!strcmp(argv[i], "-c")) cancel = 1;
        else if (!strcmp(argv[i], "-s")) status = 1;
        else if (!strcmp(argv[i], "now")) minutes = 0;
        else if (argv[i][0] == '+' && argv[i][1] >= '0' && argv[i][1] <= '9') minutes = atoi(argv[i] + 1);
        else { fail("%s? (shutdown, shutdown -r, shutdown +10, shutdown -c)", argv[i]); return 2; }
    }
    if (status) {
        int left = c_power_later(-1, 0);
        if (left <= 0) printf("nothing planned\n");
        else printf("planned in %d:%02d minutes\n", left / 60, left % 60);
        return 0;
    }
    if (!have_sudo()) { fail("this needs sudo: sudo %s", prog); return 1; }
    if (cancel) {
        if (c_power_later(0, 0) < 0) { fail("nothing was planned"); return 1; }
        printf("cancelled\n");
        return 0;
    }
    if (minutes > 0) {
        if (minutes > 7 * 24 * 60) { fail("at most a week ahead"); return 2; }
        if (c_power_later(restart ? 2 : 1, minutes * 60) < 0) { fail("could not plan it"); return 1; }
        return 0;                                   /* the kernel says when, on the console */
    }
    printf("%s ...\n", restart ? "restarting" : "switching off");
    fflush(stdout);
    if (restart) c_reboot();
    else c_power_off();
    fail("did not work");
    return 1;
}
