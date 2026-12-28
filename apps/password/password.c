/* Colibri OS -- the window that asks for the sudo password (/system/core/password).

   The kernel starts it when a program asks (kernel/ask.c), and only this program hears the answer: the
   one that asked just learns yes or no. The kernel draws Colibri's seal into the title bar. Below it stands
   the PC's secret sign, two animals and a picture: an imitation does not know it.
   Three faces (q.first): type the password; this PC has none: allow it, or choose one; and nobody asks,
   the window only shows the sign, so that the person knows it before it matters. */
#include <stdio.h>
#include <string.h>
#include <colibri.h>

#define W 480
#define H 376
#define AWAKE_MS 1000            /* it opens under the hand of someone who clicks or types elsewhere: not an answer yet */

static CWindow win;
static CUi ui;
static CSudoAsk q;
static char pw[130], pw2[130], note[160];
static uint64_t since;             /* this question is on the screen since then */

static const char *const animals[] = {
    "Falcon", "Otter", "Badger", "Lynx", "Heron", "Fox", "Whale", "Beaver", "Hedgehog", "Owl", "Dolphin", "Marten",
    "Raven", "Walrus", "Bison", "Crane", "Gecko", "Ibex", "Jackdaw", "Koala", "Lobster", "Mole", "Newt", "Ostrich",
    "Penguin", "Quail", "Rabbit", "Swan", "Tiger", "Turtle", "Wolf", "Zebra",
};
static const int symbols[] = {C_SYM_APPEARANCE, C_SYM_KEYBOARD, C_SYM_FOLDER, C_SYM_COMPUTER, C_SYM_GLOBE, C_SYM_GEAR, C_SYM_BATTERY, C_SYM_SOUND};
static const CColor colours[] = {
    C_RGB(255, 149, 0), C_RGB(255, 69, 58), C_RGB(255, 55, 135), C_RGB(175, 82, 222),
    C_RGB(88, 86, 214), C_RGB(10, 132, 255), C_RGB(48, 176, 199), C_RGB(52, 199, 89),
};

/* the secret sign on a card -> its height */
static int draw_sign(int x, int y, int w) {
    unsigned s = q.sign;
    char words[80];
    if (!s) return 0;
    snprintf(words, sizeof(words), "%s · %s", c_tr(animals[s & 31]), c_tr(animals[s >> 5 & 31]));
    c_round_rect(&win, x, y, w, 82, 12, c_theme.surface);
    c_draw_icon(&win, x + 14, y + 19, 44, symbols[s >> 10 & 7], C_ICON_TILE, colours[s >> 13 & 7]);
    c_text(&win, x + 72, y + 10, words, C_FONT_BOLD, c_theme.text);
    c_text_wrap(&win, x + 72, y + 32, w - 84, c_tr(q.first == C_SUDO_FIRST_SIGN ? "This is your PC's sign. No program can find it out." : "Your PC's secret sign. If it is missing or different, the window is fake: type nothing."),
                C_FONT_NORMAL, c_theme.text_dim);
    return 82 + 14;
}

/* who asks: the app's name and where it lies (the name alone could be anything) */
static void who(char *out, int max) {
    char app[64], name[64];
    const char *p = !strncmp(q.from, "/apps/", 6) ? q.from + 6 : 0;
    if (p) {
        snprintf(app, sizeof(app), "%.*s", (int)strcspn(p, "/"), p);
        c_app_title(app, name, sizeof(name));
        snprintf(out, max, c_tr("Asked by %s (/apps/%s)"), name, app);
    } else if (!strncmp(q.from, "/system/core/", 13)) {
        snprintf(app, sizeof(app), "%s", strrchr(q.from, '/') + 1);
        app[strcspn(app, ".")] = 0;
        snprintf(out, max, c_tr("Asked by %s, a part of Colibri"), app);
    } else snprintf(out, max, c_tr("Asked by %s"), q.from);
}

/* allow: no password on this PC, and the person says yes without choosing one */
static void answer(int allow) {
    long r;
    if (allow) { pw[0] = pw2[0] = 0; }
    else if (q.first && strlen(pw) < 4) { snprintf(note, sizeof(note), "%s", c_tr("At least 4 characters, please.")); return; }
    else if (q.first && strcmp(pw, pw2)) { snprintf(note, sizeof(note), "%s", c_tr("The two passwords are not the same.")); ui.focus = 2; return; }
    r = c_syscall(SYS_SUDO_ASK, C_SUDO_ASK_ANSWER, (long)pw, 0, 0, 0);
    memset(pw, 0, sizeof(pw));
    memset(pw2, 0, sizeof(pw2));
    ui.focus = 1;
    if (r == 0) win.id = -1;                            /* done */
    else snprintf(note, sizeof(note), "%s", c_sudo_text((int)r));
}

/* nobody asks: only the sign, to remember it */
static void draw_show(int *cancel) {
    int x = 24, w = win.w - 48, y = 22, awake = c_millis() - since > AWAKE_MS;
    c_fill(&win, 0, 0, win.w, win.h, c_theme.background);
    c_draw_icon(&win, x, y, 44, C_SYM_SHIELD, C_ICON_TILE, C_RGB(18, 160, 140));
    c_text(&win, x + 60, y, c_tr("Remember this sign"), C_FONT_BOLD, c_theme.text);
    c_text(&win, x + 60, y + 22, c_tr("It protects your password."), C_FONT_NORMAL, c_theme.text_dim);
    y += 68;
    y += draw_sign(x, y, w) + 4;
    y += c_text_wrap(&win, x, y, w, c_tr("When Colibri asks for your password, this sign is always in the window. A program that imitates the window "
                     "does not know it. No sign, or a different one: type nothing."), C_FONT_NORMAL, c_theme.text_dim) + 8;
    c_text_wrap(&win, x, y, w, c_tr("To see it again: Settings, Security."), C_FONT_NORMAL, c_theme.text_dim);
    if ((c_button(&win, &ui, win.w - 24 - 160, win.h - 50, 160, 32, "Got It", 1) || ui.key == K_ENTER) && awake) *cancel = 1;
}

static void draw(int *cancel) {
    char from[160];
    int x = 24, w = win.w - 48, y = 22, go, esc = ui.key == K_ESC;      /* (the password field takes the key) */
    c_fill(&win, 0, 0, win.w, win.h, c_theme.background);
    c_draw_icon(&win, x, y, 44, C_SYM_LOCK, C_ICON_TILE, C_RGB(88, 86, 214));
    c_clip(&win, x + 60, 0, w - 60, win.h);
    c_text(&win, x + 60, y, q.title, C_FONT_BOLD, c_theme.text);
    who(from, sizeof(from));
    c_text(&win, x + 60, y + 22, from, C_FONT_NORMAL, c_theme.text_dim);
    c_clip(&win, x, y + 58, w, 40);                     /* two lines, whatever the program wrote */
    c_text_wrap(&win, x, y + 58, w, q.text, C_FONT_NORMAL, c_theme.text_dim);
    c_clip(&win, 0, 0, 0, 0);
    y += 58 + 48;
    y += draw_sign(x, y, w);
    c_text(&win, x, y, c_tr(q.first ? "No password on this PC. Better choose one now:" : "The sudo password:"), C_FONT_NORMAL, c_theme.text_dim);
    y += 24;
    go = c_password_field(&win, &ui, 1, x, y, q.first ? (w - 12) / 2 : w, pw, sizeof(pw), q.first ? "New password" : "Password");
    if (q.first && go) { go = 0; ui.focus = 2; }
    if (q.first && c_password_field(&win, &ui, 2, x + (w + 12) / 2, y, (w - 12) / 2, pw2, sizeof(pw2), "Repeat the password")) go = 1;
    if (note[0]) c_text(&win, x, y + 40, note, C_FONT_NORMAL, C_COLOR_BAD);
    if (c_button(&win, &ui, win.w - 24 - 100, win.h - 50, 100, 32, "OK", 1)) go = 1;
    /* only with the mouse, and not at once: Enter meant for another window is no yes */
    if (q.first && c_button(&win, &ui, x, win.h - 50, 200, 32, "Allow Without Password", 0) && c_millis() - since > AWAKE_MS) { answer(1); return; }
    if (c_button(&win, &ui, win.w - 24 - 100 - 12 - 110, win.h - 50, 110, 32, "Cancel", 0) || esc) *cancel = 1;
    else if (go) answer(0);
}

int main(void) {
    CEvent e;
    int cancel = 0;
    if (c_syscall(SYS_SUDO_ASK, C_SUDO_ASK_GET, (long)&q, 0, 0, 0) < 0) return 1;      /* nobody asked */
    if (c_window_open(&win, W, H, "Password", WINDOW_TRANSPARENT) < 0) return 1;
    memset(&ui, 0, sizeof(ui));
    ui.focus = 1;
    since = c_millis();
    while (!cancel) {
        if (q.first == C_SUDO_FIRST_SIGN) draw_show(&cancel); else draw(&cancel);
        if (win.id < 0) return 0;
        c_ui_end(&ui);
        c_present(&win);
        if (cancel) break;
        if (!c_event(&e, 530)) {                        /* the cursor blinks; is the one who asked still there? */
            CSudoAsk now;
            if (c_syscall(SYS_SUDO_ASK, C_SUDO_ASK_GET, (long)&now, 0, 0, 0) < 0) return 0;
            if (now.first != q.first) { q = now; since = c_millis(); }       /* it showed the sign, and a program asks now */
            continue;
        }
        if (e.type == EV_CLOSE) break;
        if (q.first == C_SUDO_FIRST_NONE && e.type == EV_KEY && e.key == K_TAB) { ui.focus = 3 - ui.focus; continue; }
        c_ui_event(&ui, &e);
    }
    c_syscall(SYS_SUDO_ASK, C_SUDO_ASK_ANSWER, 0, 0, 0, 0);
    return 0;
}
