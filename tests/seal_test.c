/* Can a program imitate a window of the system (kernel/ask.c, compositor.c)? Prints "seal: all fine".
   Build: python3 tests/build_tests.py. It needs no user account; with SHOW as argument it leaves a false password
   window and the real one on the screen for a while (for a picture). */
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <colibri.h>

static int bad;
static void check(const char *what, int ok) { printf("seal: %s %s\n", ok ? "ok  " : "FAIL", what); if (!ok) bad++; }
static long ask(int what, void *a) { return c_syscall(SYS_SUDO_ASK, what, (long)a, 0, 0, 0); }

/* a window that wants no title bar: does the kernel list it as a normal one (SYS_WINDOWS lists only those)? */
static int gets_title_bar(int w, int h, int flags) {
    CWindow win;
    CWindowInfo list[64];
    int n, found = 0;
    memset(&win, 0, sizeof(win));
    if (c_window_open(&win, w, h, "Password", flags) < 0) return 1;     /* refused: fine too */
    c_fill(&win, 0, 0, w, h, C_RGB(250, 250, 252));
    c_present(&win);
    n = (int)c_syscall(SYS_WINDOWS, (long)list, 64, 0, 0, 0);
    for (int i = 0; i < n && i < 64; i++) if (list[i].id == win.id) found = 1;
    c_window_close(&win);
    return found;
}

int main(int argc, char **argv) {
    CSudoAsk q;
    CSysInfo s;
    long r;
    int k;
    c_sysinfo(&s);
    check("a panel gets a title bar", gets_title_bar(300, 60, WINDOW_PANEL | WINDOW_TRANSPARENT));
    check("a game overlay gets one", gets_title_bar(300, 60, WINDOW_OVERLAY | WINDOW_TRANSPARENT));
    check("a second desktop gets one", gets_title_bar(300, 200, WINDOW_BACKGROUND));
    check("a tiny panel (over a title bar) too", gets_title_bar(90, 20, WINDOW_PANEL));
    check("a panel as big as the screen: full screen", gets_title_bar(s.screen_w, s.screen_h, WINDOW_PANEL));

    r = open("/system/sign.key", O_RDONLY);
    check("the secret sign cannot be read", r < 0 && errno == EACCES);
    check("... nor written", open("/system/sign.key", O_WRONLY | O_CREAT, 0644) < 0);
    memset(&q, 0, sizeof(q));
    check("the question is only for the password program", ask(C_SUDO_ASK_GET, &q) == -C_EPERM && !q.sign);
    check("... and so is the answer", ask(C_SUDO_ASK_ANSWER, "test") == -C_EPERM);
    check("an address of the kernel is refused", ask(C_SUDO_ASK_START, (void *)0x100000) == -C_EFAULT && ask(C_SUDO_ASK_GET, (void *)0x100000) == -C_EFAULT);
    check("nobody asked: no", ask(C_SUDO_ASK_STATE, 0) == C_SUDO_NO);

    check("a program cannot show the sign", ask(C_SUDO_ASK_SHOW, 0) == -C_EPERM);
    check("... nor learn whether it is on", ask(C_SUDO_ASK_SIGN_ON, 0) == -C_EPERM);
    check("... nor change it or switch it off", ask(C_SUDO_ASK_SIGN, (void *)C_SIGN_NEW) == -C_EPERM && ask(C_SUDO_ASK_SIGN, (void *)C_SIGN_KEEP) == -C_EPERM
          && ask(C_SUDO_ASK_SIGN, (void *)C_SIGN_OFF) == -C_EPERM);
    if (c_sudo(0, 0) == 1) {                            /* a PC without a password: nothing is open because of that */
        char me[40] = "";
        c_whoami(me, sizeof(me));
        check("no password: a program cannot set the first one", c_sudo(0, "test1234") == -C_EPERM && c_sudo("test1234", "test1234") == -C_EPERM);
        check("... nor with the call of the users page", c_user_password(me, "test1234") < 0);
        check("... nor add an administrator", c_user_add("mallory", "test1234", C_RIGHT_LOGIN | C_RIGHT_SUDO) < 0);
        check("... nor say yes to itself (the sudo command's call)", c_sudo_ticket(0) != 0 && c_sudo_ticket("") != 0);
        check("... nor write into the system", open("/system/bin/seal_test", O_WRONLY | O_CREAT, 0644) < 0);
        check("still no password, still no right", c_sudo(0, 0) == 1);
    }
    memset(q.title, 'x', sizeof(q.title));              /* no end anywhere */
    memset(q.text, 'y', sizeof(q.text));
    strcpy(q.from, "/apps/settings/Settings.app");      /* a lie */
    check("the question starts", ask(C_SUDO_ASK_START, &q) == 0);
    check("a second one has to wait", ask(C_SUDO_ASK_START, &q) == -C_EBUSY);
    for (k = 0; k < 10; k++) usleep(100000);
    check("it waits for the person", ask(C_SUDO_ASK_STATE, 0) == C_SUDO_ASKING);
    memset(&q, 0, sizeof(q));
    check("the sign stays secret while it is shown", ask(C_SUDO_ASK_GET, &q) == -C_EPERM && !q.sign);
    check("... and cannot be switched off", ask(C_SUDO_ASK_SIGN, (void *)C_SIGN_OFF) == -C_EPERM);
    check("the one who asked cannot answer", ask(C_SUDO_ASK_ANSWER, "test") == -C_EPERM && ask(C_SUDO_ASK_STATE, 0) == C_SUDO_ASKING);
    if (argc > 1) {                                     /* a false one beside it */
        CWindow f;
        c_window_open(&f, 480, 300, "Password", WINDOW_TRANSPARENT);
        c_fill(&f, 0, 0, f.w, f.h, c_theme.background);
        c_text(&f, 24, 24, "This one is false: no seal, no sign.", C_FONT_BOLD, c_theme.text);
        c_present(&f);
        for (k = 0; k < 150; k++) usleep(100000);
    }
    {   /* its window is closed: that is a no */
        CWindowInfo list[64];
        int n = (int)c_syscall(SYS_WINDOWS, (long)list, 64, 0, 0, 0), id = -1;
        for (int i = 0; i < n && i < 64; i++) if (strstr(list[i].title, "Passwor")) id = list[i].id;
        check("its window is there", id >= 0);
        c_window_action(id, WA_CLOSE);
        for (k = 0; k < 30 && ask(C_SUDO_ASK_STATE, 0) == C_SUDO_ASKING; k++) usleep(100000);
        check("closed: no", ask(C_SUDO_ASK_STATE, 0) == C_SUDO_NO);
    }
    printf(bad ? "seal: %d FAILED\n" : "seal: all fine\n", bad);
    return bad;
}
