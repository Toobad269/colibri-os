/* Virtual Bird -- plugins: read from their JSON files, matched to files and projects,
   their commands filled in, and their error messages read. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <ctype.h>
#include <dirent.h>
#include <sys/stat.h>
#include "vb.h"

Plugin plugins[MAX_PLUGINS];
int plugin_count;

static const char *const do_keys[DO_KINDS] = {"run", "build", "test", "clean"};
static const char *const do_names[DO_KINDS] = {"Run", "Build", "Test", "Clean"};
const char *do_name(int what) { return what >= 0 && what < DO_KINDS ? do_names[what] : ""; }

static void take(char *out, int max, const CJson *o) { snprintf(out, (size_t)max, "%s", c_json_text(o)); }

static void load_one(const char *path, const char *file, int own) {
    char why[120], id[32];
    size_t n;
    int cut = 0, k;
    char *text = c_file_load(path, 64 << 10, &n, &cut);
    CJson *j;
    Plugin *p = 0;
    if (!text) return;
    j = c_json_parse(text, n, why, sizeof(why));
    if (!j) { fprintf(stderr, "virtualbird: plugin %s: %s\n", path, why); free(text); return; }
    snprintf(id, sizeof(id), "%.*s", (int)strcspn(file, "."), file);
    for (int i = 0; i < plugin_count; i++) if (!strcasecmp(plugins[i].id, id)) p = &plugins[i];   /* the person's own replaces ours */
    if (!p && plugin_count < MAX_PLUGINS) p = &plugins[plugin_count++];
    if (p) {
        const CJson *errors = c_json_get(j, "errors");
        memset(p, 0, sizeof(*p));
        snprintf(p->id, sizeof(p->id), "%s", id);
        take(p->name, sizeof(p->name), c_json_get(j, "name"));
        if (!p->name[0]) snprintf(p->name, sizeof(p->name), "%s", id);
        take(p->about, sizeof(p->about), c_json_get(j, "about"));
        take(p->files, sizeof(p->files), c_json_get(j, "files"));
        take(p->project, sizeof(p->project), c_json_get(j, "project"));
        {                                                   /* "needs": one text, or a list of them */
            const CJson *needs = c_json_get(j, "needs");
            if (needs->type == C_JSON_TEXT) take(p->needs[0], sizeof(p->needs[0]), needs);
            else for (k = 0; k < MAX_NEEDS && k < c_json_count(needs); k++) take(p->needs[k], sizeof(p->needs[0]), c_json_at(needs, k));
        }
        for (k = 0; k < DO_KINDS; k++) take(p->how[k], sizeof(p->how[k]), c_json_get(j, do_keys[k]));
        for (k = 0; k < MAX_PATTERNS && k < c_json_count(errors); k++) take(p->errors[k], sizeof(p->errors[k]), c_json_at(errors, k));
        p->own = own;
    }
    c_json_free(j);
    free(text);
}

static void load_folder(const char *folder, int own) {
    DIR *d = opendir(folder);
    struct dirent *e;
    while (d && (e = readdir(d))) {
        char p[320];
        size_t n = strlen(e->d_name);
        if (e->d_name[0] == '.' || n < 6 || strcasecmp(e->d_name + n - 5, ".json")) continue;
        snprintf(p, sizeof(p), "%s/%s", folder, e->d_name);
        load_one(p, e->d_name, own);
    }
    if (d) closedir(d);
}

void plugins_load(void) {
    plugin_count = 0;
    load_folder("/apps/virtualbird/data/plugins", 0);
    load_folder(USER_PLUGINS, 1);
}

/* is word one of the words in list ("py pyw")? */
static int in_words(const char *list, const char *word, size_t n) {
    for (const char *s = list; *s; ) {
        size_t k;
        while (*s == ' ' || *s == ',') s++;
        k = strcspn(s, " ,");
        if (k && k == n && !strncasecmp(s, word, n)) return 1;
        s += k;
    }
    return 0;
}

int plugin_runs(const Plugin *p, const char *path) {
    const char *name = strrchr(path, '/'), *dot;
    name = name ? name + 1 : path;
    dot = strrchr(name, '.');
    return dot && dot[1] && in_words(p->files, dot + 1, strlen(dot + 1));
}

const Plugin *plugin_for_file(const char *path) {
    for (int i = 0; i < plugin_count; i++)                 /* (a project's plugin only counts in its projects) */
        if (!plugins[i].project[0] && plugin_runs(&plugins[i], path)) return &plugins[i];
    return 0;
}

const Plugin *plugin_for_project(const char *folder) {
    if (!folder || !*folder) return 0;
    for (int i = 0; i < plugin_count; i++)
        for (const char *s = plugins[i].project; *s; ) {
            char p[400];
            struct stat st;
            size_t k;
            while (*s == ' ' || *s == ',') s++;
            k = strcspn(s, " ,");
            if (k) {
                snprintf(p, sizeof(p), "%s/%.*s", folder, (int)k, s);
                if (stat(p, &st) == 0) return &plugins[i];
            }
            s += k;
        }
    return 0;
}

/* the file as a class name of Java and its relatives (Kotlin, Scala ...): its path under a source
   folder (src/main/java, src/test/java ... or the project itself), with dots, without the ending:
   /p/src/main/java/org/example/Rechner.java -> org.example.Rechner */
static void class_name(const char *file, const char *folder, char *out, int max) {
    static const char *const roots[] = {"/src/main/java/", "/src/test/java/", "/src/main/kotlin/", "/src/main/scala/", "/src/"};
    const char *s = file;
    size_t n = folder ? strlen(folder) : 0;
    int k = 0;
    if (n && !strncmp(file, folder, n) && file[n] == '/') s = file + n + 1;     /* (the project itself) */
    for (int i = 0; i < 5; i++) {
        const char *r = strstr(file, roots[i]);
        if (r) { s = r + strlen(roots[i]); break; }
    }
    {
        const char *slash = strrchr(s, '/'), *dot = strrchr(slash ? slash : s, '.');
        const char *end = dot ? dot : s + strlen(s);                             /* without .java */
        for (; s < end && k < max - 1; s++) out[k++] = *s == '/' ? '.' : *s;
    }
    out[k] = 0;
}

int plugin_command(const Plugin *p, int what, const char *file, const char *folder, const char *runtime, char *out, int max) {
    char cls[256] = "";
    const char *s = p->how[what], *name = file ? strrchr(file, '/') : 0;
    int n = 0;
    name = name ? name + 1 : file ? file : "";
    if (file) class_name(file, folder, cls, sizeof(cls));
    for (; *s && n < max - 1; s++) {
        const char *put = 0;
        int len = -1, place = 1;
        if (*s == '{') {
            if (!strncmp(s, "{file}", 6)) put = file, s += 5;
            else if (!strncmp(s, "{name}", 6)) put = name, s += 5;
            else if (!strncmp(s, "{stem}", 6)) { put = name; len = (int)(strrchr(name, '.') ? strrchr(name, '.') - name : (long)strlen(name)); s += 5; }
            else if (!strncmp(s, "{folder}", 8)) put = folder, s += 7;
            else if (!strncmp(s, "{runtime}", 9)) put = runtime, s += 8;
            else if (!strncmp(s, "{class}", 7)) put = cls, s += 6;
            else place = 0;                                     /* a { of the command itself */
            if (place) {
                if (!put || !*put) return 0;                    /* it needs a file (or folder) and there is none */
                if (len < 0) len = (int)strlen(put);
                if (n + len >= max) return 0;
                memcpy(out + n, put, (size_t)len);
                n += len;
                continue;
            }
        }
        out[n++] = *s;
    }
    out[n] = 0;
    return n > 0;
}

/* pattern: literal text with {file}, {line}, {col} (and {any}: whatever stands there).
   It may begin anywhere in the line; the first place where the whole pattern fits counts.
   {file} takes as little as it can: up to where the pattern goes on. */
static int match_at(const char *pt, const char *s, char *file, int max, int *ln, int *col) {
    while (*pt) {
        if (*pt == '{') {
            int is_file = !strncmp(pt, "{file}", 6), is_any = !strncmp(pt, "{any}", 5);
            int is_line = !strncmp(pt, "{line}", 6), is_col = !strncmp(pt, "{col}", 5);
            if (is_file || is_any) {
                const char *next = pt + (is_file ? 6 : 5);
                for (const char *e = s + 1; *e; e++) {       /* the shortest piece after which the rest fits */
                    if (*next && *e != *next) continue;
                    if (match_at(next, e, file, max, ln, col)) {
                        if (is_file) {
                            int n = (int)(e - s) < max - 1 ? (int)(e - s) : max - 1;
                            memcpy(file, s, (size_t)n);
                            file[n] = 0;
                        }
                        return 1;
                    }
                }
                if (!*next && *s) {                           /* at the end of the pattern: the rest of the line */
                    if (is_file) snprintf(file, (size_t)max, "%s", s);
                    return 1;
                }
                return 0;
            }
            if (is_line || is_col) {
                int v = 0;
                if (!isdigit((unsigned char)*s)) return 0;
                while (isdigit((unsigned char)*s)) v = v * 10 + (*s++ - '0');
                if (is_line) *ln = v; else *col = v;
                pt += is_line ? 6 : 5;
                continue;
            }
        }
        if (*s != *pt) return 0;
        s++, pt++;
    }
    return 1;
}

int pattern_match(const char *pattern, const char *line, char *file, int max, int *ln, int *col) {
    if (!pattern || !*pattern) return 0;
    for (const char *s = line; *s; s++) {
        *ln = 0;
        *col = 0;
        file[0] = 0;
        if (s > line && !strncmp(pattern, "{file}", 6) && s[-1] != ' ' && s[-1] != '\t' && s[-1] != '"' && s[-1] != '\'' && s[-1] != '(')
            continue;                                         /* a file begins after a space, a quote ... */
        if (match_at(pattern, s, file, max, ln, col) && file[0] && *ln > 0) return 1;
    }
    return 0;
}
