/* Colibri Lite -- files in memory.
   At boot Colibri loads everything from the folder \COLIBRI on the stick
   into memory. Programs can read, create and change files; fat.c writes
   every change back to the stick a moment later. */
#include "kernel.h"

static Node *fs_root;

Node *node_root(void) { return fs_root; }

static int name_equal_n(const char *a, const char *b, int n);

/* Inside /apps (the installed programs) or /system/core (the system's own programs)? */

/* A file changed: written back to the stick a moment later (see fat.c) */
void files_changed(Node *n) {
    fat_changed(n);
}

static int name_equal_n(const char *a, const char *b, int n) {
    int i;
    for (i = 0; i < n; i++) {
        char x = a[i], y = b[i];
        if (x >= 'A' && x <= 'Z') x += 32;      /* case does not matter, like on the stick */
        if (y >= 'A' && y <= 'Z') y += 32;
        if (x != y) return 0;
    }
    return b[n] == 0;
}

static Node *node_find_child(Node *dir, const char *name, int n) {
    Node *k;
    for (k = dir->child; k; k = k->next)
        if (name_equal_n(name, k->name, n)) return k;
    return 0;
}

/* Walk the path. Returns the node or 0. */
/* for the kernel's own readers (accounts, settings, autostart): a file the vault did not
   open -- still encrypted, or put on the stick from outside -- does not count */
Node *node_find_trusted(const char *path) {
    Node *k = node_find(path);
    return k && !k->sealed ? k : 0;
}

Node *node_find(const char *path) {
    Node *k = fs_root;
    while (*path) {
        int n = 0;
        while (*path == '/') path++;
        if (!*path) break;
        while (path[n] && path[n] != '/') n++;
        if (n == 1 && path[0] == '.') { path += n; continue; }
        if (n == 2 && path[0] == '.' && path[1] == '.') { if (k->parent) k = k->parent; path += n; continue; }
        if (!k->is_dir) return 0;
        k = node_find_child(k, path, n);
        if (!k) return 0;
        path += n;
    }
    if (!k->is_dir && k->sealed == 1) vault_node_open(k);   /* encrypted in memory: open it for whoever asks */
    return k;
}

/* Creates the last part of the path (the folders before it must exist) */
/* put k into folder p: alphabetically, folders first */
static void node_link(Node *p, Node *k) {
    Node **pp = &p->child;
    k->parent = p;
    while (*pp) {
        Node *q = *pp;
        int before;
        if (q->is_dir != k->is_dir) before = q->is_dir;
        else {
            int j = 0;
            while (q->name[j] && q->name[j] == k->name[j]) j++;
            before = (u8)q->name[j] < (u8)k->name[j];
        }
        if (!before) break;
        pp = &q->next;
    }
    k->next = *pp;
    *pp = k;
}

Node *node_create(const char *path, int is_dir) {
    char parent_path[256];
    int i, last = -1, n;
    Node *p, *k;
    for (i = 0; path[i] && i < 255; i++) if (path[i] == '/' && path[i + 1]) last = i;
    if (last < 0) { parent_path[0] = '/'; parent_path[1] = 0; last = -1; }
    else { memcpy(parent_path, path, last); parent_path[last] = 0; if (!last) { parent_path[0] = '/'; parent_path[1] = 0; } }
    p = node_find(parent_path);
    if (!p || !p->is_dir) return 0;
    path += last + 1;
    n = 0;
    while (path[n] && path[n] != '/') n++;
    if (n == 0 || n > 63) return 0;
    k = node_find_child(p, path, n);
    if (k) return k;
    k = kmalloc(sizeof(Node));
    files_changed(k);
    memcpy(k->name, path, n);
    k->name[n] = 0;
    k->is_dir = is_dir;
    node_link(p, k);
    return k;
}

/* everything in it changed (written again on the stick, at its new place) */
static void node_all_changed(Node *k) {
    files_changed(k);
    for (Node *c = k->child; c; c = c->next) node_all_changed(c);
}

/* rename / move (mv). A file there already is replaced; a folder there is not. */
int node_rename(Node *k, const char *to) {
    char dir[256];
    int i, last = -1, n;
    Node *p, *there = node_find(to);
    if (!k->parent) return -C_EINVAL;
    if (there == k) return 0;
    if (there && (there->is_dir || k->is_dir)) return -C_EEXIST;
    for (i = 0; to[i] && i < 255; i++) if (to[i] == '/' && to[i + 1]) last = i;
    if (last <= 0) { dir[0] = '/'; dir[1] = 0; } else { memcpy(dir, to, last); dir[last] = 0; }
    p = node_find(dir);
    if (!p || !p->is_dir) return -C_ENOENT;
    n = 0;
    while (to[last + 1 + n] && to[last + 1 + n] != '/') n++;
    if (!n || n > 63) return -C_EINVAL;
    for (Node *q = p; q; q = q->parent) if (q == k) return -C_EINVAL;     /* not into itself */
    if (there && node_delete(there) < 0) return -C_EBUSY;
    fat_deleted(k);                                    /* away from the old place on the stick (a folder with all in it) */
    {
        Node **pp;
        for (pp = &k->parent->child; *pp && *pp != k; pp = &(*pp)->next) ;
        if (*pp) *pp = k->next;
    }
    memcpy(k->name, to + last + 1, n);
    k->name[n] = 0;
    node_link(p, k);
    node_all_changed(k);
    return 0;
}

int node_delete(Node *k) {
    Node **p;
    if (!k->parent) return -C_EINVAL;
    if (k->is_dir && k->child) return -C_EINVAL;
    if (k->opens > 0) return -C_EBUSY;              /* a program still has it open: its memory must stay */
    fat_deleted(k);
    for (p = &k->parent->child; *p && *p != k; p = &(*p)->next) ;
    if (*p) *p = k->next;
    if (k->capacity) pages_free((u64)k->data, k->capacity / PAGE_SIZE);
    return 0;
}

/* Room for content: whole pages. Small files from the stick keep their
   memory until they grow. */
static int node_reserve(Node *k, u64 n) {
    u64 cap, pages;
    u8 *d;
    if (n <= k->capacity) return 1;
    cap = k->capacity ? k->capacity : 4096;
    while (cap < n) cap *= 2;
    pages = (cap + PAGE_SIZE - 1) / PAGE_SIZE;
    d = (u8 *)pages_alloc(pages);
    if (!d) return 0;
    if (k->size) memcpy(d, k->data, k->size);
    if (k->capacity) pages_free((u64)k->data, k->capacity / PAGE_SIZE);
    k->data = d;
    k->capacity = pages * PAGE_SIZE;
    return 1;
}

int node_write(Node *k, u64 pos, const u8 *src, u64 n) {
    /* still encrypted (the vault is sealed): writing plain text over it would put the plain
       text on the stick -- wait until the vault is open */
    if (k->sealed == 1) return -C_EACCES;
    if (k->sealed == 2) { k->sealed = 0; k->size = 0; }     /* an ignored outside file: replaced, now ours */
    if (pos > 256ull * 1024 * 1024 || n > 256ull * 1024 * 1024 || pos + n > 256ull * 1024 * 1024) return -C_ENOMEM;
    if (!node_reserve(k, pos + n)) return -C_ENOMEM;
    if (pos > k->size) memset(k->data + k->size, 0, pos - k->size);
    memcpy(k->data + pos, src, n);
    if (pos + n > k->size) k->size = pos + n;
    files_changed(k);
    return n;
}

void node_truncate(Node *k, u64 size) {
    if (k->sealed == 1) return;                 /* see node_write */
    if (size < k->size) { k->size = size; files_changed(k); }
}

void files_init(BootInfo *info) {
    int i;
    fs_root = kmalloc(sizeof(Node));
    fs_root->is_dir = 1;
    node_create("/documents", 1);
    node_create("/downloads", 1);                    /* curl saves here */
    node_create("/system", 1);
    node_create("/system/core", 1);                  /* the system's own data that is signed (the trusted authorities) */
    node_create("/system/bin", 1);                   /* the commands (ls, cat, sudo ...): one program each */
    for (i = 0; i < info->file_count; i++) {
        StickFile *s = &info->files[i];
        Node *k = node_create(s->path, s->is_dir);
        if (!k) { klog("File %s does not fit", s->path); continue; }
        if (!s->is_dir) {
            k->data = s->data;          /* stays where the firmware put it */
            k->size = s->size;
            k->capacity = 0;            /* 0 = not owned by the memory manager */
        }
        k->from_boot = ARCH_BOOT_FILES_SIGNED;           /* Pi: the initramfs is inside the signed boot.img */
    }
    klog("Files from the stick: %d", info->file_count);
}
