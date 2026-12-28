/* Colibri OS -- who asks for the sudo password: always the system (SYS_SUDO_ASK).

   A program never sees the password. It says what it wants to do, and the kernel starts
   /system/core/password, whose window lies over everything. The person can tell it from an imitation:
     - its title bar has Colibri's seal. The kernel draws title bars, and it draws the seal only for
       parts of the system (compositor.c, draw_seal). Windows without a title bar are for the system
       only, so nobody can paint one.
     - it shows the PC's secret sign. A program in full screen can paint a whole false screen, title
       bars too -- but it does not know the sign: it lies in SIGN_FILE, which no program can read, not
       even with sudo (process.c, path_secret), and only this one program gets it from here.
   One question at a time on the whole PC. */
#include "kernel.h"

static struct {
    int pid, prog, state;           /* who asked, the password program, C_SUDO_ASKING ... */
    CSudoAsk q;
} ask;
static char ask_path[128];

/* the password program while it asks, else -1: its window is the top one (compositor.c) */
int sudo_ask_pid(void) {
    return ask.state == C_SUDO_ASKING && ask.prog > 0 && process_path_is(ask.prog, ask_path) ? ask.prog : -1;
}

/* the PC's secret sign: made once, at random. 0 = there is none (it could not be kept) */
static u32 secret_sign(void) {
    u32 s = 0;
    Node *n = node_find(SIGN_FILE);
    if (n && n->size == sizeof(s) && node_open_ready(n)) memcpy(&s, n->data, sizeof(s));
    if (s) return s;
    do random_bytes(&s, sizeof(s)); while (!s);
    if (node_put(SIGN_FILE, &s, sizeof(s)) < 0) return 0;
    fat_save_background();
    klog("Password window: a new secret sign was made");
    return s;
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
    ask.state = C_SUDO_ASKING;
    ask.prog = process_start(ask_path);
    if (ask.prog <= 0) { ask.state = C_SUDO_NO; return -C_ENOMEM; }
    return 0;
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
    if (!process_sudo_until(ask.pid)) return -C_ENOENT;      /* who asked is gone */
    *out = ask.q;
    out->first = !sudo_has_password();
    out->sign = secret_sign();
    return 0;
}
/* pw 0: cancelled. -> like SYS_SUDO: 0 = right, and the program that asked may use sudo for 5 minutes */
i64 sudo_ask_answer(int pid, const char *pw) {
    u64 *until;
    i64 r;
    if (pid != sudo_ask_pid()) return -C_EPERM;
    if (!pw) { ask.state = C_SUDO_NO; return 0; }
    if (!(until = process_sudo_until(ask.pid))) return -C_ENOENT;
    r = sudo_has_password() ? sudo_call(until, pw, 0) : sudo_call(until, 0, pw);
    if (r == 0) ask.state = C_SUDO_YES;
    return r;
}
