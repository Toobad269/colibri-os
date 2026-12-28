/* Saving when something is in the way, and the clock: names that cannot be saved are refused; a time zone counts at
   once; files moved and deleted while the stick is away are moved and deleted when it is back; a move that never
   works leaves the file readable at its old place.
   It needs a stick that can be written, with more on it than is read at the start, and somebody who pulls the stick
   out at "saving_test: PULL OUT" and plugs it in again at "saving_test: PLUG IN" (QEMU: device_del, device_add):
     /documents/zz1.bin, zz2.bin, zz3.bin    big files, "zz1 " "zz2 " ... again and again, still only on the stick
     /documents/broken                       a folder; while the stick is out, its first cluster becomes nonsense */
#include <stdio.h>
#include <string.h>
#include <errno.h>
#include <fcntl.h>
#include <time.h>
#include <unistd.h>
#include <sys/stat.h>
#include <colibri.h>

static int bad;
static void must(const char *what, int ok) {
    printf("%s  %s\n", ok ? "ok    " : "FAILED", what);
    if (!ok) bad++;
}
static int there(const char *p) { struct stat s; return stat(p, &s) == 0; }
/* is it there, and does it hold what it should, at its start, in the middle and at its end? */
static int holds(const char *p, const char *four) {
    struct stat s;
    char b[4];
    int fd, ok = stat(p, &s) == 0 && s.st_size >= 1 << 20;
    if (!ok || (fd = open(p, O_RDONLY)) < 0) return 0;
    for (int i = 0; i < 3 && ok; i++) {
        long at = i == 0 ? 0 : i == 1 ? (long)(s.st_size / 2) & ~3l : (long)s.st_size - 4;
        ok = lseek(fd, at, SEEK_SET) == at && read(fd, b, 4) == 4 && !memcmp(b, four, 4);
    }
    close(fd);
    return ok;
}

int main(void) {
    time_t before, after;
    int fd;
    /* names */
    errno = 0;
    fd = open("/documents/bad\xff" "name", O_WRONLY | O_CREAT, 0644);
    must("a name that is not UTF-8 is refused (EILSEQ)", fd < 0 && errno == 84);
    if (fd >= 0) close(fd);
    must("... as a folder", mkdir("/documents/bad\xc3", 0755) < 0);
    fd = open("/documents/gr\xc3\xbc\xc3\x9f" "e \xf0\x9f\x90\xa6.txt", O_WRONLY | O_CREAT, 0644);
    must("umlauts and a bird are fine", fd >= 0 && write(fd, "hi", 2) == 2);
    if (fd >= 0) close(fd);
    must("... but not renamed to a bad one", rename("/documents/gr\xc3\xbc\xc3\x9f" "e \xf0\x9f\x90\xa6.txt", "/documents/x\xfe") < 0);
    must("... and it is still there", there("/documents/gr\xc3\xbc\xc3\x9f" "e \xf0\x9f\x90\xa6.txt"));
    /* the clock (the stick's settings: the PC clock shows UTC, no zone) */
    before = time(0);
    c_pref_set_int("system.tz_minutes", C_PREF_INT, 600);
    after = time(0);
    must("a new time zone counts at once", after - before >= 35998 && after - before <= 36003);
    c_pref_set_int("system.tz_minutes", C_PREF_INT, 0);
    after = time(0);
    must("... and back", after - before >= -2 && after - before <= 5);
    sleep(5);                                               /* (what was made above is saved) */
    /* the stick is away */
    printf("saving_test: PULL OUT\n");
    sleep(3);
    must("moved while the stick is away", rename("/documents/zz1.bin", "/documents/moved.bin") == 0);
    must("deleted while the stick is away", unlink("/documents/zz3.bin") == 0);
    sleep(20);                                              /* (longer than five tries to save) */
    printf("saving_test: PLUG IN\n");
    sleep(8);
    must("the moved file can be read", holds("/documents/moved.bin", "zz1 "));
    must("the deleted one is gone", !there("/documents/zz3.bin"));
    /* a move that never works */
    must("moved into a broken folder", rename("/documents/zz2.bin", "/documents/broken/zz2.bin") == 0);
    sleep(20);
    must("the file is back at its old place", there("/documents/zz2.bin") && !there("/documents/broken/zz2.bin"));
    must("... and can be read", holds("/documents/zz2.bin", "zz2 "));
    sleep(4);
    printf("saving_test: %d FAILED -- done\n", bad);
    return bad != 0;
}
