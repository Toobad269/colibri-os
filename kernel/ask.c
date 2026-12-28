/* Colibri OS -- who asks for the sudo password: always the system (SYS_SUDO_ASK).

   A program never sees the password. It says what it wants to do, and the kernel starts
   /system/core/password, whose window lies over everything. The person can tell it from an imitation:
     - its title bar has Colibri's seal. The kernel draws title bars, and it draws the seal only for
       parts of the system (compositor.c, draw_seal). Windows without a title bar are for the system
       only, so nobody can paint one.
     - it shows the PC's secret sign. A program in full screen can paint a whole false screen, title
       bars too -- but it does not know the sign: it lies in SIGN_FILE, which no program can read, not
       even with sudo (process.c, path_secret), and only this one program gets it from here.
   A sign helps only who knows it: the desktop shows it once by itself, right after the setup (or the first start
   of a Colibri that has it), before anything asks for a password. Settings > Security shows it again.
   Without a password the window asks "Allow it?" -- a program never gets the right just so.
   One question at a time on the whole PC. */
#include "kernel.h"

static struct {
    int pid, prog, state;           /* who asked, the password program, C_SUDO_ASKING ... */
    int show;                       /* nobody asks: it only shows the sign */
    CSudoAsk q;
} ask;
static char ask_path[128];

/* the password program while it asks, else -1: its window is the top one (compositor.c) */
int sudo_ask_pid(void) {
    return ask.state == C_SUDO_ASKING && ask.prog > 0 && process_path_is(ask.prog, ask_path) ? ask.prog : -1;
}

/* the PC's secret sign: made once, at random. 0 = there is none (it could not be kept). The file: the sign,
   then 1 = the person has seen it (0.9.9.9 kept only the sign) */
static int sign_seen;
static u32 secret_sign(void) {
    u32 s[2] = {0, 0};
    Node *n = node_find(SIGN_FILE);
    if (n && (n->size == 4 || n->size == 8) && node_open_ready(n)) memcpy(s, n->data, n->size);
    sign_seen = s[1] == 1;
    if (s[0]) return s[0];
    do random_bytes(&s[0], 4); while (!s[0]);
    s[1] = 0;
    sign_seen = 0;
    if (node_put(SIGN_FILE, s, sizeof(s)) < 0) return 0;
    fat_save_background();
    klog("Password window: a new secret sign was made");
    return s[0];
}
static void sign_was_seen(void) {
    u32 s[2] = {secret_sign(), 1};
    if (!s[0] || sign_seen || node_put(SIGN_FILE, s, sizeof(s)) < 0) return;
    sign_seen = 1;
    fat_save_background();
}

static i64 ask_open(void) {
    if (!app_program("/system/core/password", ask_path, sizeof(ask_path))) return -C_ENOENT;
    ask.state = C_SUDO_ASKING;
    ask.prog = process_start(ask_path);
    if (ask.prog <= 0) { ask.state = C_SUDO_NO; return -C_ENOMEM; }
    return 0;
}

i64 sudo_sign_show(void) {
    if (sudo_ask_pid() > 0) return -C_EBUSY;
    if (screen_locked() || !secret_sign()) return -C_EAGAIN;
    memset(&ask.q, 0, sizeof(ask.q));
    ask.pid = 0;
    ask.show = 1;
    return ask_open();
}
/* once a second */
void sudo_sign_tick(void) {
    static int tries, looked;
    if (tries >= 2 || sudo_ask_pid() > 0 || !prefs_get_int("system.setup_done", 0) || !compositor_desktop_free()) return;
    if (!looked) { looked = 1; if (!secret_sign()) tries = 2; }
    if (sign_seen) { tries = 2; return; }
    tries++;
    sudo_sign_show();
}

/* A program asks. title, text: what for, in its own words */
i64 sudo_ask_start(int pid, const char *path, const CSudoAsk *q) {
    int open = sudo_ask_pid() > 0;
    if (open && !ask.show) return -C_EBUSY;             /* (it only shows the sign: the question takes its place) */
    if (screen_locked()) return -C_EAGAIN;
    if (!open && !app_program("/system/core/password", ask_path, sizeof(ask_path))) {
        toast(tr("The password window does not open: a part of Colibri is missing. Hold F8 for 5 seconds to repair it."));
        return -C_ENOENT;
    }
    ask.q = *q;
    ask.q.title[sizeof(ask.q.title) - 1] = ask.q.text[sizeof(ask.q.text) - 1] = 0;
    format(ask.q.from, sizeof(ask.q.from), "%s", path);     /* who it is, says the kernel, not the program */
    ask.pid = pid;
    ask.show = 0;
    return open ? 0 : ask_open();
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
    out->first = ask.show ? C_SUDO_FIRST_SIGN : !sudo_has_password();
    out->sign = secret_sign();
    return 0;
}
/* pw 0: cancelled (or the sign was seen); "" on a PC without a password: allowed. -> like SYS_SUDO: 0 = right, and the program that asked may use sudo for 5 minutes */
i64 sudo_ask_answer(int pid, const char *pw) {
    u64 *until;
    i64 r;
    if (pid != sudo_ask_pid()) return -C_EPERM;
    if (ask.show) { sign_was_seen(); ask.state = C_SUDO_NO; return 0; }
    if (!pw) { ask.state = C_SUDO_NO; return 0; }
    if (!(until = process_sudo_until(ask.pid))) return -C_ENOENT;
    if (sudo_has_password()) r = sudo_call(until, pw, 0, 0);
    else if (*pw) r = sudo_call(until, 0, pw, 1);
    else { *until = ticks + 5 * 60 * 1000; r = 0; klog("Password window: allowed without a password (%s)", ask.q.from); }
    if (r == 0) ask.state = C_SUDO_YES;
    return r;
}
