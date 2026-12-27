/* mvn for Colibri: the program "mvn" in the runtime "maven". Maven's own bin/mvn is a script for bash,
   which Colibri does not have; it only finds Java and Maven's starter and starts it. This does the same:
       java -classpath <maven>/boot/plexus-classworlds-*.jar -Dclassworlds.conf=<maven>/bin/m2.conf
            -Dmaven.home=<maven> -Dmaven.multiModuleProjectDirectory=<the folder> \
            org.codehaus.plexus.classworlds.launcher.Launcher <the arguments>
   Java: JAVA_HOME when it is set, else the newest runtime of the family "jdk" in /system/runtimes (Maven
   needs the compiler, a runtime "java" has none). MAVEN_OPTS go before the class, as in Maven's script.
   Built by tools/prepare_maven.py with clang + ld.lld against Linux Base's glibc (no headers: what is
   needed is declared here); no C library start files needed (_start below does their job). */
typedef unsigned long size_t;
typedef struct { unsigned long ino; long off; unsigned short reclen; unsigned char type; char name[256]; } Dirent;   /* glibc's */
int __libc_start_main(int (*main)(int, char **, char **), int argc, char **argv, void (*init)(void),
                      void (*fini)(void), void (*rtld_fini)(void), void *stack_end);
int snprintf(char *s, size_t n, const char *f, ...);
int dprintf(int fd, const char *f, ...);
int execv(const char *path, char *const argv[]);
char *getenv(const char *name);
char *getcwd(char *buf, size_t n);
long readlink(const char *path, char *buf, size_t n);
void *opendir(const char *name);
Dirent *readdir(void *d);
int closedir(void *d);
int open(const char *path, int flags, ...);
long read(int fd, void *buf, size_t n);
int close(int fd);
int access(const char *path, int mode);
void *malloc(size_t n);
size_t strlen(const char *s);
int strncmp(const char *a, const char *b, size_t n);
char *strrchr(const char *s, int c);

#define RUNTIMES "/system/runtimes"

static int read_line(const char *path, char *out, int max) {     /* the first line of a small file */
    int fd = open(path, 0), n, i;
    if (fd < 0) return -1;
    n = (int)read(fd, out, (size_t)max - 1);
    close(fd);
    if (n < 0) return -1;
    for (i = 0; i < n && out[i] != '\n' && out[i] != '\r'; i++) ;
    out[i] = 0;
    return i;
}

static int newer(const char *a, const char *b) {                 /* "21.0.13-1" newer than "17.0.21-2"? number by number */
    while (*a || *b) {
        long x = 0, y = 0;
        while (*a >= '0' && *a <= '9') x = x * 10 + (*a++ - '0');
        while (*b >= '0' && *b <= '9') y = y * 10 + (*b++ - '0');
        if (x != y) return x > y;
        if (*a) a++;
        if (*b) b++;
    }
    return 0;
}

/* the java of the newest JDK -> 0 = none */
static int find_java(char *java, int max) {
    char best[64] = "", t[64], p[400];
    const char *home = getenv("JAVA_HOME");
    void *d;
    Dirent *e;
    if (home && *home) {
        snprintf(java, (size_t)max, "%s/bin/java", home);
        if (access(java, 1) == 0) return 1;
    }
    if (!(d = opendir(RUNTIMES))) return 0;
    java[0] = 0;
    while ((e = readdir(d))) {
        if (e->name[0] == '.') continue;
        snprintf(p, sizeof(p), RUNTIMES "/%s/family", e->name);
        if (read_line(p, t, sizeof(t)) != 3 || strncmp(t, "jdk", 3)) continue;
        snprintf(p, sizeof(p), RUNTIMES "/%s/version", e->name);
        if (read_line(p, t, sizeof(t)) < 0) t[0] = 0;
        snprintf(p, sizeof(p), RUNTIMES "/%s/bin/java", e->name);
        if (access(p, 1) != 0) continue;
        if (!java[0] || newer(t, best)) { snprintf(java, (size_t)max, "%s", p); snprintf(best, sizeof(best), "%s", t); }
    }
    closedir(d);
    return java[0] != 0;
}

/* Maven's starter, boot/plexus-classworlds-<version>.jar */
static int find_starter(const char *maven, char *jar, int max) {
    char p[400];
    void *d;
    Dirent *e;
    snprintf(p, sizeof(p), "%s/boot", maven);
    if (!(d = opendir(p))) return 0;
    jar[0] = 0;
    while ((e = readdir(d))) {
        size_t n = strlen(e->name);
        if (!strncmp(e->name, "plexus-classworlds-", 19) && n > 4 && !strncmp(e->name + n - 4, ".jar", 4))
            snprintf(jar, (size_t)max, "%s/%s", p, e->name);
    }
    closedir(d);
    return jar[0] != 0;
}

/* MAVEN_OPTS, cut at spaces (no quotes in it, as with Maven's script) */
static int add_opts(char **args, int n, int most) {
    static char opts[2048];
    const char *o = getenv("MAVEN_OPTS");
    char *s;
    if (!o || !*o) return n;
    snprintf(opts, sizeof(opts), "%s", o);
    for (s = opts; *s && n < most; ) {
        while (*s == ' ') *s++ = 0;
        if (!*s) break;
        args[n++] = s;
        while (*s && *s != ' ') s++;
    }
    return n;
}

__attribute__((used)) static int mvn_main(int argc, char **argv, char **envp) {
    static char maven[400], java[400], jar[600], conf[500], home[500], here[500], top[600];
    char **args;
    int n = 0;
    long k;
    (void)envp;
    k = readlink("/proc/self/exe", maven, sizeof(maven) - 1);     /* <maven>/bin/mvn */
    if (k > 0) {
        maven[k] = 0;
        for (int up = 0; up < 2 && strrchr(maven, '/'); up++) *strrchr(maven, '/') = 0;
    } else snprintf(maven, sizeof(maven), RUNTIMES "/maven");
    if (!find_java(java, sizeof(java))) {
        dprintf(2, "mvn: Maven needs a Java Development Kit (the runtime \"jdk\", with javac).\n");
        return 1;
    }
    if (!find_starter(maven, jar, sizeof(jar))) { dprintf(2, "mvn: %s/boot/plexus-classworlds-*.jar is missing\n", maven); return 1; }
    snprintf(conf, sizeof(conf), "-Dclassworlds.conf=%s/bin/m2.conf", maven);
    snprintf(home, sizeof(home), "-Dmaven.home=%s", maven);
    if (!getcwd(here, sizeof(here))) snprintf(here, sizeof(here), "/documents");
    snprintf(top, sizeof(top), "-Dmaven.multiModuleProjectDirectory=%s", here);
    if (!(args = malloc(sizeof(char *) * (size_t)(argc + 80)))) return 1;
    args[n++] = java;
    n = add_opts(args, n, 70);
    args[n++] = "-classpath";
    args[n++] = jar;
    args[n++] = conf;
    args[n++] = home;
    args[n++] = top;
    args[n++] = "org.codehaus.plexus.classworlds.launcher.Launcher";
    for (int i = 1; i < argc; i++) args[n++] = argv[i];
    args[n] = 0;
    execv(java, args);
    dprintf(2, "mvn: could not start %s\n", java);
    return 1;
}

/* The first instruction: the stack holds argc, then argv; rdx: what the loader wants run at exit */
__attribute__((naked, noreturn)) void _start(void) {
    __asm__ volatile(
        "xor %%ebp, %%ebp\n"
        "mov %%rdx, %%r9\n"              /* rtld_fini */
        "mov (%%rsp), %%esi\n"           /* argc */
        "lea 8(%%rsp), %%rdx\n"          /* argv */
        "and $-16, %%rsp\n"
        "push %%rax\n"                   /* (keeps the stack 16-aligned) */
        "push %%rsp\n"                   /* stack_end (the 7th argument) */
        "xor %%ecx, %%ecx\n"             /* init */
        "xor %%r8d, %%r8d\n"             /* fini */
        "lea mvn_main(%%rip), %%rdi\n"
        "call *__libc_start_main@GOTPCREL(%%rip)\n"
        "hlt\n" ::: "memory");
}
