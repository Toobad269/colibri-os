/* Virtual Bird -- the project's files on the left: folders open and close with a click,
   a file opens in a tab. The open folders are remembered while the program runs. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <dirent.h>
#include <sys/stat.h>
#include "vb.h"

#define ROW 24
#define MAX_NODES 4000
#define MAX_OPEN 128
#define MAX_DEPTH 16

typedef struct { char path[320]; const char *name; int depth, dir; } Node;
static Node *nodes;
static int node_n;
static char open_dirs[MAX_OPEN][320];
static int open_n;
static char root[320];
static int scroll;

static int is_open(const char *p) {
    for (int i = 0; i < open_n; i++) if (!strcmp(open_dirs[i], p)) return i;
    return -1;
}
static void toggle(const char *p) {
    int i = is_open(p);
    if (i >= 0) { memmove(open_dirs[i], open_dirs[i + 1], (size_t)(open_n - i - 1) * sizeof(open_dirs[0])); open_n--; }
    else if (open_n < MAX_OPEN) snprintf(open_dirs[open_n++], sizeof(open_dirs[0]), "%s", p);
}

typedef struct { char name[256]; int dir; } Entry;
static int by_name(const void *a, const void *b) {
    const Entry *x = a, *y = b;
    return c_name_order(x->dir, x->name, y->dir, y->name);
}

static void add_folder(const char *folder, int depth) {
    DIR *d = opendir(folder);
    struct dirent *e;
    Entry *list = 0;
    int n = 0, cap = 0;
    if (!d) return;
    while ((e = readdir(d))) {
        char p[600];
        struct stat st;
        if (e->d_name[0] == '.') continue;                      /* hidden ones (.git, .virtualbird ...) */
        if (n == cap) { cap = cap * 2 + 32; list = realloc(list, (size_t)cap * sizeof(Entry)); if (!list) break; }
        snprintf(list[n].name, sizeof(list[n].name), "%s", e->d_name);
        snprintf(p, sizeof(p), "%s/%s", folder, e->d_name);
        list[n].dir = stat(p, &st) == 0 && S_ISDIR(st.st_mode);
        n++;
    }
    closedir(d);
    if (list) qsort(list, (size_t)n, sizeof(Entry), by_name);
    for (int i = 0; i < n && node_n < MAX_NODES; i++) {
        Node *x = &nodes[node_n++];
        snprintf(x->path, sizeof(x->path), "%s/%s", strcmp(folder, "/") ? folder : "", list[i].name);
        x->name = strrchr(x->path, '/') + 1;
        x->depth = depth;
        x->dir = list[i].dir;
        if (x->dir && depth < MAX_DEPTH && is_open(x->path) >= 0) add_folder(x->path, depth + 1);
    }
    free(list);
}

void tree_reload(void) {
    if (!nodes) nodes = malloc(MAX_NODES * sizeof(Node));
    node_n = 0;
    if (nodes && root[0]) add_folder(root, 0);
}

void tree_root(const char *folder) {
    snprintf(root, sizeof(root), "%s", folder);
    open_n = 0;
    scroll = 0;
    tree_reload();
}

/* a small triangle: pointing right (closed) or down (open) */
static void arrow(CWindow *win, int x, int y, int open, CColor c) {
    for (int i = 0; i < 5; i++) {
        if (open) c_fill(win, x + i, y + i, 10 - 2 * i, 1, c);
        else c_fill(win, x + i + 1, y - 1 + i, 1, 11 - 2 * i, c);
    }
}

int tree_draw(CWindow *win, CUi *ui, int x, int y, int w, int h, const char *current, char *file, int max) {
    int clicked = 0, most = node_n * ROW + 8 - h;
    if (c_ui_hover(ui, x, y, w, h) && ui->wheel) { scroll -= ui->wheel * ROW * 3; ui->wheel = 0; }
    if (scroll > most) scroll = most;
    if (scroll < 0) scroll = 0;
    c_clip(win, x, y, w, h);
    for (int i = 0; i < node_n; i++) {
        Node *n = &nodes[i];
        int ry = y + 4 + i * ROW - scroll, ix = x + 10 + n->depth * 14, hover;
        CColor tc = c_theme.text;
        if (ry + ROW < y || ry > y + h) continue;
        hover = c_ui_hover(ui, x, ry, w, ROW) && c_ui_hover(ui, x, y, w, h);
        if (current && !strcmp(current, n->path)) {
            c_round_rect(win, x + 6, ry, w - 12, ROW, 6, c_theme.accent);
            tc = C_RGB(255, 255, 255);
        } else if (hover) c_round_rect(win, x + 6, ry, w - 12, ROW, 6, c_theme.surface);
        if (n->dir) {
            arrow(win, ix, ry + 7, is_open(n->path) >= 0, tc == c_theme.text ? c_theme.text_dim : tc);
            c_draw_folder_icon(win, ix + 14, ry + 3, 18);
        } else c_draw_file_icon(win, ix + 14, ry + 3, 18, n->name);
        c_text(win, ix + 38, ry + 3, n->name, C_FONT_NORMAL, tc);
        if (hover && ui->clicked) {
            if (n->dir) { toggle(n->path); clicked = -1; }
            else { snprintf(file, (size_t)max, "%s", n->path); clicked = 1; }
            ui->clicked = 0;
        }
    }
    if (!node_n) c_text(win, x + 14, y + 10, c_tr(root[0] ? "This folder is empty" : "No folder open"), C_FONT_NORMAL, c_theme.text_dim);
    c_clip(win, 0, 0, 0, 0);
    if (clicked < 0) { tree_reload(); clicked = 0; }      /* a folder opened or closed */
    return clicked;
}
