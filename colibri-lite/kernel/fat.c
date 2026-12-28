/* Colibri Lite -- saving to the stick (FAT32).

   At start all files are copied from \COLIBRI on the stick into memory
   (boot.c, files.c). Programs change them there. This file writes every
   change back to the stick, a moment later, through our own USB driver:

     - only a stick that has a COLIBRI folder at the top is ever written to
     - only things inside that COLIBRI folder are touched
     - long file names (like Windows and macOS write them) are understood

   A FAT32 stick in short: the disk is cut into "clusters" (a few KB each).
   A big table (the FAT) says for every cluster which cluster comes next in
   the same file. Folders are files full of 32-byte entries: name, first
   cluster, size. */
#include "kernel.h"

static int disk = -1;                  /* USB stick (usb.c index) */
static u64 part;                       /* where the FAT32 part begins (block) */
static u32 bps, spc, cluster_bytes;    /* bytes per sector, sectors per cluster */
static u32 fat_start, fat_size, nfats, data_start, clusters, root_cluster, fsinfo;
static u32 colibri_dir;                /* first cluster of \COLIBRI */
static u32 free_hint = 2;
static u32 free_count = 0xFFFFFFFF;    /* free clusters as FSInfo says (0xFFFFFFFF = unknown) */
static int free_changed;
static u8 *sector_buf;                 /* one page for small jobs */

/* --- Blocks ----------------------------------------------------------------- */
static int rd(u64 sector, u32 count, void *buf) { return blk_read(disk, part + sector, count, buf); }
static int wr(u64 sector, u32 count, const void *buf) { return blk_write(disk, part + sector, count, buf); }
static u64 cluster_sector(u32 c) { return data_start + (u64)(c - 2) * spc; }

/* --- The table (FAT), with a 32 KB window kept in memory ------------------------ */
#define WIN_SECTORS 64
static u8 *win;
static u32 win_first = 0xFFFFFFFF;
static int win_dirty;

static int win_flush(void) {
    if (!win_dirty) return 0;
    for (u32 f = 0; f < nfats; f++) {               /* every copy of the table */
        u32 n = WIN_SECTORS;
        if (win_first + n > fat_size) n = fat_size - win_first;
        if (wr(fat_start + f * fat_size + win_first, n, win) < 0) return -1;
    }
    win_dirty = 0;
    return 0;
}

static u32 *fat_entry(u32 c) {
    u32 sector = c * 4 / bps, first = sector - sector % WIN_SECTORS;
    if (sector >= fat_size) return 0;                   /* outside the table: a broken stick */
    if (first != win_first) {
        u32 n = WIN_SECTORS;
        if (win_flush() < 0) return 0;
        if (first + n > fat_size) n = fat_size - first;
        if (rd(fat_start + first, n, win) < 0) { win_first = 0xFFFFFFFF; return 0; }
        win_first = first;
    }
    return (u32 *)(win + (u64)(sector - first) * bps + (c * 4) % bps);
}

static u32 fat_get(u32 c) {
    u32 *e = c >= 2 && c < clusters + 2 ? fat_entry(c) : 0;
    return e ? *e & 0x0FFFFFFF : 0x0FFFFFFF;
}

static void fat_set(u32 c, u32 v) {
    u32 *e = c >= 2 && c < clusters + 2 ? fat_entry(c) : 0;
    if (!e) return;
    *e = (*e & 0xF0000000) | (v & 0x0FFFFFFF);
    win_dirty = 1;
}

static int is_end(u32 c) { return c < 2 || c >= 0x0FFFFFF8; }

static void chain_free(u32 c) {
    for (int guard = 0; !is_end(c) && guard < 4000000; guard++) {
        u32 next = fat_get(c);
        fat_set(c, 0);
        if (c < free_hint) free_hint = c;
        if (free_count != 0xFFFFFFFF) { free_count++; free_changed = 1; }
        c = next;
    }
}

/* keep the free-space note in the FSInfo sector right (other systems trust it) */
static int fsinfo_ok(void) {
    return fsinfo && fsinfo < 0xFFFF && rd(fsinfo, 1, sector_buf) == 0 && !memcmp(sector_buf, "RRaA", 4) &&
           !memcmp(sector_buf + 484, "rrAa", 4);
}
static void fsinfo_save(void) {
    if (!free_changed || !fsinfo_ok()) return;
    *(u32 *)(sector_buf + 488) = free_count;
    *(u32 *)(sector_buf + 492) = free_hint;
    if (wr(fsinfo, 1, sector_buf) == 0) free_changed = 0;
}

static u32 cluster_alloc(u32 after) {
    for (u32 i = 0; i < clusters; i++) {
        u32 c = free_hint + i;
        if (c >= clusters + 2) c -= clusters;
        if (fat_get(c) == 0) {
            fat_set(c, 0x0FFFFFFF);
            if (after) fat_set(after, c);
            free_hint = c + 1 >= clusters + 2 ? 2 : c + 1;
            if (free_count != 0xFFFFFFFF && free_count) { free_count--; free_changed = 1; }
            return c;
        }
    }
    klog("Stick: full");
    return 0;
}

/* --- Folders --------------------------------------------------------------------- */
typedef struct {
    u32 first;                         /* first cluster */
    u32 list[512];                     /* its clusters */
    int count;
    u8 *buf;                           /* all entries */
    u64 bytes;
} Dir;

static void dir_free(Dir *d) { if (d->buf) pages_free((u64)d->buf, (d->bytes + PAGE_SIZE - 1) / PAGE_SIZE); d->buf = 0; }

static int dir_load(Dir *d, u32 first) {
    u32 c = first;
    memset(d, 0, sizeof(*d));
    d->first = first;
    if (first < 2 || first >= clusters + 2) return -1;
    while (!is_end(c) && c < clusters + 2 && d->count < 512) { d->list[d->count++] = c; c = fat_get(c); }
    d->bytes = (u64)d->count * cluster_bytes;
    d->buf = (u8 *)pages_alloc((d->bytes + PAGE_SIZE - 1) / PAGE_SIZE);
    if (!d->buf) return -1;
    for (int i = 0; i < d->count; i++)
        if (rd(cluster_sector(d->list[i]), spc, d->buf + (u64)i * cluster_bytes) < 0) { dir_free(d); return -1; }
    return 0;
}

static int dir_save_at(Dir *d, int entry) {          /* write the cluster holding this entry */
    int i = (int)((u64)entry * 32 / cluster_bytes);
    return wr(cluster_sector(d->list[i]), spc, d->buf + (u64)i * cluster_bytes);
}

/* the folder needs more room: one more cluster, empty */
static int dir_grow(Dir *d) {
    u32 c;
    u8 *nb;
    if (d->count >= 512) return -1;
    c = cluster_alloc(d->list[d->count - 1]);
    if (!c) return -1;
    nb = (u8 *)pages_alloc((d->bytes + cluster_bytes + PAGE_SIZE - 1) / PAGE_SIZE);
    if (!nb) return -1;
    memcpy(nb, d->buf, d->bytes);
    memset(nb + d->bytes, 0, cluster_bytes);
    dir_free(d);
    d->buf = nb;
    d->list[d->count++] = c;
    d->bytes += cluster_bytes;
    return wr(cluster_sector(c), spc, d->buf + d->bytes - cluster_bytes);
}


/* long name piece (UCS-2) -> UTF-8, the same way boot.c reads names */
static int put_char(char *out, int n, u16 c) {
    if (n > 250) return n;
    if (c < 0x80) out[n++] = (char)c;
    else if (c < 0x800) { out[n++] = (char)(0xC0 | (c >> 6)); out[n++] = (char)(0x80 | (c & 63)); }
    else out[n++] = '_';
    return n;
}

static u8 short_sum(const u8 *n) {
    u8 s = 0;
    for (int i = 0; i < 11; i++) s = (u8)(((s & 1) << 7) + (s >> 1) + n[i]);
    return s;
}

typedef struct { int entry, first_slot; u32 cluster, size; int is_dir; } Found;

/* look for a name in a loaded folder */
static int dir_find(Dir *d, const char *name, Found *f) {
    u16 lfn[260];
    int lfn_ok = 0, lfn_start = -1;
    u8 lfn_sum = 0;
    int n = (int)(d->bytes / 32);
    for (int i = 0; i < n; i++) {
        u8 *e = d->buf + i * 32;
        char got[256];
        int k = 0;
        if (e[0] == 0) break;
        if (e[0] == 0xE5) { lfn_ok = 0; continue; }
        if (e[11] == 0x0F) {                          /* a piece of a long name */
            int ord = e[0] & 0x1F;
            static const int pos[13] = {1, 3, 5, 7, 9, 14, 16, 18, 20, 22, 24, 28, 30};
            if (e[0] & 0x40) { memset(lfn, 0, sizeof(lfn)); lfn_ok = 1; lfn_start = i; lfn_sum = e[13]; }
            if (!lfn_ok || ord < 1 || ord > 20 || e[13] != lfn_sum) { lfn_ok = 0; continue; }
            for (int j = 0; j < 13; j++) lfn[(ord - 1) * 13 + j] = (u16)(e[pos[j]] | e[pos[j] + 1] << 8);
            continue;
        }
        if (e[11] & 0x08) { lfn_ok = 0; continue; }   /* the stick's name */
        if (lfn_ok && short_sum(e) == lfn_sum) {
            for (int j = 0; j < 259 && lfn[j] && lfn[j] != 0xFFFF; j++) k = put_char(got, k, lfn[j]);
        } else {
            for (int j = 0; j < 8 && e[j] != ' '; j++) got[k++] = (char)e[j];
            if (e[8] != ' ') { got[k++] = '.'; for (int j = 8; j < 11 && e[j] != ' '; j++) got[k++] = (char)e[j]; }
            lfn_start = i;
        }
        got[k] = 0;
        if (!lfn_ok || short_sum(e) != lfn_sum) lfn_start = i;
        lfn_ok = 0;
        if (same_name(got, name)) {
            f->entry = i;
            f->first_slot = lfn_start;
            f->cluster = (u32)(e[20] | e[21] << 8) << 16 | (u32)(e[26] | e[27] << 8);
            f->size = *(u32 *)(e + 28);
            f->is_dir = (e[11] & 0x10) != 0;
            return 1;
        }
    }
    return 0;
}

static void fat_time(u16 *date, u16 *time) {
    Time t;
    clock_read(&t);
    *date = (u16)(((t.year - 1980) << 9) | (t.month << 5) | t.day);
    *time = (u16)((t.hour << 11) | (t.minute << 5) | (t.second / 2));
}

/* a short 8.3 name nobody in this folder uses yet, like NOTES~1.TXT */
static void make_short(Dir *d, const char *name, u8 *out) {
    const char *dot = 0;
    char base[8];
    int bn = 0;
    for (const char *p = name; *p; p++) if (*p == '.') dot = p;
    if (dot == name) dot = 0;
    for (const char *p = name; *p && p != dot && bn < 6; p++) {
        char c = *p;
        if (c >= 'a' && c <= 'z') c -= 32;
        if ((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == '_') base[bn++] = c;
    }
    if (!bn) base[bn++] = 'F';
    for (int num = 1; num < 1000000; num++) {
        char digits[8];
        int dn = 0, len, taken = 0;
        for (int v = num; v; v /= 10) digits[dn++] = (char)('0' + v % 10);
        memset(out, ' ', 11);
        len = bn;
        if (len + 1 + dn > 8) len = 8 - 1 - dn;
        memcpy(out, base, len);
        out[len] = '~';
        for (int j = 0; j < dn; j++) out[len + 1 + j] = (u8)digits[dn - 1 - j];
        if (dot) {
            int en = 0;
            for (const char *p = dot + 1; *p && en < 3; p++) {
                char c = *p;
                if (c >= 'a' && c <= 'z') c -= 32;
                if ((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9')) out[8 + en++] = (u8)c;
            }
        }
        for (int i = 0; i < (int)(d->bytes / 32); i++) {
            u8 *e = d->buf + i * 32;
            if (e[0] == 0) break;
            if (e[0] != 0xE5 && e[11] != 0x0F && !memcmp(e, out, 11)) { taken = 1; break; }
        }
        if (!taken) return;
    }
}

/* UTF-8 -> UCS-2 for long names */
static int to_ucs2(const char *s, u16 *out, int max) {
    int n = 0;
    const u8 *p = (const u8 *)s;
    while (*p && n < max) {
        if (*p < 0x80) out[n++] = *p++;
        else if ((*p & 0xE0) == 0xC0 && p[1]) { out[n++] = (u16)((*p & 31) << 6 | (p[1] & 63)); p += 2; }
        else if ((*p & 0xF0) == 0xE0 && p[1] && p[2]) { out[n++] = (u16)((*p & 15) << 12 | (p[1] & 63) << 6 | (p[2] & 63)); p += 3; }
        else { out[n++] = '_'; p++; while ((*p & 0xC0) == 0x80) p++; }
    }
    return n;
}

/* add a new entry (long name + short name); returns the short entry's index */
static int dir_add(Dir *d, const char *name, u8 attr, u32 cluster, u32 size) {
    u16 u[256];
    u8 sn[11];
    int len = to_ucs2(name, u, 255), parts = (len + 12) / 13, need = parts + 1, run = 0, at = -1;
    u16 date, time;
    if (len == 0) return -1;
    make_short(d, name, sn);
    for (;;) {
        int n = (int)(d->bytes / 32);
        run = 0;
        for (int i = 0; i < n; i++) {
            u8 c = d->buf[i * 32];
            if (c == 0 || c == 0xE5) { if (++run == need) { at = i - need + 1; break; } }
            else run = 0;
        }
        if (at >= 0) break;
        if (dir_grow(d) < 0) return -1;
    }
    for (int k = 0; k < parts; k++) {                 /* long name, last piece first */
        static const int pos[13] = {1, 3, 5, 7, 9, 14, 16, 18, 20, 22, 24, 28, 30};
        int ord = parts - k;
        u8 *e = d->buf + (at + k) * 32;
        memset(e, 0, 32);
        e[0] = (u8)(ord | (k == 0 ? 0x40 : 0));
        e[11] = 0x0F;
        e[13] = short_sum(sn);
        for (int j = 0; j < 13; j++) {
            int ci = (ord - 1) * 13 + j;
            u16 c = ci < len ? u[ci] : ci == len ? 0 : 0xFFFF;
            e[pos[j]] = (u8)c;
            e[pos[j] + 1] = (u8)(c >> 8);
        }
    }
    {
        u8 *e = d->buf + (at + parts) * 32;
        memset(e, 0, 32);
        memcpy(e, sn, 11);
        e[11] = attr;
        fat_time(&date, &time);
        *(u16 *)(e + 14) = time; *(u16 *)(e + 16) = date; *(u16 *)(e + 18) = date;
        *(u16 *)(e + 22) = time; *(u16 *)(e + 24) = date;
        *(u16 *)(e + 20) = (u16)(cluster >> 16);
        *(u16 *)(e + 26) = (u16)cluster;
        *(u32 *)(e + 28) = size;
    }
    for (int k = 0; k <= parts; k++) {                /* the clusters these entries are in */
        int ci = (int)((u64)(at + k) * 32 / cluster_bytes);
        if (k == 0 || ci != (int)((u64)(at + k - 1) * 32 / cluster_bytes))
            if (dir_save_at(d, at + k) < 0) return -1;
    }
    return at + parts;
}

/* walk a path inside \COLIBRI; create missing folders if asked */
static u32 dir_for(const char *path, int create, const char **last) {
    u32 cur = colibri_dir;
    char part_name[256];
    for (;;) {
        int n = 0;
        Dir d;
        Found f;
        while (*path == '/') path++;
        while (path[n] && path[n] != '/') n++;
        if (!path[n]) { *last = path; return cur; }     /* the last piece is the file */
        if (n > 255) return 0;
        memcpy(part_name, path, n);
        part_name[n] = 0;
        path += n;
        if (dir_load(&d, cur) < 0) return 0;
        if (dir_find(&d, part_name, &f)) {
            dir_free(&d);
            if (!f.is_dir) return 0;
            cur = f.cluster;
            continue;
        }
        if (!create) { dir_free(&d); return 0; }
        {   /* new folder: one empty cluster with "." and ".." */
            u32 c = cluster_alloc(0);
            u8 *z = sector_buf;
            u16 date, time;
            if (!c) { dir_free(&d); return 0; }
            memset(z, 0, PAGE_SIZE);
            for (u32 s = 1; s < spc; s++) wr(cluster_sector(c) + s, 1, z);
            fat_time(&date, &time);
            memset(z, ' ', 11); z[0] = '.';
            z[11] = 0x10;
            *(u16 *)(z + 20) = (u16)(c >> 16); *(u16 *)(z + 26) = (u16)c;
            *(u16 *)(z + 22) = time; *(u16 *)(z + 24) = date;
            memset(z + 32, ' ', 11); z[32] = '.'; z[33] = '.';
            z[43] = 0x10;
            {
                u32 up = cur == root_cluster ? 0 : cur;
                *(u16 *)(z + 52) = (u16)(up >> 16); *(u16 *)(z + 58) = (u16)up;
            }
            *(u16 *)(z + 54) = time; *(u16 *)(z + 56) = date;
            if (wr(cluster_sector(c), 1, z) < 0 || dir_add(&d, part_name, 0x10, c, 0) < 0) { dir_free(&d); return 0; }
            dir_free(&d);
            cur = c;
        }
    }
}

/* --- Writing one file --------------------------------------------------------------- */
/* Safe against a power cut: the new content goes into new clusters while the old ones stay;
   only then one directory sector switches the file over, and after that the old clusters are
   freed. Cut before the switch: the old file is still whole (the new clusters are lost space);
   cut after it: the new file is whole. Never half old, half new. */
static int write_file(const char *path, const u8 *data, u64 size) {
    const char *name;
    u32 dirc, first = 0, old = 0, *list = 0, count, i, list_pages = 0;
    Dir d;
    Found f;
    int r = -1;
    if (size > 0xFFFFFFFFull) return -1;
    dirc = dir_for(path, 1, &name);
    if (!dirc || !*name) return -1;
    if (dir_load(&d, dirc) < 0) return -1;
    if (dir_find(&d, name, &f)) {
        if (f.is_dir) goto out;
        old = f.cluster;                              /* freed only after the switch */
    } else {
        f.entry = dir_add(&d, name, 0x20, 0, 0);
        if (f.entry < 0) goto out;
    }
    /* new clusters for the content, written in runs of neighbours */
    count = (u32)((size + cluster_bytes - 1) / cluster_bytes);
    if (count) {
        list_pages = (count * 4 + PAGE_SIZE - 1) / PAGE_SIZE;
        list = (u32 *)pages_alloc(list_pages);
        if (!list) goto out;
        for (i = 0; i < count; i++) {
            list[i] = cluster_alloc(i ? list[i - 1] : 0);
            if (!list[i]) { if (i) chain_free(list[0]); win_flush(); goto out; }
        }
        first = list[0];
        for (i = 0; i < count;) {
            u32 run = 1;
            guard_pet();                              /* big files take long: that is not a freeze */
            u64 off = (u64)i * cluster_bytes, bytes;
            while (i + run < count && list[i + run] == list[i] + run && run < 8) run++;
            bytes = (u64)run * cluster_bytes;
            if (off + bytes <= size) {
                if (wr(cluster_sector(list[i]), run * spc, data + off) < 0) goto out;
            } else {                                  /* the last piece: fill up with zeros */
                u64 have = size - off, pages = (bytes + PAGE_SIZE - 1) / PAGE_SIZE;
                u8 *tmp = (u8 *)pages_alloc(pages);
                if (!tmp) goto out;
                memset(tmp, 0, bytes);
                memcpy(tmp, data + off, have);
                r = wr(cluster_sector(list[i]), run * spc, tmp);
                pages_free((u64)tmp, pages);
                if (r < 0) goto out;
                r = -1;
            }
            i += run;
        }
    }
    {
        u8 *e = d.buf + f.entry * 32;
        u16 date, time;
        fat_time(&date, &time);
        *(u16 *)(e + 20) = (u16)(first >> 16);
        *(u16 *)(e + 26) = (u16)first;
        *(u32 *)(e + 28) = (u32)size;
        *(u16 *)(e + 22) = time; *(u16 *)(e + 24) = date; *(u16 *)(e + 18) = date;
        e[11] |= 0x20;                                /* "changed" (archive) */
    }
    if (win_flush() < 0 || dir_save_at(&d, f.entry) < 0) goto out;   /* new chain first, then the switch */
    first = 0;                                    /* switched: the new chain is the file now */
    if (old >= 2) { chain_free(old); win_flush(); }
    r = 0;
out:
    if (r < 0 && first) { chain_free(first); win_flush(); }   /* failed before the switch: the old file stays */
    if (list) pages_free((u64)list, list_pages);
    dir_free(&d);
    return r;
}

static void free_tree(u32 c, int depth) {            /* a folder and everything in it */
    Dir d;
    if (depth < 8 && dir_load(&d, c) == 0) {
        for (int i = 0; i < (int)(d.bytes / 32); i++) {
            u8 *e = d.buf + i * 32;
            u32 k = (u32)(e[20] | e[21] << 8) << 16 | (u32)(e[26] | e[27] << 8);
            if (e[0] == 0) break;
            if (e[0] == 0xE5 || e[0] == '.' || e[11] == 0x0F || (e[11] & 0x08)) continue;
            if (e[11] & 0x10) free_tree(k, depth + 1); else chain_free(k);
        }
        dir_free(&d);
    }
    chain_free(c);
}

static int delete_path(const char *path) {
    const char *name;
    u32 dirc = dir_for(path, 0, &name);
    Dir d;
    Found f;
    int r = 0;
    if (!dirc || !*name) return 0;                    /* was never on the stick */
    if (dir_load(&d, dirc) < 0) return -1;
    if (dir_find(&d, name, &f)) {
        for (int i = f.first_slot; i <= f.entry; i++) d.buf[i * 32] = 0xE5;
        for (int i = f.first_slot; i <= f.entry; i++)
            if (i == f.first_slot || (u64)i * 32 / cluster_bytes != (u64)(i - 1) * 32 / cluster_bytes) r |= dir_save_at(&d, i);
        if (f.is_dir) free_tree(f.cluster, 0); else chain_free(f.cluster);
        r |= win_flush();
    }
    dir_free(&d);
    return r;
}

/* --- Finding our stick ----------------------------------------------------------------- */
static int fat_tries;                  /* tell why only on the first look */
#define why(...) do { if (!fat_tries) klog(__VA_ARGS__); } while (0)
static int try_volume(u64 start) {
    u8 *b = sector_buf;
    Dir d;
    Found f;
    part = start;
    if (rd(0, 1, b) < 0) { why("Stick: sector %lu can not be read", start); return 0; }
    if (b[510] != 0x55 || b[511] != 0xAA) return 0;
    if (*(u16 *)(b + 22) != 0 || *(u16 *)(b + 17) != 0) return 0;     /* not FAT32 */
    bps = *(u16 *)(b + 11);
    spc = b[13];
    if (bps != blk_size(disk) || !spc || (spc & (spc - 1))) { if (start) why("Stick: odd sizes (%u / %u)", bps, spc); return 0; }
    fat_start = *(u16 *)(b + 14);
    nfats = b[16];
    fat_size = *(u32 *)(b + 36);
    root_cluster = *(u32 *)(b + 44);
    fsinfo = *(u16 *)(b + 48);
    {   /* the stick's own numbers must fit together: they come from outside (a card someone made) */
        u64 total = *(u32 *)(b + 32), ds = (u64)fat_start + (u64)nfats * fat_size;
        if (!nfats || nfats > 2 || !fat_size || !fat_start || ds >= total) { why("Stick: odd FAT32 numbers"); return 0; }
        data_start = (u32)ds;
        clusters = (u32)((total - ds) / spc);
        cluster_bytes = bps * spc;
        if ((u64)fat_size * bps / 4 < (u64)clusters + 2) { why("Stick: the FAT is too small for the stick"); return 0; }
    }
    if (cluster_bytes > 64 * 1024 || clusters < 65525 / 16 || root_cluster < 2 || root_cluster >= clusters + 2) { why("Stick: odd FAT32 numbers"); return 0; }
    win_first = 0xFFFFFFFF;
    win_dirty = 0;
    if (dir_load(&d, root_cluster) < 0) { why("Stick: top folder can not be read"); return 0; }
    if (!dir_find(&d, "colibri", &f) || !f.is_dir) { why("Stick: no COLIBRI folder at sector %lu", start); dir_free(&d); return 0; }
    dir_free(&d);
    colibri_dir = f.cluster;
    return 1;
}

static int find_volume(void) {
    u8 *b = sector_buf;
    part = 0;
    if (try_volume(0)) return 1;                      /* no partition table */
    part = 0;
    if (rd(0, 1, b) < 0 || b[510] != 0x55 || b[511] != 0xAA) return 0;
    if (b[450] == 0xEE) {                             /* GPT */
        u64 entries;
        u32 n, size;
        if (rd(1, 1, b) < 0 || memcmp(b, "EFI PART", 8)) return 0;
        entries = *(u64 *)(b + 72);
        n = *(u32 *)(b + 80);
        size = *(u32 *)(b + 84);
        if (size < 128 || n > 128) n = 128;
        for (u32 i = 0; i < n; i++) {
            u64 first;
            part = 0;
            if (rd(entries + (u64)i * size / bps, 1, b) < 0) return 0;
            first = *(u64 *)(b + (i * size) % bps + 32);
            if (first && try_volume(first)) return 1;
        }
        return 0;
    }
    {
        u32 starts[4];
        for (int i = 0; i < 4; i++) starts[i] = *(u32 *)(b + 446 + 16 * i + 8);
        for (int i = 0; i < 4; i++) if (starts[i] && try_volume(starts[i])) return 1;
    }
    return 0;
}

/* --- What has to be saved --------------------------------------------------------------- */
#define MAX_GONE 64
static char gone[MAX_GONE][160];
static int gone_count;
static volatile int changes;
static u64 last_change;
int fat_on;

static int node_path(Node *n, char *out, int max) {
    int len;
    if (!n->parent) { out[0] = 0; return 0; }
    len = node_path(n->parent, out, max);
    return len + format(out + len, max - len, "/%s", n->name);
}

void fat_changed(Node *n) {
    if (!fat_on) return;
    n->dirty = 1;
    changes = 1;
    last_change = time_ms();
}

void fat_deleted(Node *n) {
    u64 f = irq_save();
    char path[256];
    node_path(n, path, sizeof(path));
    vault_deleted(path);
    if (fat_on && gone_count < MAX_GONE) {
        node_path(n, gone[gone_count], sizeof(gone[0]));
        gone_count++;
        changes = 1;
        last_change = time_ms();
    }
    irq_restore(f);
}

/* vault.key is written after every other file: it names the version each required file must
   have, so a power cut in between leaves files newer than it says (which it accepts), never
   older ones (which would look like a rollback) */
static Node *flush_later;
static int flush_node(Node *n) {
    int r = 0;
    for (Node *k = n->child; k; k = k->next) {
        if (k->dirty && k != flush_later) {
            char path[256];
            guard_pet();
            u8 *copy = 0;
            u64 size, pages = 0, f = irq_save();      /* a snapshot: programs may go on changing it */
            k->dirty = 0;
            node_path(k, path, sizeof(path));
            size = k->size;
            if (!k->is_dir && size) {
                pages = (size + PAGE_SIZE - 1) / PAGE_SIZE;
                copy = (u8 *)pages_alloc(pages);
                if (copy) memcpy(copy, k->data, size);
            }
            irq_restore(f);
            if (k->is_dir) {
                char p2[260];
                const char *last;
                format(p2, sizeof(p2), "%s/x", path);
                if (!dir_for(p2, 1, &last)) { r = -1; k->dirty = 1; }
            } else if (size && !copy) { r = -1; k->dirty = 1; }
            else {
                int enc = 0;
                if (!vault_write_plan(k, path, &enc)) k->dirty = 1;              /* the vault is closed: later */
                else if (enc) {
                    u64 esize, epages;
                    u8 *e = vault_encrypt(path, copy ? copy : (const u8 *)"", size, &esize, &epages);
                    if (!e) { r = -1; k->dirty = 1; }
                    else {
                        if (write_file(path, e, esize) < 0) { r = -1; k->dirty = 1; klog("Stick: could not save %s", path); }
                        pages_free((u64)e, epages);
                    }
                    if (copy) memset(copy, 0, size);
                } else if (write_file(path, copy, size) < 0) { r = -1; k->dirty = 1; klog("Stick: could not save %s", path); }
            }
            if (copy) pages_free((u64)copy, pages);
        }
        if (k->is_dir && flush_node(k) < 0) r = -1;
    }
    return r;
}

/* write everything that changed; 0 = all saved */
int fat_flush(void) {
    int r = 0;
    u64 t0 = time_ms();
    if (!fat_on || !changes) return 0;
    changes = 0;
    for (;;) {
        char path[160];
        u64 f = irq_save();
        if (!gone_count) { irq_restore(f); break; }
        memcpy(path, gone[0], sizeof(path));
        memmove(gone[0], gone[1], (u64)(gone_count - 1) * sizeof(gone[0]));
        gone_count--;
        irq_restore(f);
        if (delete_path(path) < 0) r = -1;
    }
    flush_later = node_find("/system/vault.key");
    if (flush_node(node_root()) < 0) r = -1;
    flush_later = 0;
    /* now vault.key (and what changed meanwhile) -- only when every file before it got out,
       else it would name versions the stick does not have yet (tried again later) */
    if (r == 0) { if (flush_node(node_root()) < 0) r = -1; }
    if (win_flush() < 0) r = -1;
    fsinfo_save();
    klog("Stick: saved (%lu ms)", time_ms() - t0);
    if (r < 0) { changes = 1; klog("Stick: saving failed, will try again"); }
    return r;
}

/* from the kernel loop: save one second after the last change */
static void log_to_stick(void) {
    /* the log as /system/log.txt on the stick: when something goes wrong on a
       real PC, plug the stick into another computer and read it there */
    static u64 next = 20000, saved;
    static char text[16384];
    Node *n;
    int len;
    if (time_ms() < next || klog_size() == saved) return;
    next = time_ms() + 60000;
    saved = klog_size();
    len = klog_read(text, sizeof(text));
    if (!(n = node_find("/system/log.txt"))) n = node_create("/system/log.txt", 0);
    if (!n) return;
    node_truncate(n, 0);
    node_write(n, 0, (const u8 *)text, (u64)len);
}

void fat_service(void) {
    static u64 last_try, next_look = 2000;
    if (!fat_on && disk < 0 && time_ms() > next_look && time_ms() < 30000) {   /* stick showed up late? */
        next_look = time_ms() + 2000;
        fat_init();
    }
    log_to_stick();
    if (!fat_on || !changes) return;
    if (time_ms() - last_change < 1000 || time_ms() - last_try < 3000) return;
    last_try = time_ms();
    fat_flush();
}

/* df: the stick (PC and Pi) */
int guard_disk_info(CDiskInfo *o) {
    memset(o, 0, sizeof(*o));
    o->found = disk >= 0 || fat_on;
    o->saving = fat_on;
    o->unsaved = fat_on && changes;
    if (fat_on) {
        o->cluster = cluster_bytes;
        o->total = (u64)clusters * cluster_bytes;
        o->free = free_count == 0xFFFFFFFF ? ~0ull : (u64)free_count * cluster_bytes;
    }
    if (disk >= 0) o->block = blk_size(disk);
    return 0;
}

void fat_init(void) {
    if (!sector_buf) sector_buf = (u8 *)pages_alloc(1);
    if (!win) win = (u8 *)pages_alloc(WIN_SECTORS * 4096 / PAGE_SIZE);
    if (!sector_buf || !win) return;
    for (int nth = 0; nth < 4; nth++) {
        disk = blk_find(nth);
        if (disk < 0) break;
        if (find_volume()) {
            fat_on = 1;
            if (fsinfo_ok()) {
                free_count = *(u32 *)(sector_buf + 488);
                if (free_count > clusters) free_count = 0xFFFFFFFF;
                if (*(u32 *)(sector_buf + 492) >= 2 && *(u32 *)(sector_buf + 492) < clusters + 2) free_hint = *(u32 *)(sector_buf + 492);
            }
            klog("Stick: saving on (FAT32, %u byte clusters)", cluster_bytes);
            return;
        }
    }
    disk = -1;
    if (fat_tries++ == 0) klog("Stick: no FAT32 stick with a COLIBRI folder -- changes stay in memory only");
}
