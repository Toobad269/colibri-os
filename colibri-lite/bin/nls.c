/* nls -- the lockdown ("Never Leave the System")

     nls                      is the device locked down? since when, why
     sudo nls lock [reason]   lock it down now: every program ends, nobody can sign in,
                              only the owners can unlock it from afar (ctl unlock)
     sudo nls test-tamper     test: pretend the kernel's code was changed -> lockdown

   There is no "nls unlock" on purpose: not even sudo can open it from here. */
#include "common.h"
#include <time.h>

int main(int argc, char **argv) {
    CNlsStatus st;
    cmd_start(argc, argv);
    if (argc >= 2 && !strcmp(argv[1], "lock")) {
        char why[96] = "";
        for (int i = 2; i < argc; i++) {
            if (strlen(why) + strlen(argv[i]) + 2 >= sizeof(why)) break;
            if (i > 2) strcat(why, " ");
            strcat(why, argv[i]);
        }
        if (!why[0]) strcpy(why, "locked by hand");
        if (!have_sudo()) { fail("locking down needs sudo"); return 1; }
        printf("Locking down: every program ends now, also this one.\n");
        fflush(stdout);
        if (c_nls_lock(why) < 0) { fail("refused"); return 1; }
        return 0;
    }
    if (argc == 2 && !strcmp(argv[1], "test-tamper")) {
        if (!have_sudo()) { fail("needs sudo"); return 1; }
        if (c_nls_test() < 0) { fail("refused"); return 1; }
        printf("Within 10 seconds the kernel finds its code \"changed\" and locks down.\n");
        return 0;
    }
    if (argc > 1) { fail("nls | sudo nls lock [reason] | sudo nls test-tamper"); return 2; }
    if (c_nls_status(&st) < 0) { fail("no answer from the kernel"); return 1; }
    if (!st.locked) {
        printf("not locked down");
        if (st.count) printf(" (%llu lockdown%s so far)", st.count, st.count == 1 ? "" : "s");
        printf("\n");
        return 0;
    }
    printf("LOCKED DOWN since %02llu:%02llu -- %s\n", st.since % 86400 / 3600, st.since % 3600 / 60, st.reason);
    return 0;
}
