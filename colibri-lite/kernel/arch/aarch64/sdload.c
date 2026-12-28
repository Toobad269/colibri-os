/* Colibri Lite -- at start, the files in \COLIBRI on the SD card into memory.

   On the PC the UEFI firmware reads \COLIBRI from the stick before the
   kernel starts (arch/x86_64/boot.c). The Pi's firmware only loads the
   kernel and the initramfs, so here the kernel reads the folder itself,
   right after the files from the initramfs are in place (files_init) and
   before the accounts and settings are read (console.c). What is on the
   card wins over the initramfs: an account or a document saved last time
   is there again -- except the programs and the signed list (/system/bin,
   /system/core, /system/manifest.txt): those come only from boot.img.

   This file is part of the unity build after fat.c and uses its helpers
   (folders, the FAT, the sector reads). It only reads. */

#define SD_LOAD_MAX (256ull << 20)      /* at most 256 MB of files */
static u64 sd_load_bytes;
static int sd_load_files, sd_load_dirs;

static int sd_starts(const char *s, const char *p) { while (*p) if (*s++ != *p++) return 0; return 1; }
/* one file: its cluster chain into fresh memory */
static void sd_load_file(const char *path, u32 c, u32 size) {
    u64 pages = ((u64)size + PAGE_SIZE - 1) / PAGE_SIZE, room = pages * PAGE_SIZE, done = 0;
    u8 *data = 0, *tmp = 0;
    Node *k;
    /* the programs and the signed list come only from boot.img (signed, see docs/SECUREBOOT.md):
       a copy on the card must not replace them -- not even an older, once signed one */
    /* ... and so do the settings (config/: control.conf, net.conf, ...): a .conf on the card is ignored */
    {   /* the file tree ignores upper/lower case: so does this check (System/Manifest.TXT is the same file) */
        char lp[160];
        Node *old;
        int l = 0;
        for (; path[l] && l < 159; l++) lp[l] = (char)lower(path[l]);
        lp[l] = 0;
        if (sd_starts(lp, "/system/bin/") || sd_starts(lp, "/system/core/") || !strcmp(lp, "/system/manifest.txt") ||
            (sd_starts(lp, "/system/") && l > 5 && !strcmp(lp + l - 5, ".conf")) ||
            ((old = node_find(path)) && old->from_boot)) {
            klog("SD card: %s ignored (system files come from boot.img)", path);
            return;
        }
    }
    if (sd_load_bytes + size > SD_LOAD_MAX) { klog("SD card: %s left out (too much)", path); return; }
    if (size) {
        data = (u8 *)pages_alloc(pages);
        tmp = (u8 *)pages_alloc((cluster_bytes + PAGE_SIZE - 1) / PAGE_SIZE);
        if (!data || !tmp) goto fail;
        for (u32 steps = 0; done < size; steps++) {
            u64 part_bytes = size - done < cluster_bytes ? size - done : cluster_bytes;
            if (is_end(c) || c >= clusters + 2 || steps > clusters) goto fail;   /* a broken chain */
            if (rd(cluster_sector(c), spc, tmp) < 0) goto fail;
            memcpy(data + done, tmp, part_bytes);
            done += part_bytes;
            c = fat_get(c);
        }
        pages_free((u64)tmp, (cluster_bytes + PAGE_SIZE - 1) / PAGE_SIZE);
        tmp = 0;
    }
    k = node_create(path, 0);
    if (!k || k->is_dir) goto fail;
    if (k->capacity) pages_free((u64)k->data, k->capacity / PAGE_SIZE);
    k->data = data;
    k->size = size;
    k->capacity = size ? room : 0;
    sd_load_bytes += size;
    sd_load_files++;
    return;
fail:
    klog("SD card: could not read %s", path);
    if (data) pages_free((u64)data, pages);
    if (tmp) pages_free((u64)tmp, (cluster_bytes + PAGE_SIZE - 1) / PAGE_SIZE);
}

/* one folder and everything in it */
static void sd_load_dir(u32 first, const char *path, int depth) {
    u64 dir_pages = (sizeof(Dir) + PAGE_SIZE - 1) / PAGE_SIZE;
    Dir *d = (Dir *)pages_alloc(dir_pages);           /* big (its cluster list): not on the stack */
    u16 lfn[260];
    int lfn_ok = 0, n;
    u8 lfn_sum = 0;
    if (!d) return;
    if (depth > 8 || dir_load(d, first) < 0) { pages_free((u64)d, dir_pages); return; }
    n = (int)(d->bytes / 32);
    for (int i = 0; i < n; i++) {
        u8 *e = d->buf + i * 32;
        char name[256], child[160];
        int k = 0, p = 0, upper_only = 1;
        u32 cluster;
        if (e[0] == 0) break;
        if (e[0] == 0xE5) { lfn_ok = 0; continue; }
        if (e[11] == 0x0F) {                              /* a piece of a long name */
            static const int pos[13] = {1, 3, 5, 7, 9, 14, 16, 18, 20, 22, 24, 28, 30};
            int ord = e[0] & 0x1F;
            if (e[0] & 0x40) { memset(lfn, 0, sizeof(lfn)); lfn_ok = 1; lfn_sum = e[13]; }
            if (!lfn_ok || ord < 1 || ord > 20 || e[13] != lfn_sum) { lfn_ok = 0; continue; }
            for (int j = 0; j < 13; j++) lfn[(ord - 1) * 13 + j] = (u16)(e[pos[j]] | e[pos[j] + 1] << 8);
            continue;
        }
        if (e[11] & 0x08) { lfn_ok = 0; continue; }       /* the card's name */
        if (lfn_ok && short_sum(e) == lfn_sum) {
            for (int j = 0; j < 259 && lfn[j] && lfn[j] != 0xFFFF; j++) k = put_char(name, k, lfn[j]);
        } else {
            for (int j = 0; j < 8 && e[j] != ' '; j++) name[k++] = (char)e[j];
            if (e[8] != ' ') { name[k++] = '.'; for (int j = 8; j < 11 && e[j] != ' '; j++) name[k++] = (char)e[j]; }
        }
        name[k] = 0;
        lfn_ok = 0;
        if (!k || name[0] == '.') continue;               /* ., .. and the Mac's hidden files */
        /* a name all in capitals (an old 8.3 name like "SYSTEM") becomes lower case, like on the PC */
        for (int j = 0; name[j]; j++) if (name[j] >= 'a' && name[j] <= 'z') upper_only = 0;
        while (path[p] && p < 150) { child[p] = path[p]; p++; }
        child[p++] = '/';
        for (int j = 0; name[j] && p < 158; j++)
            child[p++] = upper_only && name[j] >= 'A' && name[j] <= 'Z' ? name[j] + 32 : name[j];
        child[p] = 0;
        cluster = (u32)(e[20] | e[21] << 8) << 16 | (u32)(e[26] | e[27] << 8);
        if (e[11] & 0x10) {
            if (!node_create(child, 1)) continue;
            sd_load_dirs++;
            if (cluster >= 2 && cluster < clusters + 2) sd_load_dir(cluster, child, depth + 1);
        } else sd_load_file(child, cluster, *(u32 *)(e + 28));
    }
    dir_free(d);
    pages_free((u64)d, dir_pages);
}

/* at start, before fat_init (main.c): everything in \\COLIBRI into the file tree */
void boot_files_load(void) {
    if (!sector_buf) sector_buf = (u8 *)pages_alloc(1);
    if (!win) win = (u8 *)pages_alloc(WIN_SECTORS * 4096 / PAGE_SIZE);
    if (!sector_buf || !win) return;
    disk = blk_find(0);
    if (disk < 0) return;
    fat_tries = 1;                                       /* fat_init tells the reasons, not this */
    if (find_volume()) {
        u64 t0 = time_ms();
        sd_load_dir(colibri_dir, "", 0);
        klog("SD card: %d files and %d folders from \\COLIBRI (%lu KB, %lu ms)", sd_load_files, sd_load_dirs,
             sd_load_bytes >> 10, time_ms() - t0);
    }
    fat_tries = 0;
    disk = -1;                                           /* fat_init opens it again for saving */
}
