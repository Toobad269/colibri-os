/* users -- everyone with an account on this PC, and what they may do.

   SUDO     may use sudo (install apps, change the system, manage users)
   SIGN IN  may sign in ("off": the account is switched off, its files stay)
   Change them with useradd, userdel, usermod and passwd.

   users first NAME PASSWORD   only for the owners, over the control line (ctl send), when the
                               device's accounts were lost: makes the first account (sudo). */
#include "common.h"

int main(int argc, char **argv) {
    CUser u[16];
    int n;
    cmd_start(argc, argv);
    if (argc >= 2 && !strcmp(argv[1], "first")) {
        if (argc != 4) { fail("users first NAME PASSWORD"); return 2; }
        int r = c_first_user(argv[2], argv[3]);
        if (r == 0) { printf("first account \"%s\" made (sudo); it can sign in at the device now\n", argv[2]); return 0; }
        if (r == -C_EEXIST) fail("there are accounts already");
        else if (r == -C_EPERM) fail("only the owners over the control line, and only when the accounts were lost");
        else if (r == -C_EINVAL) fail("name: letters, digits, - and _; password: at least " C_STR(CFG_PASSWORD_MIN_LENGTH) " characters");
        else fail("did not work");
        return 1;
    }
    n = c_users(u, 16);
    if (n <= 0) { printf("No accounts yet -- the setup makes the first.\n"); return 0; }
    if (on_screen) printf("%sNAME                      SUDO  SIGN IN  PASSWORD%s\n", col(C_DIM), col(C_OFF));
    for (int i = 0; i < n && i < 16; i++) {
        if (!on_screen) { printf("%s\n", u[i].name); continue; }
        printf("%s%-25s %-5s %-8s %-9s%s%s\n", u[i].current ? col(C_OK) : "", u[i].name,
               (u[i].rights & C_RIGHT_SUDO) ? "yes" : "no", (u[i].rights & C_RIGHT_LOGIN) ? "yes" : "off",
               u[i].has_password ? "yes" : "none", u[i].current ? "<- you" : "", col(C_OFF));
    }
    return 0;
}
