/* df -- the stick: how big, how full, whether everything is saved. */
#include "common.h"

int main(int argc, char **argv) {
    CDiskInfo d;
    char t[16], u[16], f[16];
    cmd_start(argc, argv);
    if (c_disk_info(&d) < 0 || !d.found) { printf("no stick found: nothing is saved (only until the next start)\n"); return 1; }
    size_text(t, sizeof(t), (long)d.total);
    if (d.free == ~0ull) { printf("stick  %s  (free space unknown)\n", t); return 0; }
    size_text(u, sizeof(u), (long)(d.total - d.free));
    size_text(f, sizeof(f), (long)d.free);
    if (on_screen) printf("%sSIZE      USED      FREE      USE%%  SAVED%s\n", col(C_DIM), col(C_OFF));
    printf("%-9s %-9s %-9s %3d%%  %s\n", t, u, f, d.total ? (int)((d.total - d.free) * 100 / d.total) : 0,
           !d.saving ? "no (not FAT32 with a COLIBRI folder)" : d.unsaved ? "not yet (in a moment)" : "yes");
    return 0;
}
