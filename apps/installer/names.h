/* May a package have the name (id) it asks for? The id is the folder a package goes to, and everything an app
   has hangs on it: its settings, its place in the dock, what it opens. So whoever gets an id becomes that app.

   - The name has to be a plain one (a-z 0-9 - _): "." would be the folder of all apps.
   - Names of the system's own programs (/system/core) and settings are never a package's.
   - Without Colibri's signature a package cannot take a name of Colibri's own apps and runtimes, whether they
     are installed now or not, and it cannot give itself out as another version of such a runtime ("java-99").
   - Without it a package also replaces only what came without it as well. The Installer notes where a package
     came from; no note (it came with Colibri, or an older Installer put it in) counts as "not from there".

   Only decisions here, no files and no windows: tests/host/names_test.c tries them all. */
#pragma once
#include <stdio.h>
#include <string.h>

enum { NAME_FINE, NAME_BAD, NAME_OURS, NAME_TAKEN };
#define ORIGIN_COLIBRI "colibri"            /* the note: signed by Colibri ... */
#define ORIGIN_UNSIGNED "unsigned"          /* ... or by nobody */

typedef struct {
    const char *id;
    const char *family;         /* a runtime: its kind, as the package says it ("" = from its id) */
    const char *origin;         /* the note about what is installed there ("" = none) */
    int runtime, is_signed;
    int core;                   /* the system has a program of this name */
    int installed;              /* something is there already */
    const char *our_apps, *our_runtimes;        /* "|calculator|files|" (own_names.h, made by build.py) */
} PackageName;

static int name_plain(const char *s) {
    if (!((*s >= 'a' && *s <= 'z') || (*s >= '0' && *s <= '9'))) return 0;
    for (; *s; s++)
        if (!((*s >= 'a' && *s <= 'z') || (*s >= '0' && *s <= '9') || *s == '-' || *s == '_')) return 0;
    return 1;
}

static int name_listed(const char *list, const char *name) {
    size_t n = strlen(name);
    for (const char *p = list; n && (p = strstr(p, name)); p++)
        if (p > list && p[-1] == '|' && p[n] == '|') return 1;
    return 0;
}

/* "java-21" -> "java", like c_runtime_family without a file "family" */
static void name_family(const char *id, char *out, int max) {
    int n, i;
    snprintf(out, (size_t)max, "%s", id);
    n = i = (int)strlen(out);
    while (i > 0 && out[i - 1] >= '0' && out[i - 1] <= '9') i--;
    if (i > 1 && i < n && out[i - 1] == '-') out[i - 1] = 0;
}

static int name_check(const PackageName *p) {
    if (!name_plain(p->id)) return NAME_BAD;
    if (!p->runtime && (p->core || name_listed("|system|now|sound|", p->id))) return NAME_OURS;
    if (p->is_signed) return NAME_FINE;
    if (name_listed(p->runtime ? p->our_runtimes : p->our_apps, p->id)) return NAME_OURS;
    if (p->runtime) {
        char family[64];
        name_family(p->id, family, sizeof(family));
        if (name_listed(p->our_runtimes, family) || name_listed(p->our_runtimes, p->family)) return NAME_OURS;
    }
    if (p->installed && strcmp(p->origin, ORIGIN_UNSIGNED)) return NAME_TAKEN;
    return NAME_FINE;
}
