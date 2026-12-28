/* login -- who may use this computer.

   The console starts this program, nothing else. Nobody is signed in until a
   name and its password match; until then no other program may start
   (the kernel refuses). Only this program may sign someone in, and only if
   the kernel itself started it.

   First start (no account yet): it makes the first account, which may use
   sudo. After that: name and password; then the shell runs for that person.
   When the shell ends (exit, Ctrl+D), they are signed out and it asks again.

   Wrong passwords count for the whole computer (kernel/sudo.c):
   from the 3rd on there is a wait (1, 5, 10, 20, 60 minutes ...), after the
   10th it is locked and only the emergency console (hold F8) still takes the
   password. Wrong names count the same, and take as long, so trying names
   does not tell which ones exist. */
#include "common.h"
#include <sys/wait.h>

#define PW_MIN CFG_PASSWORD_MIN_LENGTH            /* config/colibri.conf */

static void ask(const char *prompt, char *out, int max) {
    int n = 0;
    printf("%s", prompt);
    fflush(stdout);
    n = (int)read(0, out, max - 1);
    if (n < 0) n = 0;
    out[n] = 0;
    while (n && (out[n - 1] == '\n' || out[n - 1] == '\r' || out[n - 1] == ' ')) out[--n] = 0;
    {   /* no spaces in front */
        int k = 0;
        while (out[k] == ' ') k++;
        if (k) memmove(out, out + k, strlen(out + k) + 1);
    }
}

static void wipe(char *s, int n) { volatile char *v = s; while (n--) *v++ = 0; }

static const char *strength(const char *pw) {
    int lower = 0, upper = 0, digit = 0, other = 0, n = (int)strlen(pw);
    for (const char *c = pw; *c; c++) {
        if (*c >= 'a' && *c <= 'z') lower = 1;
        else if (*c >= 'A' && *c <= 'Z') upper = 1;
        else if (*c >= '0' && *c <= '9') digit = 1;
        else other = 1;
    }
    int kinds = lower + upper + digit + other;
    if (n >= 16 || (n >= 12 && kinds >= 3)) return "\033[92mstrong\033[0m";
    if (n >= 10 && kinds >= 2) return "\033[93mokay\033[0m";
    return "\033[91mweak\033[0m (longer is better: a short sentence works well)";
}

static void first_start(void) {
    char name[40], pw[130], again[130];
    if (c_first_user(0, 0) == -C_EACCES) {         /* the accounts were lost: only the owners make one */
        CUser list[2];
        printf("\n\033[91mThe accounts on this device were lost\033[0m (the file was deleted or damaged).\n");
        printf("For safety nobody at the device may make a new one. The owners make the first account\n");
        printf("over the control line:  ctl send KEY DEVICE \"users first NAME PASSWORD\"\n\n");
        while (c_users(list, 2) <= 0) sleep(3);
        printf("The owners made an account. Sign in with it.\n\n");
        return;
    }
    printf("\n\033[1mWelcome to Colibri Lite.\033[0m This computer has no account yet.\n");
    printf("The first account may change the system (sudo). Keep its password safe:\n");
    printf("without it, only a full reset opens this computer again.\n\n");
    for (;;) {
        ask("Name for the account: ", name, sizeof(name));
        if (!name[0]) continue;
        if (read_secret("Password (at least " C_STR(PW_MIN) " characters, not shown): ", pw, sizeof(pw)) < 0) continue;
        if ((int)strlen(pw) < PW_MIN) { printf("\033[91mToo short.\033[0m At least %d characters.\n\n", PW_MIN); wipe(pw, sizeof(pw)); continue; }
        printf("Strength: %s\n", strength(pw));
        if (read_secret("The same password again: ", again, sizeof(again)) < 0 || strcmp(pw, again)) {
            printf("\033[91mThe two passwords are not the same.\033[0m Once more.\n\n");
            wipe(pw, sizeof(pw));
            wipe(again, sizeof(again));
            continue;
        }
        wipe(again, sizeof(again));
        printf("Making the account (the password is turned into a fingerprint, that takes a moment) ...\n");
        int r = c_first_user(name, pw);
        wipe(pw, sizeof(pw));
        if (r == 0) { printf("\033[92mDone.\033[0m You are signed in as %s.\n\n", name); return; }
        if (r == -C_EINVAL) printf("\033[91mThat name does not work:\033[0m letters, digits, - and _, at most 24.\n\n");
        else printf("\033[91mThat did not work\033[0m (%d).\n\n", r);
    }
}

static void sign_in(void) {
    char name[40], pw[130];
    for (;;) {
        ask("\033[96mcolibri\033[0m login: ", name, sizeof(name));
        if (!name[0]) continue;
        if (read_secret("Password: ", pw, sizeof(pw)) < 0) continue;
        int r = c_login(name, pw);
        wipe(pw, sizeof(pw));
        if (r == 0) return;
        if (r > 0) {
            if (r >= 120) printf("\033[93mToo many wrong tries.\033[0m Wait %d minutes, then try again.\n\n", (r + 59) / 60);
            else printf("\033[93mToo many wrong tries.\033[0m Wait %d seconds, then try again.\n\n", r);
            sleep(r > 5 ? 5 : r);
        } else if (r == -C_EACCES) {
#if CFG_RESCUE_CONSOLE
            printf("\033[91mLocked after too many wrong passwords.\033[0m Only the emergency console takes the\n");
            printf("password now (hold F8 for " C_STR(CFG_RESCUE_HOLD_SECONDS) " seconds). There, " C_STR(CFG_RESCUE_TRIES) " more tries are left.\n\n");
#else
            printf("\033[91mLocked after too many wrong passwords.\033[0m This device has no emergency console:\n");
            printf("only its owners (remote) or a reset can open it again.\n\n");
#endif
            sleep(5);
        } else printf("\033[91mWrong name or password.\033[0m\n\n");
    }
}

int main(int argc, char **argv) {
    cmd_start(argc, argv);
    for (;;) {
        CUser list[8];
        if (c_users(list, 8) <= 0) first_start();
        else sign_in();

        char who[40];
        if (c_whoami(who, sizeof(who))) snprintf(who, sizeof(who), "?");
        printf("\n");
        {   /* the shell, until they leave */
            const char *args[] = {"sh", 0};
            CSpawn sp;
            int st = 0, pid;
            memset(&sp, 0, sizeof(sp));
            sp.path = "/system/bin/sh";
            sp.argv = args;
            sp.argc = 1;
            sp.fd_in = 0;
            sp.fd_out = 1;
            sp.fd_err = 2;
            sp.cwd = "/documents";
            pid = c_spawn_ex(&sp);
            if (pid < 0) printf("\033[91mThe shell would not start (%d).\033[0m\n", pid);
            else waitpid(pid, &st, 0);
        }
        c_sudo_ticket((const char *)-1);              /* sudo's "yes" ends with the session */
        c_login(0, 0);
        printf("\033[2J\033[H%s signed out.\n\n", who);
    }
}
