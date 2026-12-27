/* Virtual Bird -- a code editor for every language (like VS Code, small).
   On the left the project's folder, in the middle tabs of files (the SDK's text area with
   the colours of ~40 languages), below the output of Run / Build / Test and the problems
   found in it. How a file or project is run is not in here: plugins say it (plugins.c).
   Start: virtualbird [folder or file]. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <ctype.h>
#include <sys/stat.h>
#include "vb.h"

#define TREE_W 240
#define TABS_H 34
#define HEAD_H 32                   /* the bottom panel's strip: Output, Problems, Plugins */
#define MAX_TABS 16
#define MAX_PROBLEMS 200
#define MOST_FILE (32u << 20)

static CWindow win;
static CUi ui;
static char folder[300];            /* the project ("" = none open) */

typedef struct { char path[320]; CTextView *t; } Tab;
static Tab tabs[MAX_TABS];
static int tab_n, cur = -1;

static CTerm *out;                  /* what Run / Build / Test write */
static int running, out_focus, panel = 0;
static char ran_in[320];
static const Plugin *ran_with[3];   /* whose error patterns count: the one that ran, the file's, the project's */

typedef struct { char file[320]; int line, col; char text[200]; } Problem;
static Problem problems[MAX_PROBLEMS];
static int problem_n, problem_scroll, plugin_scroll;

static char message[200];
static unsigned long long message_until, tree_read_at;
static int ask_close = -1, ask_quit, again;
static int want_folder, want_file, want_new;

enum { PANEL_OUTPUT, PANEL_PROBLEMS, PANEL_PLUGINS };

static int small_font(void) {       /* Inter 12, for the lines under names */
    static int f = -2;
    if (f == -2) f = c_font("Inter-Regular", 12);
    return f < 0 ? C_FONT_NORMAL : f;
}

static void say(const char *t) {
    snprintf(message, sizeof(message), "%s", t);
    message_until = c_millis() + 4000;
}
static int is_dir(const char *p) { struct stat st; return stat(p, &st) == 0 && S_ISDIR(st.st_mode); }
static int is_file(const char *p) { struct stat st; return stat(p, &st) == 0 && S_ISREG(st.st_mode); }
static const char *base(const char *p) { const char *s = strrchr(p, '/'); return s && s[1] ? s + 1 : p; }

/* --- Folder and tabs ---------------------------------------------------------- */
static void open_folder(const char *p) {
    snprintf(folder, sizeof(folder), "%s", p);
    if (strlen(folder) > 1 && folder[strlen(folder) - 1] == '/') folder[strlen(folder) - 1] = 0;
    tree_root(folder);
    tree_read_at = c_millis();
    c_pref_set_text("folder", folder);
}

/* the same file under two names? (/documents/x and /users/Colibri/documents/x: tools say the second) */
static int same_file(const char *a, const char *b) {
    struct stat x, y;
    if (!strcmp(a, b)) return 1;
    return stat(a, &x) == 0 && stat(b, &y) == 0 && x.st_ino == y.st_ino && x.st_dev == y.st_dev;
}

static int tab_of(const char *p) {
    for (int i = 0; i < tab_n; i++) if (same_file(tabs[i].path, p)) return i;
    return -1;
}

static void open_file(const char *p, int line, int col) {
    int i = tab_of(p);
    if (i < 0) {
        const char *why = "";
        CTextView *t;
        if (tab_n == MAX_TABS) { say(c_tr("Close a tab first (16 are open)")); return; }
        if (!(t = c_textview_new(C_TEXT_NUMBERS | C_TEXT_EDIT))) return;
        if (c_textview_load(t, p, MOST_FILE, &why) < 0) { c_textview_free(t); say(why && *why ? why : c_tr("Could not open the file")); return; }
        if (why && *why) say(why);                           /* only for reading (too big, not text ...) */
        i = tab_n++;
        snprintf(tabs[i].path, sizeof(tabs[i].path), "%s", p);
        tabs[i].t = t;
    }
    cur = i;
    out_focus = 0;
    if (line > 0) c_textview_place(tabs[i].t, line, col);
}

static void close_tab(int i) {
    c_textview_free(tabs[i].t);
    memmove(&tabs[i], &tabs[i + 1], (size_t)(tab_n - i - 1) * sizeof(Tab));
    tab_n--;
    if (cur >= tab_n) cur = tab_n - 1;
    else if (cur > i) cur--;
}

static int save_tab(int i) {
    if (c_textview_save(tabs[i].t, tabs[i].path) < 0) { say(c_tr("Could not save (the old file is unchanged)")); return -1; }
    return 0;
}
static int save_all(void) {
    for (int i = 0; i < tab_n; i++) if (c_textview_modified(tabs[i].t) && save_tab(i) < 0) return -1;
    return 0;
}
static int any_modified(void) {
    for (int i = 0; i < tab_n; i++) if (c_textview_modified(tabs[i].t)) return 1;
    return 0;
}

/* --- Run, Build, Test ----------------------------------------------------------- */
static const Plugin *who_does(int what, const Plugin **lang) {
    const Plugin *proj = plugin_for_project(folder);
    *lang = cur >= 0 ? plugin_for_file(tabs[cur].path) : 0;
    /* a project (pom.xml ...) builds and tests as a whole, and runs its own kind of files;
       another file in it (a Python script in a Maven project) runs with its own language */
    if (proj && proj->how[what][0] && (what != DO_RUN || cur < 0 || !*lang || plugin_runs(proj, tabs[cur].path))) return proj;
    if (*lang && (*lang)->how[what][0]) return *lang;
    if (proj && proj->how[what][0]) return proj;
    return 0;
}

static void start(int what) {
    const Plugin *lang, *p = who_does(what, &lang);
    const char *file = cur >= 0 ? tabs[cur].path : 0;
    const char *argv[3];
    char cmd[600], id[64], t[300], runtime[100] = "";
    if (running) return;
    if (!p) {
        if (what == DO_RUN) say(c_tr(cur >= 0 ? "No plugin runs this kind of file" : "Open a file to run it"));
        else { snprintf(t, sizeof(t), c_tr("Nothing to do for %s here"), c_tr(do_name(what))); say(t); }
        return;
    }
    if (save_all() < 0) return;
    for (int k = 0; k < MAX_NEEDS && p->needs[k][0]; k++) {
        if (!c_runtime_need(p->needs[k], id, sizeof(id))) {          /* missing: the Installer offers it */
            char need[80];
            c_runtime_need_text(p->needs[k], need, sizeof(need));
            snprintf(t, sizeof(t), c_tr("%s needs %s"), p->name, need);
            say(t);
            return;
        }
        if (!k) snprintf(runtime, sizeof(runtime), "/system/runtimes/%s", id);
    }
    if (!plugin_command(p, what, file, folder, runtime, cmd, sizeof(cmd))) { say(c_tr("Open a file to run it")); return; }
    if (folder[0]) snprintf(ran_in, sizeof(ran_in), "%s", folder);
    else if (file) { snprintf(ran_in, sizeof(ran_in), "%s", file); *strrchr(ran_in, '/') = 0; if (!ran_in[0]) strcpy(ran_in, "/"); }
    else snprintf(ran_in, sizeof(ran_in), "/documents");
    ran_with[0] = p; ran_with[1] = lang; ran_with[2] = plugin_for_project(folder);
    problem_n = problem_scroll = 0;
    c_term_feed(out, "\033c", 2);                               /* a clean screen */
    snprintf(t, sizeof(t), "\033[2m%s> %s\033[0m\r\n", p->name, cmd);
    c_term_feed(out, t, (int)strlen(t));
    argv[0] = "sh"; argv[1] = "-c"; argv[2] = cmd;
    if (c_term_start_in(out, ran_in, "/system/bin/sh", argv, 3) < 0) { say(c_tr("Could not start it")); return; }
    running = 1;
    panel = PANEL_OUTPUT;
    out_focus = 1;                                              /* typing goes to the program (input()) */
}

static void stop(void) {
    if (!running) return;
    c_term_stop(out);
}

static void add_problem(const char *file, int line, int col, const char *text) {
    char p[320];
    if (file[0] == '/') snprintf(p, sizeof(p), "%s", file);
    else snprintf(p, sizeof(p), "%s/%s", ran_in, file[0] == '.' && file[1] == '/' ? file + 2 : file);
    if (!is_file(p) || problem_n == MAX_PROBLEMS) return;
    if (folder[0] && strncmp(p, folder, strlen(folder)))          /* under the project's other name: as the tree calls it */
        for (const char *s = strchr(p + 1, '/'); s; s = strchr(s + 1, '/')) {
            char q[340];
            snprintf(q, sizeof(q), "%s%s", folder, s);
            if (same_file(q, p)) { snprintf(p, sizeof(p), "%s", q); break; }
        }
    for (int i = 0; i < problem_n; i++) if (problems[i].line == line && !strcmp(problems[i].file, p)) return;
    snprintf(problems[problem_n].file, sizeof(problems[0].file), "%s", p);
    problems[problem_n].line = line;
    problems[problem_n].col = col;
    while (*text == ' ' || *text == '\t') text++;
    snprintf(problems[problem_n].text, sizeof(problems[0].text), "%s", text);
    problem_n++;
}

/* the output's lines, read with every plugin's patterns and the usual "file:line:col" */
static void find_problems(void) {
    static const char *const usual[] = {"{file}:{line}:{col}", "{file}:{line}", "{file}({line},{col})"};
    char line[400], file[320];
    int n = c_term_lines(out), ln, col;
    problem_n = 0;
    for (int i = 0; i < n; i++) {
        int found = 0;
        if (c_term_line(out, i, line, sizeof(line)) <= 0) continue;
        for (int k = 0; k < 3 && !found; k++)
            for (int j = 0; ran_with[k] && j < MAX_PATTERNS && !found; j++)
                if (pattern_match(ran_with[k]->errors[j], line, file, sizeof(file), &ln, &col)) { add_problem(file, ln, col, line); found = 1; }
        for (int j = 0; j < 3 && !found; j++)
            if (pattern_match(usual[j], line, file, sizeof(file), &ln, &col)) { add_problem(file, ln, col, line); found = 1; }
    }
}

static void finished(void) {
    char t[120];
    int code = c_term_code(out);
    running = 0;
    out_focus = 0;
    snprintf(t, sizeof(t), code ? "\r\n\033[31m%s %d\033[0m\r\n" : "\r\n\033[2m%s %d\033[0m\r\n", c_tr("Finished, exit code"), code);
    c_term_feed(out, t, (int)strlen(t));
    find_problems();
    tree_reload();                                              /* (a build makes files) */
    if (problem_n) { snprintf(t, sizeof(t), c_tr(problem_n == 1 ? "%d problem found" : "%d problems found"), problem_n); say(t); }
}

/* --- Drawing ---------------------------------------------------------------------- */
static int panel_h(void) { int h = win.h / 3; return h < 160 ? 160 : h > 320 ? 320 : h; }

static void draw_toolbar(void) {
    int right = win.w, x = 12;
    int w_folder = c_button_width("Open Folder", 110), w_new = c_button_width("New File", 90);
    const Plugin *lang, *proj = plugin_for_project(folder);
    c_toolbar(&win, 0, 0);
    if (c_button(&win, &ui, x, (C_TOOLBAR_H - C_BUTTON_H) / 2, w_folder, C_BUTTON_H, "Open Folder", 0)) want_folder = 1;
    x += w_folder + 8;
    if (c_button(&win, &ui, x, (C_TOOLBAR_H - C_BUTTON_H) / 2, w_new, C_BUTTON_H, "New File", 0) && folder[0]) want_new = 1;
    x += w_new + 16;
    if (running) { if (c_toolbar_button(&win, &ui, &right, 0, "Stop", 1)) stop(); }
    else if (c_toolbar_button(&win, &ui, &right, 0, "Run", 1)) start(DO_RUN);
    if (proj && proj->how[DO_TEST][0] && c_toolbar_button(&win, &ui, &right, 0, "Test", 0)) start(DO_TEST);
    if (((proj && proj->how[DO_BUILD][0]) || (who_does(DO_BUILD, &lang))) && c_toolbar_button(&win, &ui, &right, 0, "Build", 0)) start(DO_BUILD);
    c_clip(&win, x, 0, right - x - 8, C_TOOLBAR_H);
    if (folder[0]) {
        char t[160];
        c_text(&win, x, 10, base(folder), C_FONT_BOLD, c_theme.text);
        if (proj) snprintf(t, sizeof(t), c_tr("%s project"), proj->name);
        else snprintf(t, sizeof(t), "%s", folder);
        c_text(&win, x, 28, t, small_font(), c_theme.text_dim);
    }
    c_clip(&win, 0, 0, 0, 0);
}

static void draw_tabs(int x, int y, int w) {
    c_fill(&win, x, y, w, TABS_H, c_sidebar_color());
    c_fill(&win, x, y + TABS_H - 1, w, 1, c_theme.line);
    c_clip(&win, x, y, w, TABS_H);
    for (int i = 0, tx = x + 6; i < tab_n; i++) {
        const char *name = base(tabs[i].path);
        int tw = c_text_width(name, C_FONT_NORMAL) + 60, hover, over_x;
        if (tw > 240) tw = 240;
        hover = c_ui_hover(&ui, tx, y + 4, tw, TABS_H - 4);
        over_x = c_ui_hover(&ui, tx + tw - 24, y + 4, 20, TABS_H - 4);
        if (i == cur) c_round_rect(&win, tx, y + 4, tw, TABS_H - 4, 8, c_theme.background);
        else if (hover) c_round_rect(&win, tx, y + 4, tw, TABS_H - 4, 8, c_theme.surface);
        c_draw_file_icon(&win, tx + 8, y + 10, 16, name);
        c_clip(&win, tx, y, tw - 26, TABS_H);
        c_text(&win, tx + 28, y + 10, name, C_FONT_NORMAL, i == cur ? c_theme.text : c_theme.text_dim);
        c_clip(&win, x, y, w, TABS_H);
        if (c_textview_modified(tabs[i].t) && !over_x) c_circle(&win, tx + tw - 14, y + 19, 4, c_theme.text_dim);
        else if (hover || i == cur) c_text(&win, tx + tw - 19, y + 9, "\xc3\x97", C_FONT_NORMAL, over_x ? c_theme.text : c_theme.text_dim);
        if (hover && ui.clicked) {
            ui.clicked = 0;
            if (over_x) { if (c_textview_modified(tabs[i].t)) { cur = i; ask_close = i; } else close_tab(i); }
            else { cur = i; out_focus = 0; }
            break;
        }
        tx += tw + 4;
    }
    c_clip(&win, 0, 0, 0, 0);
}

static void draw_empty(int x, int y, int w, int h) {
    const char *t1 = folder[0] ? "Open a file on the left" : "Open a folder to begin";
    const char *t2 = folder[0] ? "or make a new one with New File." : "Your project's files show on the left; Run, Build and Test come from plugins.";
    c_fill(&win, x, y, w, h, c_theme.background);
    c_text(&win, x + (w - c_text_width(c_tr(t1), C_FONT_LARGE)) / 2, y + h / 2 - 40, t1, C_FONT_LARGE, c_theme.text);
    c_text(&win, x + (w - c_text_width(c_tr(t2), C_FONT_NORMAL)) / 2, y + h / 2 - 6, t2, C_FONT_NORMAL, c_theme.text_dim);
    if (!folder[0]) {
        int bw = c_button_width("Open Folder", 130);
        if (c_button(&win, &ui, x + (w - bw) / 2, y + h / 2 + 24, bw, C_BUTTON_H, "Open Folder", 1)) want_folder = 1;
    }
}

static void draw_problems(int x, int y, int w, int h) {
    int row = 26, most = problem_n * row - h + 8;
    if (c_ui_hover(&ui, x, y, w, h) && ui.wheel) { problem_scroll -= ui.wheel * row * 3; ui.wheel = 0; }
    if (problem_scroll > most) problem_scroll = most;
    if (problem_scroll < 0) problem_scroll = 0;
    if (!problem_n) { c_text(&win, x + 16, y + 12, c_tr(running ? "Running ..." : "No problems found in the output"), C_FONT_NORMAL, c_theme.text_dim); return; }
    c_clip(&win, x, y, w, h);
    for (int i = 0; i < problem_n; i++) {
        Problem *p = &problems[i];
        int ry = y + 4 + i * row - problem_scroll, hover;
        char where[360];
        if (ry + row < y || ry > y + h) continue;
        hover = c_ui_hover(&ui, x + 6, ry, w - 12, row) && c_ui_hover(&ui, x, y, w, h);
        if (hover) c_round_rect(&win, x + 6, ry, w - 12, row, 6, c_theme.surface);
        snprintf(where, sizeof(where), "%s:%d", base(p->file), p->line);
        c_circle(&win, x + 18, ry + 13, 4, C_RGB(230, 80, 70));
        c_text(&win, x + 30, ry + 5, where, C_FONT_BOLD, c_theme.text);
        c_clip(&win, x, y, w - 8, h);
        c_text(&win, x + 46 + c_text_width(where, C_FONT_BOLD), ry + 5, p->text, C_FONT_NORMAL, c_theme.text_dim);
        c_clip(&win, x, y, w, h);
        if (hover && ui.clicked) { ui.clicked = 0; open_file(p->file, p->line, p->col); }
    }
    c_clip(&win, 0, 0, 0, 0);
}

static void draw_plugins(int x, int y, int w, int h) {
    int row = 46, most = plugin_count * row - h + 12;
    char t[400], id[64];
    if (c_ui_hover(&ui, x, y, w, h) && ui.wheel) { plugin_scroll -= ui.wheel * row; ui.wheel = 0; }
    if (plugin_scroll > most) plugin_scroll = most;
    if (plugin_scroll < 0) plugin_scroll = 0;
    c_clip(&win, x, y, w, h);
    for (int i = 0; i < plugin_count; i++) {
        const Plugin *p = &plugins[i];
        int ry = y + 6 + i * row - plugin_scroll;
        if (ry + row < y || ry > y + h) continue;
        c_text(&win, x + 16, ry, p->name, C_FONT_BOLD, c_theme.text);
        if (p->project[0]) snprintf(t, sizeof(t), c_tr("projects with %s"), p->project);
        else snprintf(t, sizeof(t), c_tr("files: %s"), p->files);
        for (int k = 0; k < MAX_NEEDS && p->needs[k][0]; k++) {
            char need[80];
            c_runtime_need_text(p->needs[k], need, sizeof(need));
            snprintf(t + strlen(t), sizeof(t) - strlen(t), " \xc2\xb7 %s %s", need,
                     c_tr(c_runtime_find(p->needs[k], 0, id, sizeof(id)) ? "(installed)" : "(downloaded when needed)"));
        }
        if (p->own) snprintf(t + strlen(t), sizeof(t) - strlen(t), " \xc2\xb7 %s", c_tr("your own"));
        c_text(&win, x + 16 + c_text_width(p->name, C_FONT_BOLD) + 12, ry + 1, t, small_font(), c_theme.text_dim);
        c_text(&win, x + 16, ry + 20, p->about, C_FONT_NORMAL, c_theme.text_dim);
    }
    c_clip(&win, 0, 0, 0, 0);
}

/* the Plugins tab's buttons, in the panel's strip on the right. -> where they begin */
static int plugin_buttons(int right, int y) {
    int bw = c_button_width("Reload", 70), bw2 = c_button_width("Your Plugins Folder", 140), h = HEAD_H - 8;
    right -= 10 + bw;
    if (c_button(&win, &ui, right, y + 4, bw, h, "Reload", 0)) { plugins_load(); say(c_tr("Plugins read again")); }
    right -= 8 + bw2;
    if (c_button(&win, &ui, right, y + 4, bw2, h, "Your Plugins Folder", 0)) {
        mkdir("/documents/.virtualbird", 0755);
        mkdir(USER_PLUGINS, 0755);
        c_spawn_app("files", USER_PLUGINS);
    }
    return right;
}

static void draw_panel(int x, int y, int w, int h) {
    static const char *const names[] = {"Output", "Problems", "Plugins"};
    int tx = x + 10, cw, ch, cols, rows;
    c_fill(&win, x, y, w, 1, c_theme.line);
    c_fill(&win, x, y + 1, w, HEAD_H - 1, c_sidebar_color());
    for (int i = 0; i < 3; i++) {
        char t[60];
        int tw, hover;
        if (i == PANEL_PROBLEMS && problem_n) snprintf(t, sizeof(t), "%s (%d)", c_tr(names[i]), problem_n);
        else snprintf(t, sizeof(t), "%s", c_tr(names[i]));
        tw = c_text_width(t, C_FONT_BOLD) + 20;
        hover = c_ui_hover(&ui, tx, y + 4, tw, HEAD_H - 8);
        if (panel == i) c_round_rect(&win, tx, y + 4, tw, HEAD_H - 8, 7, c_theme.background);
        else if (hover) c_round_rect(&win, tx, y + 4, tw, HEAD_H - 8, 7, c_theme.surface);
        c_text(&win, tx + 10, y + 7, t, C_FONT_BOLD, panel == i ? c_theme.text : c_theme.text_dim);
        if (hover && ui.clicked) { panel = i; ui.clicked = 0; }
        tx += tw + 4;
    }
    {
        int right = panel == PANEL_PLUGINS ? plugin_buttons(x + w, y) : x + w;
        if (c_millis() < message_until) {                       /* what just happened, on the right */
            c_clip(&win, tx + 10, y, right - tx - 20, HEAD_H);
            c_text_right(&win, right - 14, y + 8, message, C_FONT_NORMAL, c_theme.accent);
            c_clip(&win, 0, 0, 0, 0);
        }
    }
    y += HEAD_H;
    h -= HEAD_H;
    c_fill(&win, x, y, w, h, c_theme.background);
    if (panel == PANEL_PROBLEMS) { draw_problems(x, y, w, h); return; }
    if (panel == PANEL_PLUGINS) { draw_plugins(x, y, w, h); return; }
    if (!ran_in[0]) {                                           /* nothing ran yet */
        c_text(&win, x + 16, y + 12, c_tr("Run (F5) shows here what the program writes; type here when it asks."), C_FONT_NORMAL, c_theme.text_dim);
        return;
    }
    c_term_cell(&cw, &ch);
    cols = (w - 16) / cw;
    rows = (h - 8) / ch;
    c_term_resize(out, cols < 10 ? 10 : cols, rows < 2 ? 2 : rows);
    c_term_draw(out, &win, x + 8, y + 4, c_theme.text, c_theme.background, out_focus);
}

static void draw(void) {
    int top = C_TOOLBAR_H, ph = panel_h(), mid_x = TREE_W, mid_w = win.w - TREE_W, file_h;
    char clicked[320];
    c_fill(&win, 0, 0, win.w, win.h, c_theme.background);
    draw_toolbar();
    /* the files on the left */
    c_fill(&win, 0, top, TREE_W, win.h - top, c_sidebar_color());
    c_fill(&win, TREE_W - 1, top, 1, win.h - top, c_theme.line);
    if (tree_draw(&win, &ui, 0, top, TREE_W - 1, win.h - top, cur >= 0 ? tabs[cur].path : 0, clicked, sizeof(clicked)))
        open_file(clicked, 0, 0);
    /* tabs and the file in front */
    file_h = win.h - top - ph;
    if (tab_n) {
        draw_tabs(mid_x, top, mid_w);
        c_textview_draw(tabs[cur].t, &win, &ui, mid_x, top + TABS_H, mid_w, file_h - TABS_H);
    } else draw_empty(mid_x, top, mid_w, file_h);
    draw_panel(mid_x, win.h - ph, mid_w, ph);

    if (ask_close >= 0) {
        int a = c_ask_save(&win, &ui, 0);
        if (a == 1 && save_tab(ask_close) == 0) { close_tab(ask_close); ask_close = -1; }
        else if (a == 2) { close_tab(ask_close); ask_close = -1; }
        else if (a) ask_close = -1;
    } else if (ask_quit) {
        int a = c_ask_save(&win, &ui, c_tr("to the open files"));
        if (a == 1 && save_all() == 0) exit(0);
        if (a == 2) exit(0);
        if (a) ask_quit = 0;
    }
}

/* --- Orders: menu bar and keys ------------------------------------------------------- */
enum { O_NEW = 1, O_OPEN, O_FOLDER, O_SAVE, O_SAVE_ALL, O_CLOSE, O_RUN, O_BUILD, O_TEST, O_CLEAN, O_STOP,
       O_PROBLEMS, O_PLUGINS, O_TERMINAL, O_FIND };
static const CMenuItem menu_items[] = {
    {"File", "New File...", "Ctrl+N", O_NEW}, {"File", "Open File...", "Ctrl+O", O_OPEN}, {"File", "Open Folder...", "", O_FOLDER},
    {"File", "-", "", 0}, {"File", "Save", "Ctrl+S", O_SAVE}, {"File", "Save All", "", O_SAVE_ALL}, {"File", "Close Tab", "Ctrl+W", O_CLOSE},
    {"Edit", "Undo", "Ctrl+Z", 'z'}, {"Edit", "Redo", "Ctrl+Y", 'y'}, {"Edit", "-", "", 0},
    {"Edit", "Cut", "Ctrl+X", 'x'}, {"Edit", "Copy", "Ctrl+C", 'c'}, {"Edit", "Paste", "Ctrl+V", 'v'},
    {"Edit", "-", "", 0}, {"Edit", "Select All", "Ctrl+A", 'a'},
    {"Run", "Run", "F5", O_RUN}, {"Run", "Build", "Ctrl+B", O_BUILD}, {"Run", "Test", "", O_TEST}, {"Run", "Clean", "", O_CLEAN},
    {"Run", "-", "", 0}, {"Run", "Stop", "Shift+F5", O_STOP},
    {"View", "Problems", "", O_PROBLEMS}, {"View", "Plugins", "", O_PLUGINS}, {"View", "Terminal in This Folder", "", O_TERMINAL},
};

static void order(int id) {
    switch (id) {
    case O_NEW: if (folder[0]) want_new = 1; else want_folder = 1; break;
    case O_OPEN: want_file = 1; break;
    case O_FOLDER: want_folder = 1; break;
    case O_SAVE: if (cur >= 0 && save_tab(cur) == 0) { say(c_tr("Saved")); tree_reload(); } break;
    case O_SAVE_ALL: if (save_all() == 0) say(c_tr("Saved")); break;
    case O_CLOSE: if (cur >= 0) { if (c_textview_modified(tabs[cur].t)) ask_close = cur; else close_tab(cur); } break;
    case O_RUN: start(DO_RUN); break;
    case O_BUILD: start(DO_BUILD); break;
    case O_TEST: start(DO_TEST); break;
    case O_CLEAN: start(DO_CLEAN); break;
    case O_STOP: stop(); break;
    case O_PROBLEMS: panel = PANEL_PROBLEMS; break;
    case O_PLUGINS: panel = PANEL_PLUGINS; break;
    case O_TERMINAL: c_spawn_app("terminal", folder[0] ? folder : "/documents"); break;
    default: if (cur >= 0) c_textview_command(tabs[cur].t, id);
    }
}

static void event(CEvent *e) {
    int busy = ask_close >= 0 || ask_quit, ph = panel_h();
    int in_out = e->y >= win.h - ph + HEAD_H && e->x >= TREE_W;
    int in_file = !in_out && e->x >= TREE_W && e->y >= C_TOOLBAR_H + TABS_H && e->y < win.h - ph;
    switch (e->type) {
    case EV_CLOSE: if (any_modified()) ask_quit = 1; else exit(0); break;
    case EV_RESIZE: c_window_resize(&win, e->x, e->y); break;
    case EV_MENU: if (!busy) order(e->x); break;
    case EV_DROP: {                                             /* a file or folder let go here: opened */
        char p[320];
        if (!busy && c_drop_file(e, p, sizeof(p))) { if (is_dir(p)) open_folder(p); else open_file(p, 0, 0); }
        break;
    }
    case EV_KEY:
        if (busy) break;
        if (e->key == K_F5) { if (e->mods & MOD_SHIFT) stop(); else start(DO_RUN); e->key = 0; break; }
        if (e->mods & MOD_CTRL) {
            int k = e->key < 128 ? tolower(e->key) : e->key;
            int o = k == 'n' ? O_NEW : k == 'o' ? O_OPEN : k == 's' ? O_SAVE : k == 'w' ? O_CLOSE : k == 'b' ? O_BUILD : 0;
            if (o && !(out_focus && running && k != 's')) { order(o); e->key = 0; break; }
        }
        if (out_focus && panel == PANEL_OUTPUT) { if (running) c_term_event(out, e, TREE_W + 8, win.h - ph + HEAD_H + 4); e->key = 0; }
        else if (!ui.focus && cur >= 0 && c_textview_event(tabs[cur].t, e)) e->key = 0;
        break;
    case EV_MOUSE_DOWN:
        if (busy) break;
        if (in_out && panel == PANEL_OUTPUT) { out_focus = 1; c_term_event(out, e, TREE_W + 8, win.h - ph + HEAD_H + 4); }
        else {
            if (e->y >= C_TOOLBAR_H) out_focus = 0;
            if (in_file && cur >= 0) c_textview_event(tabs[cur].t, e);
        }
        break;
    case EV_MOUSE_MOVE: case EV_MOUSE_UP:
        if (busy) break;
        if (panel == PANEL_OUTPUT) c_term_event(out, e, TREE_W + 8, win.h - ph + HEAD_H + 4);
        if (cur >= 0) c_textview_event(tabs[cur].t, e);
        break;
    case EV_WHEEL:
        if (busy) break;
        if (in_out && panel == PANEL_OUTPUT) c_term_event(out, e, TREE_W + 8, win.h - ph + HEAD_H + 4);
        else if (in_file && cur >= 0) c_textview_event(tabs[cur].t, e);
        break;
    }
    c_ui_event(&ui, e);
}

int main(int argc, char **argv) {
    CEvent e;
    char last[300];
    if (c_window_open(&win, 1100, 720, "Virtual Bird", WINDOW_TRANSPARENT | WINDOW_RESIZABLE) < 0) return 1;
    c_window_min_size(&win, 720, 440);
    c_menu_set(&win, menu_items, (int)(sizeof(menu_items) / sizeof(menu_items[0])));
    if (!(out = c_term_new(80, 10))) return 1;
    plugins_load();
    if (argc > 1 && is_dir(argv[1])) open_folder(argv[1]);
    else if (argc > 1 && is_file(argv[1])) {                   /* a file: its folder becomes the project */
        snprintf(last, sizeof(last), "%s", argv[1]);
        *strrchr(last, '/') = 0;
        open_folder(last[0] ? last : "/");
        open_file(argv[1], 0, 0);
    } else if (c_pref_text("folder", last, sizeof(last)) == 0 && is_dir(last)) open_folder(last);
    for (;;) {
        int clicked = ui.clicked, changed = 0;
        c_window_document(&win, folder[0] ? folder : 0, "Virtual Bird", any_modified());
        if (running && !c_term_run(out, &changed)) finished();
        if (folder[0] && !running && c_millis() - tree_read_at > 3000) { tree_reload(); tree_read_at = c_millis(); }   /* others' changes */
        draw();
        c_ui_end(&ui);
        if (clicked || again) { again = 0; draw(); c_ui_end(&ui); }    /* show at once what the click did */
        c_present_changes(&win);
        if (want_folder || want_file || want_new) {                    /* the system's windows, after drawing */
            char p[320];
            int f = want_folder, o = want_file;
            want_folder = want_file = want_new = 0;
            if (f) { if (c_folder_dialog(&win, "Open Folder", p, sizeof(p))) { open_folder(p); } }
            else if (o) { if (c_open_dialog(&win, "Open File", 0, p, sizeof(p))) open_file(p, 0, 0); }
            else {
                char suggested[340];
                snprintf(suggested, sizeof(suggested), "%s/%s", folder, c_tr("untitled.txt"));
                if (c_save_dialog(&win, "New File", suggested, p, sizeof(p))) {
                    FILE *nf = is_file(p) ? 0 : fopen(p, "w");
                    if (nf) fclose(nf);
                    tree_reload();
                    open_file(p, 0, 0);
                }
            }
            continue;
        }
        if (c_event(&e, running ? 30 : 530)) { event(&e); while (!ui.clicked && !ui.key && c_event(&e, 0)) event(&e); }
    }
}
