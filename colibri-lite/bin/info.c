/* info [COMMAND] -- what a command does, and how to use it
     info           every command, one line each
     info ping      everything about ping
   The texts come with the system (/system/core/commands.txt, made when Colibri is built
   from the comment at the top of each command's source). */
#include "common.h"

#define FILE_PATH "/system/core/commands.txt"

static char *text;

static int load(void) {
    FILE *f = fopen(FILE_PATH, "r");
    long n = 0, cap = 1 << 16;
    int c;
    if (!f) return 0;
    text = malloc(cap + 1);
    while (text && (c = fgetc(f)) != EOF) {
        if (n == cap) { cap *= 2; text = realloc(text, cap + 1); if (!text) break; }
        text[n++] = (char)c;
    }
    fclose(f);
    if (!text) return 0;
    text[n] = 0;
    return 1;
}

/* the entry "@name": where its text starts, or 0 */
static const char *find(const char *name) {
    size_t l = strlen(name);
    for (const char *p = text; p && *p; ) {
        if (p[0] == '@' && !strncmp(p + 1, name, l) && p[1 + l] == '\n') return p + 2 + l;
        p = strchr(p, '\n');
        if (p) p++;
    }
    return 0;
}

int main(int argc, char **argv) {
    cmd_start(argc, argv);
    if (!load()) { fail("the command texts are missing (" FILE_PATH ")"); return 1; }
    if (argc < 2) {                                     /* the list: name and what it does */
        for (const char *p = text; *p; ) {
            const char *end = strchr(p, '\n');
            if (!end) break;
            if (p[0] == '@') {
                const char *t = end + 1, *te = strchr(t, '\n'), *dash;
                int nl = (int)(end - p - 1);
                if (!te) te = t + strlen(t);
                dash = t;
                while (dash + 3 < te && strncmp(dash, " -- ", 4)) dash++;
                if (dash + 3 < te) printf("  %-12.*s %.*s\n", nl, p + 1, (int)(te - dash - 4), dash + 4);
                else printf("  %-12.*s %.*s\n", nl, p + 1, (int)(te - t), t);
            }
            p = end + 1;
        }
        printf("More about one: info NAME   (e.g. info ping)\n");
        return 0;
    }
    for (int i = 1; i < argc; i++) {
        const char *t = find(argv[i]);
        if (!t) { fail("no command \"%s\" (info alone lists them all)", argv[i]); return 1; }
        if (i > 1) printf("\n");
        for (const char *p = t; *p && *p != '@'; ) {
            const char *e = strchr(p, '\n');
            if (!e) { printf("%s\n", p); break; }
            if (p[0] == ' ' && p[1] == '@') p++;        /* a line that began with @ in the source */
            printf("%.*s\n", (int)(e - p), p);
            p = e + 1;
        }
    }
    return 0;
}
