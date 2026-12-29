/* Colibri OS -- who asks for the sudo password: always the system (SYS_SUDO_ASK).

   A program never sees the password. It says what it wants to do, and the kernel starts
   /system/core/password, whose window lies over everything. The person can tell it from an imitation:
     - its title bar has Colibri's seal. The kernel draws title bars, and it draws the seal only for
       parts of the system (compositor.c, draw_seal). Windows without a title bar are for the system
       only, so nobody can paint one.
     - if switched on (Settings > Security), it shows the PC's secret sign, two pictures. A program in full
       screen can paint a whole false screen, title bars too -- but it does not know the sign: it lies in
       SIGN_FILE, which no program can read, not even with sudo (process.c, path_secret), and only this one
       program gets it from here. A sign helps only who knows it: so it is off until a guide in the same
       window has explained it and the person has picked the right one of two.
   Without a password the window asks "Allow it?" -- a program never gets the right just so.
   One question at a time on the whole PC. */
#include "kernel.h"

static struct {
    int pid, prog, state;           /* who asked, the password program, C_SUDO_ASKING ... */
    int show;                       /* nobody asks: it only shows the sign, or the guide */
    u32 offer;                      /* the sign the guide offers */
    CSudoAsk q;
} ask;
static char ask_path[128];

/* the password program while it asks, else -1: its window is the top one (compositor.c) */
int sudo_ask_pid(void) {
    return ask.state == C_SUDO_ASKING && ask.prog > 0 && process_path_is(ask.prog, ask_path) ? ask.prog : -1;
}

/* the PC's secret sign; 0 = switched off. The file: the sign, then 2 = on (up to 0.9.10.0 every PC had one
   without being asked, with 0 or 1 here: that counts as off) */
#define SIGN_ON 2
static u32 secret_sign(void) {
    u32 s[2] = {0, 0};
    Node *n = node_find(SIGN_FILE);
    if (n && n->size == sizeof(s) && node_open_ready(n)) memcpy(s, n->data, sizeof(s));
    return s[1] == SIGN_ON ? s[0] : 0;
}
static i64 sign_store(u32 sign) {
    u32 s[2] = {sign, sign ? SIGN_ON : 0};
    i64 r = node_put(SIGN_FILE, s, sizeof(s));
    if (r < 0) return r;
    fat_save_background();
    klog("Password window: the secret sign is %s", sign ? "on" : "off");
    return 0;
}
static u32 sign_random(void) {
    u32 s;
    do { random_bytes(&s, sizeof(s)); s &= 0x3FFF; } while ((s & 15) == (s >> 7 & 15));      /* two different pictures: never 0 */
    return s;
}

static i64 ask_open(void) {
    if (!app_program("/system/core/password", ask_path, sizeof(ask_path))) return -C_ENOENT;
    ask.state = C_SUDO_ASKING;
    ask.prog = process_start(ask_path);
    if (ask.prog <= 0) { ask.state = C_SUDO_NO; return -C_ENOMEM; }
    return 0;
}

int sudo_sign_on(void) { return secret_sign() != 0; }

i64 sudo_sign_show(void) {
    if (sudo_ask_pid() > 0) return -C_EBUSY;
    if (screen_locked()) return -C_EAGAIN;
    memset(&ask.q, 0, sizeof(ask.q));
    ask.pid = 0;
    ask.show = 1;
    ask.offer = sign_random();
    return ask_open();
}

/* the guide: another sign, switch on, switch off */
i64 sudo_sign_set(int pid, int what) {
    if (pid != sudo_ask_pid() || !ask.show) return -C_EPERM;
    if (what == C_SIGN_NEW) { ask.offer = sign_random(); return 0; }
    if (what == C_SIGN_KEEP) return secret_sign() ? -C_EINVAL : sign_store(ask.offer);
    if (what == C_SIGN_OFF) return sign_store(0);
    return -C_EINVAL;
}

/* A program asks. title, text: what for, in its own words */
i64 sudo_ask_start(int pid, const char *path, const CSudoAsk *q) {
    if (sudo_ask_pid() > 0) return -C_EBUSY;
    if (screen_locked()) return -C_EAGAIN;
    if (!app_program("/system/core/password", ask_path, sizeof(ask_path))) {
        toast(tr("The password window does not open: a part of Colibri is missing. Hold F8 for 5 seconds to repair it."));
        return -C_ENOENT;
    }
    ask.q = *q;
    ask.q.title[sizeof(ask.q.title) - 1] = ask.q.text[sizeof(ask.q.text) - 1] = 0;
    format(ask.q.from, sizeof(ask.q.from), "%s", path);     /* who it is, says the kernel, not the program */
    ask.pid = pid;
    ask.show = 0;
    return ask_open();
}

/* The program that asked looks: C_SUDO_ASKING, C_SUDO_YES, C_SUDO_NO */
i64 sudo_ask_state(int pid) {
    if (ask.pid != pid) return C_SUDO_NO;
    if (ask.state == C_SUDO_ASKING && sudo_ask_pid() < 0) ask.state = C_SUDO_NO;    /* it ended without an answer */
    return ask.state;
}

/* From here on only for the password program that was started for this question */
i64 sudo_ask_get(int pid, CSudoAsk *out) {
    if (pid != sudo_ask_pid()) return -C_EPERM;
    if (!ask.show && !process_sudo_until(ask.pid)) return -C_ENOENT;      /* who asked is gone */
    *out = ask.q;
    out->sign = secret_sign();
    out->first = !ask.show ? !sudo_has_password() : out->sign ? C_SUDO_FIRST_SIGN : C_SUDO_FIRST_GUIDE;
    if (ask.show && !out->sign) out->sign = ask.offer;
    return 0;
}
/* pw 0: cancelled, or nobody asked; "" on a PC without a password: allowed. -> like SYS_SUDO: 0 = right, and the program that asked may use sudo for 5 minutes */
i64 sudo_ask_answer(int pid, const char *pw) {
    u64 *until;
    i64 r;
    if (pid != sudo_ask_pid()) return -C_EPERM;
    if (ask.show || !pw) { ask.state = C_SUDO_NO; return 0; }
    if (!(until = process_sudo_until(ask.pid))) return -C_ENOENT;
    if (sudo_has_password()) r = sudo_call(until, pw, 0, 0);
    else if (*pw) r = sudo_call(until, 0, pw, 1);
    else { *until = ticks + 5 * 60 * 1000; r = 0; klog("Password window: allowed without a password (%s)", ask.q.from); }
    if (r == 0) ask.state = C_SUDO_YES;
    return r;
}
