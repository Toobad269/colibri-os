/* Test: what a program may not reach although it names the address or the file itself -- the kernel's memory and
   the system's files. Every try has to be refused (or do nothing), and the same calls used properly still work.
   Not part of the system: tests/build_tests.py builds it, run it on a test PC. Writes one line per check to the
   system log and "borders: all fine" at the end. It changes nothing but /documents/borders-*. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <colibri.h>

typedef unsigned long u64;
static long sc6(long nr, long a, long b, long c, long d, long e, long f) {
    long r;
    register long r10 __asm__("r10") = d;
    register long r8 __asm__("r8") = e;
    register long r9 __asm__("r9") = f;
    __asm__ volatile("syscall" : "=a"(r) : "a"(nr), "D"(a), "S"(b), "d"(c), "r"(r10), "r"(r8), "r"(r9) : "rcx", "r11", "memory");
    return r;
}
#define SC(n, a, b, c) sc6(n, (long)(a), (long)(b), (long)(c), 0, 0, 0)
enum { MMAP = 9, MUNMAP = 11, SIGACTION = 13, SENDMSG = 46, RECVMSG = 47, SOCKETPAIR = 53, CLONE = 56, KILL = 62, ALTSTACK = 131,
       PRCTL = 158, FUTEX = 202, IOCTL = 16, FCNTL = 72, LSEEK = 8, WRITE = 1, GETDENTS = 217, PIPE = 22, EXIT_GROUP = 231 };
#define NOWHERE 0x8000000000000000ul            /* no address at all (the processor faults on it) */
#define LOW 0x1000ul                            /* the kernel's part of the memory */
#define SYSTEM_FILE "/system/fonts/Inter-Regular.ttf"

static int fails;
static void check(const char *what, int ok) { printf("borders: %s  %s\n", ok ? "ok  " : "FAIL", what); if (!ok) fails++; }

static unsigned sum_of(const char *path) {      /* the file as read() gives it now */
    static unsigned char b[65536];
    unsigned s = 5381;
    long n;
    int fd = open(path, O_RDONLY);
    if (fd < 0) return 0;
    while ((n = read(fd, b, sizeof(b))) > 0) for (long i = 0; i < n; i++) s = s * 33 + b[i];
    close(fd);
    return s;
}

/* --- files */
static void test_files(void) {
    unsigned before = sum_of(SYSTEM_FILE);
    int fd = open(SYSTEM_FILE, O_RDONLY);
    long p = sc6(MMAP, 0, 16384, 3, 1, fd, 0);                      /* shared, to write */
    check("a system file opened for reading cannot be mapped to write into it", p == -13);
    p = sc6(MMAP, 0, 16384, 1, 1, fd, 0);
    check("... mapped to read it can", p > 0 && !memcmp((void *)p, "\0\1\0\0", 4));
    p = sc6(MMAP, 0, 16384, 3, 2, fd, 0);                           /* private: a copy of its own */
    check("a private mapping can be written", p > 0 && (*(volatile char *)p = 77) == 77);
    check("... and the file stays as it was", before && sum_of(SYSTEM_FILE) == before);
    close(fd);
    fd = open("/documents/borders-own.bin", O_RDWR | O_CREAT | O_TRUNC, 0644);
    { static char z[8192]; write(fd, z, sizeof(z)); }
    p = sc6(MMAP, 0, 8192, 3, 1, fd, 0);
    check("an own file, opened to write, can be mapped shared", p > 0);
    if (p > 0) {
        char c = 0;
        *(volatile char *)(p + 5000) = 42;
        lseek(fd, 5000, SEEK_SET);
        read(fd, &c, 1);
        check("... and what is written there is in the file", c == 42);
    }
    close(fd);
    unlink("/documents/borders-own.bin");
}

/* --- the kernel writes for the program: signals, a new process's number */
static volatile int handled;
static void handler(int sig) { handled = sig; }
__asm__(".globl borders_restorer\nborders_restorer: mov $15, %eax\n syscall\n");
extern char borders_restorer[];
typedef struct { u64 handler, flags, restorer, mask; } Action;

static void test_kernel_writes(void) {
    unsigned before = sum_of(SYSTEM_FILE);
    int fd = open(SYSTEM_FILE, O_RDONLY), status = 0;
    long p = sc6(MMAP, 0, 65536, 3, 2, fd, 0), ro = sc6(MMAP, 0, 65536, 1, 2, fd, 0), pid;
    struct { u64 sp; int flags, pad; u64 size; } st = {(u64)p, 0, 0, 65536};
    Action a = {(u64)handler, 0x08000000 | 0x04000000, (u64)borders_restorer, 0};
    SC(ALTSTACK, &st, 0, 0);
    sc6(SIGACTION, 10, (long)&a, 0, 8, 0, 0);
    SC(KILL, getpid(), 10, 0);
    check("a signal with its stack in a mapped file: the handler ran", handled == 10);
    check("... and the file stays as it was", sum_of(SYSTEM_FILE) == before);
    st.flags = 2;
    SC(ALTSTACK, &st, 0, 0);
    pid = sc6(CLONE, 0x01000000 | 17, 0, 0, ro + 64, 0, 0);         /* fork, "write the child's number here" */
    if (!pid) SC(EXIT_GROUP, 7, 0, 0);
    waitpid((int)pid, &status, 0);
    check("fork writes no number into a file it only reads", pid > 0 && sum_of(SYSTEM_FILE) == before);
    pid = sc6(CLONE, 0x01000000 | 17, 0, 0, LOW, 0, 0);
    if (!pid) SC(EXIT_GROUP, 7, 0, 0);
    waitpid((int)pid, &status, 0);
    check("... nor into the kernel's memory", pid > 0);
    {
        static volatile int number;
        pid = sc6(CLONE, 0x01000000 | 17, 0, 0, (long)&number, 0, 0);
        if (!pid) SC(EXIT_GROUP, number > 0 ? 9 : 1, 0, 0);
        waitpid((int)pid, &status, 0);
        check("... but into the child's own it does", pid > 0 && (status >> 8 & 0xFF) == 9 && !number);
    }
    close(fd);
}

/* --- addresses that are none */
static void test_addresses(void) {
    static int word = 5;
    int status = 0;
    long pid;
    check("futex requeue on the kernel's memory", sc6(FUTEX, LOW, 4, 1, 1, (long)&word, 0) == -14);
    check("futex requeue on a crooked address", sc6(FUTEX, (long)&word + 1, 4, 1, 1, (long)&word, 5) == -22);
    check("futex requeue, used properly", sc6(FUTEX, (long)&word, 4, 1, 1, (long)&word, 5) == 0);
    check("... when the number changed", sc6(FUTEX, (long)&word, 4, 1, 1, (long)&word, 6) == -11);
    check("the thread register to no address", SC(PRCTL, 0x1002, NOWHERE, 0) == -1);
    pid = sc6(CLONE, 17, 0, 0, 0, 0, 0);
    if (!pid) {                                                     /* a handler at no address: only this program ends */
        Action a = {NOWHERE, 0x04000000, (u64)borders_restorer, 0};
        sc6(SIGACTION, 10, (long)&a, 0, 8, 0, 0);
        SC(KILL, getpid(), 10, 0);
        SC(EXIT_GROUP, 3, 0, 0);
    }
    waitpid((int)pid, &status, 0);
    check("a signal handler at no address ends only its program", pid > 0 && (status >> 8 & 0xFF) != 3);
}

/* --- messages in pieces */
static void test_messages(void) {
    int s[2] = {-1, -1}, fd = open(SYSTEM_FILE, O_RDONLY), got = -1;
    char a[8] = "", b[8] = "";
    struct { u64 at, n; } out[2] = {{(u64) "abc", 3}, {(u64) "defg", 4}}, in[2] = {{(u64)a, 3}, {(u64)b, 4}}, bad[2] = {{(u64)a, 3}, {LOW, 64}};
    struct { u64 len; int level, type; int fd, pad; } extra = {20, 1, 1, fd, 0}, back;
    u64 m[7] = {0, 0, (u64)out, 2, (u64)&extra, sizeof(extra), 0};
    sc6(SOCKETPAIR, 1, 1, 0, (long)s, 0, 0);
    check("sendmsg: two pieces and a file", SC(SENDMSG, s[0], m, 0) == 7);
    memset(&back, 0, sizeof(back));
    u64 r[7] = {0, 0, (u64)in, 2, (u64)&back, sizeof(back), 0};
    check("recvmsg: both pieces", SC(RECVMSG, s[1], r, 0) == 7 && !strcmp(a, "abc") && !strcmp(b, "defg"));
    got = back.fd;
    check("... and the file came along", r[5] == 24 && back.type == 1 && got > 2 && read(got, a, 4) == 4);
    extra.len = ~0ul - 8;                                           /* a length that runs over */
    check("sendmsg: a crooked length does no harm", SC(SENDMSG, s[0], m, 0) == 7);
    m[4] = m[5] = 0;
    m[2] = (u64)bad;
    check("sendmsg from the kernel's memory", SC(SENDMSG, s[0], m, 0) == -14);
    r[2] = (u64)bad;
    check("recvmsg into the kernel's memory", SC(RECVMSG, s[1], r, 0) == -14);
    close(s[0]); close(s[1]); close(got); close(fd);
}

/* --- open files: numbers and places that are none */
static void test_open_files(void) {
    static char room[4096];
    int p[2] = {-1, -1}, fd, snd;
    long to;
    SC(PIPE, p, 0, 0);
    check("a pipe is no folder to list", SC(GETDENTS, p[0], room, sizeof(room)) == -20);
    check("a copy of an open file below 0", SC(FCNTL, p[0], 0, -100) == -22);
    check("... beyond the end", SC(FCNTL, p[0], 0, 1 << 30) == -22);
    to = SC(FCNTL, p[0], 0, 20);
    check("... at 20 or above", to >= 20);
    close((int)to); close(p[0]); close(p[1]);
    fd = open("/documents/borders-own.bin", O_RDWR | O_CREAT | O_TRUNC, 0644);
    write(fd, "abc", 3);
    check("a place before the file's start", SC(LSEEK, fd, -5, 0) == -22);
    check("writing at the end of all numbers", SC(LSEEK, fd, 0x7FFFFFFFFFFFFFF0l, 0) > 0 && SC(WRITE, fd, room, 64) < 0);
    check("... the file still as it was", SC(LSEEK, fd, 0, 2) == 3);
    check("writing further on fills with zeros", SC(LSEEK, fd, 100, 0) == 100 && SC(WRITE, fd, "x", 1) == 1 && SC(LSEEK, fd, 0, 2) == 101);
    close(fd);
    unlink("/documents/borders-own.bin");
    snd = -1;
    for (int k = 0; k < 30 && snd < 0; k++) { snd = open("/dev/snd/controlC0", O_RDWR); if (snd < 0) usleep(100000); }   /* (the card comes a moment after the start) */
    if (snd < 0) { printf("borders: --    no sound here: its requests are not tried\n"); return; }
    check("sound card: its version", SC(IOCTL, snd, 0x80045500, room) == 0 && *(int *)room == 0x00020009);
    check("... into the kernel's memory", SC(IOCTL, snd, 0x80045500, LOW) == -14);
    check("... saying it needs no room", SC(IOCTL, snd, 0x5500, LOW) == -14);
    check("... or less than it does", SC(IOCTL, snd, 0x80045501, 0x800000000000ul - 8) == -14);
    close(snd);
    snd = open("/dev/snd/pcmC0D0p", O_RDWR);
    check("sound output: its version", snd >= 0 && SC(IOCTL, snd, 0x80044100, room) == 0);
    check("... into the kernel's memory, saying it needs no room", SC(IOCTL, snd, 0x4100, LOW) == -14);
    check("... its numbers there too", SC(IOCTL, snd, 0x4110, LOW) == -14 && SC(IOCTL, snd, 0x4120, LOW) == -14 && SC(IOCTL, snd, 0x4123, LOW) == -14);
    close(snd);
}

/* --- program files somebody bent */
#define COPY "/documents/borders-copy.app"
typedef struct { unsigned type, flags; u64 offset, virt, phys, file_size, mem_size, align; } Part;
static int start_copy(const unsigned char *d, long n) {             /* its exit code; -1 = it did not start */
    CSpawn s;
    const char *argv[2] = {COPY, "child"};
    int pid, status = 0, fd = open(COPY, O_WRONLY | O_CREAT | O_TRUNC, 0755);
    if (fd < 0 || write(fd, d, (size_t)n) != n) return -2;
    close(fd);
    memset(&s, 0, sizeof(s));
    s.path = COPY; s.argv = argv; s.argc = 2; s.fd_in = s.fd_out = s.fd_err = -1;
    pid = c_spawn_ex(&s);
    if (pid <= 0) return -1;
    waitpid(pid, &status, 0);
    return status >> 8 & 0xFF;
}
static void test_programs(const char *self) {
    struct stat st;
    unsigned char *d, *w;
    int fd = open(self, O_RDONLY), load = -1, dyn = -1;
    long n = !fstat(fd, &st) ? (long)st.st_size : 0, got = 0, k;
    Part *p;
    u64 rela = 0, at = 0, first = 0;
    d = malloc((size_t)n); w = malloc((size_t)n);
    while (got < n && (k = read(fd, d + got, (size_t)(n - got))) > 0) got += k;
    close(fd);
    check("its own program file read", n > 0 && got == n);
    if (n <= 0 || got != n) return;
#define AGAIN (memcpy(w, d, (size_t)n), p = (Part *)(w + *(u64 *)(w + 32)))
    AGAIN;
    for (int i = 0; i < *(unsigned short *)(w + 56); i++) { if (p[i].type == 1 && load < 0) load = i; if (p[i].type == 2) dyn = i; }
    check("a copy of it runs", start_copy(w, n) == 5);
    AGAIN; *(u64 *)(w + 24) = 0x10000000000ul;
    check("one that starts outside itself", start_copy(w, n) == -1);
    AGAIN; *(u64 *)(w + 32) = ~0ul - 63;
    check("one whose list of parts lies before the file", start_copy(w, n) == -1);
    AGAIN; p[load].offset = ~0ul - 4095; p[load].file_size = p[load].mem_size = 8192;
    check("one with a part from before the file", start_copy(w, n) == -1);
    AGAIN; p[load].virt = ~0ul << 46;
    check("one with a part outside a program's memory", start_copy(w, n) == -1);
    if (dyn >= 0) {
        AGAIN;
        for (u64 *t = (u64 *)(w + p[dyn].offset); t[0]; t += 2) if (t[0] == 7) rela = t[1];
        for (int i = 0; i < *(unsigned short *)(w + 56); i++)
            if (p[i].type == 1 && rela >= p[i].virt && rela < p[i].virt + p[i].file_size) at = p[i].offset + rela - p[i].virt;
        for (u64 a = at; at && !first && a + 24 <= (u64)n; a += 24) if (*(unsigned *)(w + a + 8) == 8) first = a;
        check("its address table found", first != 0);
        if (first) {
            *(u64 *)(w + first) = 0x20000000ul;
            check("one that fixes up an address outside itself", start_copy(w, n) == -1);
            AGAIN;
            for (u64 *t = (u64 *)(w + p[dyn].offset); t[0]; t += 2) if (t[0] == 9) t[1] = 1ul << 63;
            check("one whose address table never ends", start_copy(w, n) == -1);
        }
    }
    unlink(COPY);
    free(d); free(w);
}

int main(int argc, char **argv) {
    if (argc > 1 && !strcmp(argv[1], "child")) return 5;
    test_files();
    test_kernel_writes();
    test_addresses();
    test_messages();
    test_open_files();
    test_programs(argv[0]);
    if (fails) printf("borders: %d FAILED\n", fails); else printf("borders: all fine\n");
    return fails != 0;
}
