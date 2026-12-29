/* Colibri OS -- the window that asks for the sudo password (/system/core/password).

   The kernel starts it when a program asks (kernel/ask.c), and only this program hears the answer: the
   one that asked just learns yes or no. The kernel draws Colibri's seal into the title bar. If switched on,
   the PC's secret sign stands below it, two coloured pictures: an imitation does not know them.
   Four faces (q.first): type the password; this PC has none: allow it, or choose one; and, opened from
   Settings while nobody asks, the sign, or the guide that explains it and switches it on. */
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

/* the secret sign: two coloured pictures that everyone knows (from the stand-in font), 16 x 8 each */
static const char *const pictures[] = {
    "\u2665", "\u2605", "\u2600", "\u2602", "\u2693", "\u2708", "\u260E", "\u2601",         /* heart, star, sun, umbrella, anchor, plane, phone, cloud */
    "\u2663", "\u2702", "\u266B", "\u2744", "\u2691", "\u265B", "\U0001F431", "\u2740",    /* clover, scissors, music, snow, flag, crown, cat, flower */
};
static const CColor colours[] = {
    C_RGB(229, 57, 53), C_RGB(245, 140, 0), C_RGB(46, 160, 67), C_RGB(25, 118, 230),
    C_RGB(142, 68, 214), C_RGB(240, 90, 160), C_RGB(121, 85, 72), C_RGB(60, 64, 72),
};

/* picture 0 or 1 of a sign */
static void picture(unsigned sign, int which, int x, int y, int size) {
    unsigned s = sign >> (which ? 7 : 0);
    const char *t = pictures[s & 15];
    int f = c_font("DejaVuSans", size * 3 / 4);
    c_round_rect(&win, x, y, size, size, size / 4, colours[s >> 4 & 7]);
    c_text(&win, x + (size - c_text_width(t, f)) / 2, y + size / 16, t, f, C_RGB(255, 255, 255));
}

/* the secret sign on a card -> its height */
static int draw_sign(int x, int y, int w) {
    if (!q.sign) return 0;
    c_round_rect(&win, x, y, w, 72, 12, c_theme.surface);
    picture(q.sign, 0, x + 14, y + 14, 44);
    picture(q.sign, 1, x + 66, y + 14, 44);
    c_text(&win, x + 126, y + 14, c_tr("Your two pictures"), C_FONT_BOLD, c_theme.text);
    c_text(&win, x + 126, y + 38, c_tr("Are they different? Type nothing!"), C_FONT_NORMAL, c_theme.text_dim);
    return 72 + 18;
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

static void centred_in(int x, int w, int y, const char *text, int font, CColor colour) {
    c_text(&win, x + (w - c_text_width(text, font)) / 2, y, text, font, colour);
}
static void centred(int y, const char *text, int font, CColor colour) { centred_in(0, win.w, y, text, font, colour); }

/* a line with a green tick or a red cross before it: what to do */
static void rule(int x, int y, int good, const char *text) {
    int cx = x + 11, cy = y + 10, i;
    c_circle(&win, cx, cy, 11, good ? C_COLOR_GOOD : C_COLOR_BAD);
    for (i = 0; i < 2; i++) {
        if (good) {
            c_line(&win, cx - 5, cy + i, cx - 2, cy + 3 + i, C_RGB(255, 255, 255));
            c_line(&win, cx - 2, cy + 3 + i, cx + 5, cy - 4 + i, C_RGB(255, 255, 255));
        } else {
            c_line(&win, cx - 4 + i, cy - 4, cx + 3 + i, cy + 3, C_RGB(255, 255, 255));
            c_line(&win, cx + 3 + i, cy - 4, cx - 4 + i, cy + 3, C_RGB(255, 255, 255));
        }
    }
    c_text(&win, x + 34, y, text, C_FONT_BOLD, c_theme.text);
}

/* both pictures, big, on a card */
static void show_sign(int y) {
    c_round_rect(&win, 24, y, win.w - 48, 112, 12, c_theme.surface);
    picture(q.sign, 0, win.w / 2 - 80 - 10, y + 16, 80);
    picture(q.sign, 1, win.w / 2 + 10, y + 16, 80);
}
static void rules(int y) {
    rule(28, y, 1, c_tr("Your pictures: type the password"));
    rule(28, y + 34, 0, c_tr("Others or none: type nothing!"));
}

/* the two buttons at the bottom; Enter = the right one */
static int left(const char *text)  { return c_button(&win, &ui, 24, win.h - 50, 160, 32, text, 0); }
static int right(const char *text) { return c_button(&win, &ui, win.w - 24 - 140, win.h - 50, 140, 32, text, 1) || ui.key == K_ENTER; }

/* The guide: what it is for; these are yours; a try: which window is real?; done. Only the right answer
   switches the sign on: whoever gives it has understood it. And from Settings later: look, or switch off. */
enum { G_WHY, G_LOOK, G_TRY, G_DONE, G_OFF };
static int step, real_side;
static unsigned fake;

static int sign_do(int what) {
    long r = c_syscall(SYS_SUDO_ASK, C_SUDO_ASK_SIGN, what, 0, 0, 0);
    if (r < 0) snprintf(note, sizeof(note), "%s", c_tr("That could not be saved."));
    else c_syscall(SYS_SUDO_ASK, C_SUDO_ASK_GET, (long)&q, 0, 0, 0);
    return r >= 0;
}
static void go(int to) {
    step = to;
    note[0] = 0;
    if (to != G_TRY) return;
    unsigned r;
    c_random_bytes(&r, sizeof(r));
    real_side = r >> 31;
    fake = q.sign ^ ((1 + r % 15) | (1 + r / 15 % 7) << 4 | (1 + r / 105 % 15) << 7 | (1 + r / 1575 % 7) << 11);      /* two other pictures, in other colours */
}

/* a small password window to choose from -> clicked? */
static int small_window(int x, int y, int w, unsigned sign) {
    int h = 128, over = c_ui_hover(&ui, x, y, w, h);
    c_round_rect(&win, x - 2, y - 2, w + 4, h + 4, 14, over ? c_theme.accent : c_theme.line);
    c_round_rect(&win, x, y, w, h, 12, c_theme.surface);
    centred_in(x, w, y + 10, c_tr("Password"), C_FONT_BOLD, c_theme.text);
    picture(sign, 0, x + w / 2 - 44 - 5, y + 36, 44);
    picture(sign, 1, x + w / 2 + 5, y + 36, 44);
    c_round_rect(&win, x + 16, y + 92, w - 32, 24, 6, c_theme.background);
    c_text(&win, x + 26, y + 94, "\u2022\u2022\u2022\u2022\u2022\u2022", C_FONT_NORMAL, c_theme.text_dim);
    return over && ui.clicked;
}

static void draw_guide(int *cancel) {
    int w = win.w - 48, y;
    char t[40];
    c_fill(&win, 0, 0, win.w, win.h, c_theme.background);
    if (note[0]) centred(win.h - 82, note, C_FONT_BOLD, C_COLOR_BAD);
    if (q.first == C_SUDO_FIRST_GUIDE && step <= G_TRY) {
        snprintf(t, sizeof(t), c_tr("Step %d of 3"), step + 1);
        centred(14, t, C_FONT_NORMAL, c_theme.text_dim);
    }
    if (step == G_OFF) {
        centred(40, c_tr("The pictures are off"), C_FONT_LARGE, c_theme.text);
        c_draw_icon(&win, (win.w - 64) / 2, 92, 64, C_SYM_SHIELD, C_ICON_TILE, C_RGB(142, 142, 147));
        c_text_wrap(&win, 40, 184, win.w - 80, c_tr("A real password window has the green check mark and \"Colibri\" at the top right. Look there before you type."), C_FONT_NORMAL, c_theme.text_dim);
        if (right("Done")) *cancel = 1;
    } else if (step == G_DONE || q.first == C_SUDO_FIRST_SIGN) {
        centred(22, c_tr(step == G_DONE ? "Done, the pictures are on" : "Your two pictures"), C_FONT_LARGE, c_theme.text);
        show_sign(66);
        rules(204);
        if (step != G_DONE && left("Switch Off")) { if (sign_do(C_SIGN_OFF)) go(G_OFF); }
        else if (right("Done")) *cancel = 1;
    } else if (step == G_WHY) {
        centred(40, c_tr("Two pictures against fakes"), C_FONT_LARGE, c_theme.text);
        c_draw_icon(&win, (win.w - 64) / 2, 86, 64, C_SYM_SHIELD, C_ICON_TILE, C_RGB(18, 160, 140));
        y = 172;
        y += c_text_wrap(&win, 40, y, w - 32, c_tr("A virus can imitate the window that asks for your password."), C_FONT_NORMAL, c_theme.text) + 10;
        c_text_wrap(&win, 40, y, w - 32, c_tr("So Colibri shows two secret pictures in the real window. The virus does not know them."), C_FONT_NORMAL, c_theme.text);
        if (left("Cancel")) *cancel = 1;
        else if (right("Next")) go(G_LOOK);
    } else if (step == G_LOOK) {
        centred(40, c_tr("Remember these two pictures"), C_FONT_LARGE, c_theme.text);
        show_sign(86);
        centred(218, c_tr("From now on they are in every real password window."), C_FONT_NORMAL, c_theme.text_dim);
        centred(242, c_tr("Show them to nobody."), C_FONT_NORMAL, c_theme.text_dim);
        if (left("Other Pictures")) sign_do(C_SIGN_NEW);
        else if (right("Next")) go(G_TRY);
    } else {
        int hit = 0;
        centred(40, c_tr("Which window is real?"), C_FONT_LARGE, c_theme.text);
        centred(76, c_tr("Click the one with your pictures."), C_FONT_NORMAL, c_theme.text_dim);
        for (int i = 0; i < 2; i++)
            if (small_window(24 + i * (w / 2 + 8), 112, w / 2 - 8, i == real_side ? q.sign : fake)) hit = i == real_side ? 1 : -1;
        if (hit > 0) { if (sign_do(C_SIGN_KEEP)) go(G_DONE); }
        else if (hit < 0) {
            go(G_TRY);                                  /* shuffled again: clicking the other one is no answer */
            snprintf(note, sizeof(note), "%s", c_tr("No, those are not your pictures. Look at them again."));
        }
        if (left("Back")) go(G_LOOK);
    }
    if (ui.key == K_ESC) *cancel = 1;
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
    if (c_window_open(&win, W, q.sign ? H : H - 90, "Password", WINDOW_TRANSPARENT) < 0) return 1;
    memset(&ui, 0, sizeof(ui));
    ui.focus = 1;
    since = c_millis();
    while (!cancel) {
        if (q.first >= C_SUDO_FIRST_SIGN) draw_guide(&cancel); else draw(&cancel);
        if (win.id < 0) return 0;
        c_ui_end(&ui);
        c_present(&win);
        if (cancel) break;
        if (!c_event(&e, 530)) {                        /* the cursor blinks; is the one who asked still there? */
            CSudoAsk now;
            if (c_syscall(SYS_SUDO_ASK, C_SUDO_ASK_GET, (long)&now, 0, 0, 0) < 0) return 0;
            continue;
        }
        if (e.type == EV_CLOSE) break;
        if (q.first == C_SUDO_FIRST_NONE && e.type == EV_KEY && e.key == K_TAB) { ui.focus = 3 - ui.focus; continue; }
        c_ui_event(&ui, &e);
    }
    c_syscall(SYS_SUDO_ASK, C_SUDO_ASK_ANSWER, 0, 0, 0, 0);
    return 0;
}
