/* Colibri Lite -- the text console. It takes the place of Colibri OS's
   desktop: the whole screen is one terminal.

   - The kernel draws the characters itself (con_grid of cells, mono font) and
     sends every byte to the serial port too, so a cable is enough to watch
     (the Pi later: no screen at all).
   - The shell (/system/bin/sh) is a normal program. The console hands it
     two pipes: its keyboard (input) and its screen (output).
   - Line by con_line (con_canonical mode): the console collects a con_line, shows it,
     lets Backspace work, and gives it to the program on Enter. A program
     can switch that off (raw mode, like Linux termios).
   - Understands the usual terminal codes (colours, cursor, clear) of a
     VT100, so programs written for Linux terminals look right.
   - Ctrl+C ends the program that runs in the shell; if the shell itself
     ends, the console starts a new one. */
#include "kernel.h"

#define MAX_COLS 256
#define MAX_ROWS 120

typedef struct { u32 ch; u8 fg, bg, bold, pad; } con_Cell;

static con_Cell con_grid[MAX_ROWS][MAX_COLS];
static u8 con_row_dirty[MAX_ROWS];
static int con_cols = 80, con_rows = 25, con_cell_w = 8, con_cell_h = 16, con_ox, con_oy;
static int con_cx, con_cy, con_saved_cx, con_saved_cy;                 /* cursor */
static u8 con_cur_fg = 7, con_cur_bg = 0, con_cur_bold, con_cur_inverse;
static int con_cursor_shown = 1, con_cursor_drawn_x = -1, con_cursor_drawn_y = -1;
static int con_devices;

/* the 16 colours of a terminal: calm, readable on a dark background */
static const Color con_palette[16] = {
    RGB(18, 20, 26),   RGB(232, 90, 90),  RGB(96, 200, 120), RGB(230, 196, 92),
    RGB(92, 148, 240), RGB(196, 120, 230), RGB(70, 200, 196), RGB(214, 218, 226),
    RGB(100, 106, 120), RGB(255, 128, 128), RGB(140, 232, 160), RGB(255, 222, 128),
    RGB(140, 180, 255), RGB(226, 160, 255), RGB(120, 232, 226), RGB(255, 255, 255),
};

/* --- The con_grid ------------------------------------------------------------ */
static void con_cell_clear(con_Cell *c) { c->ch = ' '; c->fg = 7; c->bg = con_cur_bg; c->bold = 0; }

static void con_clear_rows(int from, int to) {          /* [from, to) */
    int y, x;
    for (y = from; y < to && y < con_rows; y++) {
        for (x = 0; x < con_cols; x++) con_cell_clear(&con_grid[y][x]);
        con_row_dirty[y] = 1;
    }
}

static void con_scroll_up(void) {
    int y;
    for (y = 1; y < con_rows; y++) { memcpy(con_grid[y - 1], con_grid[y], sizeof(con_Cell) * con_cols); con_row_dirty[y - 1] = 1; }
    con_clear_rows(con_rows - 1, con_rows);
}

static void con_newline(void) {
    con_cx = 0;
    if (++con_cy >= con_rows) { con_cy = con_rows - 1; con_scroll_up(); }
}

static void con_put_char(u32 ch) {
    con_Cell *c;
    if (con_cx >= con_cols) con_newline();
    c = &con_grid[con_cy][con_cx];
    c->ch = ch;
    c->fg = con_cur_inverse ? con_cur_bg : con_cur_fg;
    c->bg = con_cur_inverse ? con_cur_fg : con_cur_bg;
    c->bold = con_cur_bold;
    con_row_dirty[con_cy] = 1;
    con_cx++;
}

/* --- Terminal codes (ESC [ ... letter) ---------------------------------- */
static int con_esc_state;                                 /* 0 text, 1 after ESC, 2 inside ESC [ */
static int con_esc_args[8], con_esc_n, con_esc_private;
static u32 con_utf_ch;
static int con_utf_left;

static void con_csi_sgr(void) {                           /* colours and bold */
    int i;
    if (!con_esc_n) con_esc_args[con_esc_n++] = 0;
    for (i = 0; i < con_esc_n; i++) {
        int a = con_esc_args[i];
        if (a == 0) { con_cur_fg = 7; con_cur_bg = 0; con_cur_bold = 0; con_cur_inverse = 0; }
        else if (a == 1) con_cur_bold = 1;
        else if (a == 22) con_cur_bold = 0;
        else if (a == 7) con_cur_inverse = 1;
        else if (a == 27) con_cur_inverse = 0;
        else if (a >= 30 && a <= 37) con_cur_fg = a - 30;
        else if (a == 39) con_cur_fg = 7;
        else if (a >= 40 && a <= 47) con_cur_bg = a - 40;
        else if (a == 49) con_cur_bg = 0;
        else if (a >= 90 && a <= 97) con_cur_fg = a - 90 + 8;
        else if (a >= 100 && a <= 107) con_cur_bg = a - 100 + 8;
    }
}

static int con_arg(int i, int def) { return i < con_esc_n && con_esc_args[i] > 0 ? con_esc_args[i] : def; }

static void con_csi_end(u8 c) {
    int x;
    switch (c) {
    case 'm': con_csi_sgr(); break;
    case 'A': con_cy -= con_arg(0, 1); break;
    case 'B': con_cy += con_arg(0, 1); break;
    case 'C': con_cx += con_arg(0, 1); break;
    case 'D': con_cx -= con_arg(0, 1); break;
    case 'G': con_cx = con_arg(0, 1) - 1; break;
    case 'H': case 'f': con_cy = con_arg(0, 1) - 1; con_cx = con_arg(1, 1) - 1; break;
    case 'J':
        if (con_arg(0, 0) == 2 || con_arg(0, 0) == 3) { con_clear_rows(0, con_rows); con_cx = con_cy = 0; }
        else if (con_arg(0, 0) == 0) { for (x = con_cx; x < con_cols; x++) con_cell_clear(&con_grid[con_cy][x]); con_row_dirty[con_cy] = 1; con_clear_rows(con_cy + 1, con_rows); }
        break;
    case 'K':
        if (con_arg(0, 0) == 0) for (x = con_cx; x < con_cols; x++) con_cell_clear(&con_grid[con_cy][x]);
        else if (con_arg(0, 0) == 1) for (x = 0; x <= con_cx && x < con_cols; x++) con_cell_clear(&con_grid[con_cy][x]);
        else for (x = 0; x < con_cols; x++) con_cell_clear(&con_grid[con_cy][x]);
        con_row_dirty[con_cy] = 1;
        break;
    case 's': con_saved_cx = con_cx; con_saved_cy = con_cy; break;
    case 'u': con_cx = con_saved_cx; con_cy = con_saved_cy; break;
    case 'h': if (con_esc_private && con_arg(0, 0) == 25) con_cursor_shown = 1; break;
    case 'l': if (con_esc_private && con_arg(0, 0) == 25) con_cursor_shown = 0; break;
    }
    if (con_cx < 0) con_cx = 0;
    if (con_cy < 0) con_cy = 0;
    if (con_cx > con_cols) con_cx = con_cols;
    if (con_cy >= con_rows) con_cy = con_rows - 1;
}

static void con_console_byte(u8 b) {
    if (con_esc_state == 1) {
        if (b == '[') { con_esc_state = 2; con_esc_n = 0; con_esc_private = 0; memset(con_esc_args, 0, sizeof(con_esc_args)); }
        else if (b == 'c') { con_clear_rows(0, con_rows); con_cx = con_cy = 0; con_esc_state = 0; }     /* reset */
        else con_esc_state = 0;
        return;
    }
    if (con_esc_state == 2) {
        if (b == '?') con_esc_private = 1;
        else if (b >= '0' && b <= '9') { if (!con_esc_n) con_esc_n = 1; con_esc_args[con_esc_n - 1] = con_esc_args[con_esc_n - 1] * 10 + (b - '0'); }
        else if (b == ';') { if (!con_esc_n) con_esc_n = 1; if (con_esc_n < 8) con_esc_n++; }
        else if (b >= 0x40 && b <= 0x7E) { con_csi_end(b); con_esc_state = 0; }
        return;
    }
    if (con_utf_left) {                                   /* the rest of a UTF-8 character */
        con_utf_ch = (con_utf_ch << 6) | (b & 63);
        if (--con_utf_left == 0) con_put_char(con_utf_ch);
        return;
    }
    if (b >= 0xC0) { con_utf_left = b >= 0xF0 ? 3 : b >= 0xE0 ? 2 : 1; con_utf_ch = b & (b >= 0xF0 ? 7 : b >= 0xE0 ? 15 : 31); return; }
    if (b >= 0x80) return;
    switch (b) {
    case 27: con_esc_state = 1; break;
    case '\n': con_newline(); break;
    case '\r': con_cx = 0; break;
    case '\b': if (con_cx > 0) con_cx--; break;
    case '\t': do con_put_char(' '); while (con_cx % 8 && con_cx < con_cols); break;
    case 7: break;                                    /* bell */
    default: if (b >= 32) con_put_char(b);
    }
}

static void con_write_raw(const char *s, int n) {
    int i;
    for (i = 0; i < n; i++) {
        con_console_byte((u8)s[i]);
        if (s[i] == '\n') serial_putc('\r');
        serial_putc(s[i]);
    }
}

/* everyone else's output (programs, the log): nothing reaches the screen in a lockdown */
void console_write(const char *s, int n) { if (!nls_locked()) con_write_raw(s, n); }

static void con_console_print(const char *s) { con_write_raw(s, (int)strlen(s)); }

/* --- Drawing ------------------------------------------------------------- */
static void con_draw_cell(int x, int y, int with_cursor) {
    con_Cell *c = &con_grid[y][x];
    char t[5];
    u32 ch = c->ch;
    Color fg = con_palette[(c->bold && c->fg < 8) ? c->fg + 8 : c->fg & 15], bg = con_palette[c->bg & 15];
    int px = con_ox + x * con_cell_w, py = con_oy + y * con_cell_h;
    if (with_cursor) { Color k = fg; fg = bg; bg = k; }
    gfx_fill(px, py, con_cell_w, con_cell_h, bg);
    if (ch <= ' ') return;
    if (ch < 0x80) { t[0] = (char)ch; t[1] = 0; }
    else if (ch < 0x800) { t[0] = 0xC0 | (ch >> 6); t[1] = 0x80 | (ch & 63); t[2] = 0; }
    else { t[0] = 0xE0 | (ch >> 12); t[1] = 0x80 | ((ch >> 6) & 63); t[2] = 0x80 | (ch & 63); t[3] = 0; }
    gfx_text(px, py, t, FONT_MONO, fg);
}

static void con_draw(void) {
    int x, y, any = 0;
    int want_x = con_cursor_shown && con_cx < con_cols ? con_cx : -1, want_y = con_cy;
    if (con_cursor_drawn_y >= 0 && (con_cursor_drawn_x != want_x || con_cursor_drawn_y != want_y)) con_row_dirty[con_cursor_drawn_y] = 1;
    if (want_x >= 0) con_row_dirty[want_y] = 1;
    gfx_clip(0, 0, 0, 0);
    for (y = 0; y < con_rows; y++) {
        if (!con_row_dirty[y]) continue;
        con_row_dirty[y] = 0;
        any = 1;
        for (x = 0; x < con_cols; x++) con_draw_cell(x, y, y == want_y && x == want_x);
    }
    con_cursor_drawn_x = want_x;
    con_cursor_drawn_y = want_x >= 0 ? want_y : -1;
    if (any) gfx_present();
}

void console_redraw_all(void) {
    int y;
    for (y = 0; y < con_rows; y++) con_row_dirty[y] = 1;
    kernel_wake();
}

/* --- The shell and its two pipes ------------------------------------------ */
static Pipe *con_keys_pipe, *con_screen_pipe;                 /* shell reads con_keys_pipe, writes con_screen_pipe */
static void con_services_check(void);
static int con_shell_pid;
static char con_line[512];                                /* con_canonical mode: the con_line being typed */
static int con_line_len;
static u64 con_shell_restart_at;

/* Lockdown: the screen is wiped -- nothing of what was on it stays (commands, answers,
   who was signed in) -- and it says only that. Why and since when go to the owners
   (control line), never on the screen: the reason would tell an intruder what gave
   them away. */
static void con_lock_screen(void) {
    char t[96];
    int pad = con_cols > 14 ? (con_cols - 14) / 2 : 0;
    con_console_print("\033[0m\033[?25l\033[2J\033[H");          /* no cursor either */
    format(t, sizeof(t), "\033[%d;%dH\033[97;1mLockdown (NLS)\033[0m", con_rows / 2, pad + 1);
    con_console_print(t);
}

/* --- The keyboard check (usb.c) ---------------------------------------------
   While a keyboard must first type its code, nothing else may be typed or shown:
   the screen is put aside and only the check stands there -- no sign-in prompt,
   no shell. What programs write meanwhile waits in their pipe. Once the code is
   right, the screen comes back exactly as it was and the prompt appears.
   Drawn on the screen only (not the serial line, not the log). */
static int con_ready;                                    /* the console is set up (below) */
static int con_gate;                                     /* the check is on the screen */
static con_Cell con_gate_grid[MAX_ROWS][MAX_COLS];
static int con_gate_cx, con_gate_cy, con_gate_cursor;
static void con_screen_print(const char *s) { while (*s) con_console_byte((u8)*s++); }
void console_keyboard_check(const char *code, int wrong) {
    char t[160];
    int pad, row;
    if (!con_ready) return;
    if (!code) {                                         /* done: the screen as it was */
        if (!con_gate) return;
        con_gate = 0;
        if (nls_locked()) return;
        memcpy(con_grid, con_gate_grid, sizeof(con_grid));
        con_cx = con_gate_cx; con_cy = con_gate_cy; con_cursor_shown = con_gate_cursor;
        console_redraw_all();
        return;
    }
    if (!con_gate) {                                     /* put the screen aside */
        memcpy(con_gate_grid, con_grid, sizeof(con_grid));
        con_gate_cx = con_cx; con_gate_cy = con_cy; con_gate_cursor = con_cursor_shown;
        con_gate = 1;
    }
    if (nls_locked()) return;                            /* the lock screen stays */
    pad = con_cols > 46 ? (con_cols - 46) / 2 : 0;
    row = con_rows / 2 - 2;
    con_screen_print("\033[0m\033[?25l\033[2J");
    format(t, sizeof(t), "\033[%d;%dH\033[97;1mKeyboard check\033[0m", row, pad + 1); con_screen_print(t);
    format(t, sizeof(t), "\033[%d;%dHType \033[97;1m%s\033[0m on the keyboard, then Enter.", row + 2, pad + 1, code); con_screen_print(t);
    if (wrong) { format(t, sizeof(t), "\033[%d;%dH\033[93mWrong number -- a new one is shown.\033[0m", row + 4, pad + 1); con_screen_print(t); }
}

/* the kernel locked or unlocked (nls.c) */
static int con_shell_restart_at_unlock;
void console_nls_changed(void) {
    if (!con_ready) return;
    if (nls_locked()) con_lock_screen();
    else {
        con_console_print("\033[2J\033[H\033[?25h\033[92mUnlocked by the owners.\033[0m\r\n");
        if (con_gate) { con_gate = 0; usb_trust_remind(); }  /* the check again, over the fresh screen */
        con_shell_restart_at_unlock = 1;
    }
}

static void con_shell_start(void) {
    static const char *const argv[] = {"login", 0};
    if (nls_locked()) return;                             /* the lock screen stays */
    if (con_keys_pipe) { pipe_unref(con_keys_pipe, 1); con_keys_pipe = 0; }
    if (con_screen_pipe) { pipe_unref(con_screen_pipe, 0); con_screen_pipe = 0; }
    con_keys_pipe = pipe_new();
    con_screen_pipe = pipe_new();
    if (!con_keys_pipe || !con_screen_pipe) { klog("Console: no pipes for the shell"); return; }
    con_keys_pipe->tty = con_screen_pipe->tty = 1;
    con_keys_pipe->rows = con_screen_pipe->rows = con_rows;
    con_keys_pipe->cols = con_screen_pipe->cols = con_cols;
    con_line_len = 0;
    /* the console keeps the write end of the keys and the read end of the screen;
       pipe_new gave one reader and one writer each: the shell takes the other ends */
    con_shell_pid = process_start_on("/system/bin/login", 1, argv, con_keys_pipe, con_screen_pipe);
    pipe_unref(con_keys_pipe, 0);                         /* the console does not read its own keys */
    pipe_unref(con_screen_pipe, 1);                       /* ... nor write into the screen pipe */
    if (con_shell_pid < 0) {
        con_console_print("\r\n\033[91m/system/bin/login is missing or broken.\033[0m Hold F8 for the emergency console.\r\n");
        klog("Console: starting the shell failed (%d)", con_shell_pid);
        con_shell_pid = 0;
    }
}

static void con_send_keys(const char *s, int n) {
    if (con_keys_pipe && n > 0) { pipe_write(con_keys_pipe, (const u8 *)s, n); kernel_wake(); }
}

static int con_canonical(void) { return con_keys_pipe && (con_keys_pipe->lflag & 0x2); }
static int con_echo(void) { return con_keys_pipe && (con_keys_pipe->lflag & 0x8); }

/* one key from the keyboard */
static void con_handle_key(InputEvent *e) {
    char t[8];
    int n = 0, k = e->key;
    random_stir(&k, sizeof(k));                         /* the moment of every key press: more chance for the random pool */
    if (con_gate) return;                               /* the keyboard check first: nothing else is typed */
    if (k >= K_F1 && k <= K_F12) return;                /* function keys type nothing (F8 opens the emergency console) */
    if (e->ctrl && (k == 'c' || k == 'C')) {          /* Ctrl+C: end what runs in the shell */
        if (con_echo()) con_console_print("^C\r\n");
        con_line_len = 0;
        if (!process_interrupt(con_shell_pid)) con_send_keys(con_canonical() ? "\n" : "\003", 1);   /* nothing to end: a fresh prompt */
        return;
    }
    if (e->ctrl && (k == 'd' || k == 'D')) {          /* Ctrl+D: end of input */
        if (con_canonical()) {                         /* on an empty line: "the end of the input" */
            if (!con_line_len && con_keys_pipe) { con_keys_pipe->eof = 1; kernel_wake(); }
            return;
        }
        con_send_keys("\004", 1);
        return;
    }
    if (e->ctrl && (k == 'l' || k == 'L') && con_canonical()) { con_console_print("\033[2J\033[H"); con_send_keys("\n", 1); return; }
    if (e->ctrl && k >= 'a' && k <= 'z') { t[0] = (char)(k - 'a' + 1); n = 1; }
    else if (k == K_ENTER) { t[0] = '\n'; n = 1; }
    else if (k == K_BACKSPACE) { t[0] = 0x7F; n = 1; }
    else if (k == K_TAB) { t[0] = '\t'; n = 1; }
    else if (k == K_ESC) { t[0] = 27; n = 1; }
    else if (k == K_UP) { memcpy(t, "\033[A", 3); n = 3; }
    else if (k == K_DOWN) { memcpy(t, "\033[B", 3); n = 3; }
    else if (k == K_RIGHT) { memcpy(t, "\033[C", 3); n = 3; }
    else if (k == K_LEFT) { memcpy(t, "\033[D", 3); n = 3; }
    else if (k == K_HOME) { memcpy(t, "\033[H", 3); n = 3; }
    else if (k == K_END) { memcpy(t, "\033[F", 3); n = 3; }
    else if (k == K_DELETE) { memcpy(t, "\033[3~", 4); n = 4; }
    else if (k == K_PAGE_UP) { memcpy(t, "\033[5~", 4); n = 4; }
    else if (k == K_PAGE_DOWN) { memcpy(t, "\033[6~", 4); n = 4; }
    else if (k > 0 && k < 0x80) { t[0] = (char)k; n = 1; }
    else if (k >= 0x80 && k < 0x800) { t[0] = 0xC0 | (k >> 6); t[1] = 0x80 | (k & 63); n = 2; }
    else if (k >= 0x800 && k < 0x10000) { t[0] = 0xE0 | (k >> 12); t[1] = 0x80 | ((k >> 6) & 63); t[2] = 0x80 | (k & 63); n = 3; }
    if (!n) return;

    if (!con_canonical()) { con_send_keys(t, n); return; }
    /* con_line by con_line: the console edits the con_line */
    if (t[0] == 0x7F) {
        if (!con_line_len) return;
        do con_line_len--; while (con_line_len > 0 && (con_line[con_line_len] & 0xC0) == 0x80);
        if (con_echo()) con_console_print("\b \b");
        return;
    }
    if (t[0] == '\n') {
        if (con_echo()) con_console_print("\r\n");
        con_line[con_line_len++] = '\n';
        con_send_keys(con_line, con_line_len);
        con_line_len = 0;
        return;
    }
    if (t[0] == 27) return;                           /* arrows etc. in con_line mode: not yet (history is the shell's) */
    if (con_line_len + n >= (int)sizeof(con_line) - 1) return;
    memcpy(con_line + con_line_len, t, n);
    con_line_len += n;
    if (con_echo()) console_write(t, n);
}

/* what the shell and its programs wrote: onto the screen */
static void con_pump_screen(void) {
    u8 buf[512];
    i64 n;
    int rounds = 0;
    if (con_gate) return;                               /* waits in the pipe until the check is done */
    while (con_screen_pipe && rounds++ < 64 && (n = pipe_read(con_screen_pipe, buf, sizeof(buf))) > 0) {
        console_write((const char *)buf, (int)n);
        kernel_wake();                                /* a writer may wait for room */
    }
}

/* --- Notes: a line on the console (and in the log) ------------------------- */
static void con_note(const char *who, const char *text) {
    char t[220];
    format(t, sizeof(t), "\r\n\033[93m[%s]\033[0m %s\r\n", who, text);
    con_console_print(t);
    klog("Note: %s", text);
}
void toast(const char *text) { con_note("colibri", text); }
/* shown, not logged (the keyboard code) */
void console_notice(const char *text) {
    char t[220];
    format(t, sizeof(t), "\r\n\033[93m[colibri]\033[0m %s\r\n", text);
    con_console_print(t);
}
void notify_from_program(const char *program_path, const char *name, const char *text) {
    (void)program_path;
    con_note(name, text);
}

/* sudo shutdown -r +10: switch off / restart later (with a warning a minute before) */
static u64 con_power_at;
static int con_power_mode, con_power_warned;
int console_power_later(int mode, int seconds) {
    char t[96];
    if (mode == -1) return con_power_at ? (int)((con_power_at - ticks + 999) / 1000) : 0;
    if (mode == 0) {
        if (!con_power_at) return -C_ENOENT;
        con_power_at = 0;
        toast(con_power_mode == 2 ? "the planned restart was cancelled" : "the planned shutdown was cancelled");
        return 0;
    }
    if ((mode != 1 && mode != 2) || seconds < 0 || seconds > 7 * 24 * 3600) return -C_EINVAL;
    con_power_mode = mode;
    con_power_at = ticks + (u64)seconds * 1000;
    con_power_warned = seconds <= 60;
    if (seconds < 120) format(t, sizeof(t), "%s in %d seconds", mode == 2 ? "restart" : "shutdown", seconds);
    else format(t, sizeof(t), "%s in %d minutes", mode == 2 ? "restart" : "shutdown", (seconds + 30) / 60);
    toast(t);
    return 0;
}
static void con_power_check(void) {
    if (!con_power_at) return;
    if (!con_power_warned && con_power_at - ticks <= 60000 && con_power_at > ticks) {
        con_power_warned = 1;
        toast(con_power_mode == 2 ? "restart in 1 minute" : "shutdown in 1 minute");
    }
    if (ticks < con_power_at) return;
    con_power_at = 0;
    fat_flush();
    if (con_power_mode == 2) reboot();
    else acpi_poweroff();
}

void console_set_devices(int d) { con_devices = d; }

/* --- Start and the main loop --------------------------------------------- */
void console_init(void) {
    int y;
    con_cell_w = text_width("M", FONT_MONO);
    con_cell_h = font_height(FONT_MONO) + 2;
    if (con_cell_w < 4) con_cell_w = 8;
    if (con_cell_h < 8) con_cell_h = 16;
    con_cols = (screen_w - 16) / con_cell_w;
    con_rows = (screen_h - 16) / con_cell_h;
    if (con_cols > MAX_COLS) con_cols = MAX_COLS;
    if (con_rows > MAX_ROWS) con_rows = MAX_ROWS;
    con_ox = (screen_w - con_cols * con_cell_w) / 2;
    con_oy = (screen_h - con_rows * con_cell_h) / 2;
    gfx_clip(0, 0, 0, 0);
    gfx_fill(0, 0, screen_w, screen_h, con_palette[0]);
    for (y = 0; y < con_rows; y++) { int x; for (x = 0; x < con_cols; x++) con_cell_clear(&con_grid[y][x]); con_row_dirty[y] = 1; }
    klog("Console: %d x %d characters", con_cols, con_rows);
    con_console_print("\033[96mColibri Lite\033[0m " VERSION "  \033[90m-- text only, open source (MIT)\033[0m\r\n");
    if (crypto_selftest() == 0) con_console_print("\033[92mCryptography self-test passed\033[0m \033[90m(XChaCha20-Poly1305, BLAKE2b, X25519, Ed25519)\033[0m\r\n");
    else con_console_print("\033[91;1mCRYPTOGRAPHY SELF-TEST FAILED\033[0m -- nothing that needs encryption will run. See the log.\r\n");
    if (!(con_devices & 1)) con_console_print("\033[93mNo PS/2 keyboard answered\033[0m -- a USB keyboard works as well.\r\n");
    con_console_print("\r\n");
    nls_init();
    integrity_init();
    vault_init();                     /* opens the encrypted files (or keeps them sealed) */
    prefs_load();
    clock_boot();
    users_init();
    con_ready = 1;
    usb_trust_remind();                                 /* a keyboard waits: the check first */
    con_services_check();
    if (nls_locked()) con_lock_screen();
    con_shell_start();
}

/* Services: programs the kernel starts by itself and keeps running
   (no keyboard; what they print goes nowhere -- they use the log) */
#define con_services service_programs
static int con_service_pid[12];
static u64 con_service_at[8];
static void con_services_check(void) {
    for (int i = 0; con_services[i]; i++) {
        if (!con_services[i][0]) continue;                 /* "" in config/colibri.conf: none */
        /* in a lockdown only what reports and unlocks keeps running: no SSH */
        if (nls_locked() && !strcmp(con_services[i], "/system/bin/sshd")) {
            if (con_service_pid[i] > 0 && process_alive(con_service_pid[i])) process_kill(con_service_pid[i], "lockdown");
            con_service_pid[i] = 0;
            continue;
        }
        if (con_service_pid[i] > 0 && process_alive(con_service_pid[i])) continue;
        if (con_service_pid[i] > 0) { klog("Service %s ended -- starting it again", con_services[i]); con_service_pid[i] = 0; }
        if (ticks < con_service_at[i]) continue;
        con_service_at[i] = ticks + 5000;                  /* at most every 5 s */
        {
            const char *argv[] = { con_services[i], 0 };
            int pid = process_start_on(con_services[i], 1, argv, 0, 0);
            if (pid > 0) { con_service_pid[i] = pid; process_sudo_forever(pid); }
            else klog("Service %s could not start (%d)", con_services[i], pid);
        }
    }
}

void console_loop(void) {
    InputEvent e;
    for (;;) {
        cli();
        while (input_poll(&e))
            if (e.type == IN_KEY) con_handle_key(&e);
        /* F8 held: the emergency console -- never during a lockdown or the keyboard check */
        if (CFG_RESCUE_CONSOLE && !nls_locked() && !con_gate && (u64)input_f8_held_ms() >= (u64)CFG_RESCUE_HOLD_SECONDS * 1000) {
            rescue_console(0);
            gfx_fill(0, 0, screen_w, screen_h, con_palette[0]);
            console_redraw_all();
        }
        if (arch_power_button() && !con_power_at && !nls_locked()) {   /* not in a lockdown */      /* a short press: switch off cleanly */
            klog("Power button pressed: switching off");
            console_power_later(1, 0);
        }
        con_power_check();
        usb_service();
        hardware_service();
        net_service();
        fat_service();
        guard_heartbeat();
        nls_service();
        vault_reseal_idle();
        sudo_service();
        clock_service();
        integrity_service();
        process_reap();
        con_services_check();
        con_pump_screen();
        if (con_shell_pid && !process_alive(con_shell_pid)) {     /* the shell ended (exit): a new one in a moment */
            con_shell_pid = 0;
            con_shell_restart_at = ticks + 300;
        }
        if (con_shell_restart_at_unlock) { con_shell_restart_at_unlock = 0; con_shell_restart_at = ticks + 300; }
        if (!con_shell_pid && con_shell_restart_at && ticks >= con_shell_restart_at) {
            con_shell_restart_at = 0;
            con_console_print("\r\n");
            con_shell_start();
        }
        con_draw();
        sti();
        __asm__ volatile("nop");
        cli();
        kernel_wait(ticks + (net_busy() ? 5 : 20));
    }
}
