/* May a package have the name it asks for (apps/installer/names.h)? A package nobody signed never becomes one of
   Colibri's apps or runtimes, nor another app that is installed; one's own unsigned app can still be updated.
   clang -I tests/host tests/host/names_test.c && /tmp/names */
#include "check.h"
#include "../../apps/installer/names.h"

#define APPS "|calculator|files|onyx|terminal|"
#define RUNTIMES "|java|java-21|java-8|linux|python|"

static int app(const char *id, int is_signed, int installed, const char *origin) {
    PackageName n = {.id = id, .family = "", .origin = origin, .is_signed = is_signed, .installed = installed,
                     .our_apps = APPS, .our_runtimes = RUNTIMES};
    return name_check(&n);
}
static int core(const char *id, int is_signed) {
    PackageName n = {.id = id, .family = "", .origin = "", .is_signed = is_signed, .core = 1, .our_apps = APPS, .our_runtimes = RUNTIMES};
    return name_check(&n);
}
static int runtime(const char *id, const char *family, int is_signed, int installed, const char *origin) {
    PackageName n = {.id = id, .family = family, .origin = origin, .runtime = 1, .is_signed = is_signed, .installed = installed,
                     .our_apps = APPS, .our_runtimes = RUNTIMES};
    return name_check(&n);
}

int main(void) {
    static const char *const bad[] = {"", ".", "..", ".hidden", "a.b", "calculator.", "a/b", "/apps", "~x", "Calculator", "a b", "-x", "a|b", "\xC3\xA4"};
    char f[64];
    CHECKS_START();
    for (int i = 0; i < (int)(sizeof(bad) / sizeof(*bad)); i++) {
        must_int(bad[i], app(bad[i], 0, 0, ""), NAME_BAD);
        must_int(bad[i], app(bad[i], 1, 0, ""), NAME_BAD);         /* signed or not */
    }
    /* Colibri's own apps: installed, removed before, or with a note that is wrong */
    must_int("unsigned as the installed calculator", app("calculator", 0, 1, ""), NAME_OURS);
    must_int("unsigned as a calculator that was removed", app("calculator", 0, 0, ""), NAME_OURS);
    must_int("unsigned as calculator, note says unsigned", app("calculator", 0, 1, ORIGIN_UNSIGNED), NAME_OURS);
    must_int("signed: the calculator's update", app("calculator", 1, 1, ""), NAME_FINE);
    must_int("signed: new", app("onyx", 1, 0, ""), NAME_FINE);
    must_int("only part of a name is another name", app("calc", 0, 0, ""), NAME_FINE);
    must_int("a longer name is another name", app("calculator2", 0, 0, ""), NAME_FINE);
    /* the system's own programs and settings */
    must_int("the installer itself", core("installer", 0), NAME_OURS);
    must_int("the taskbar, even signed", core("taskbar", 1), NAME_OURS);
    must_int("the system's settings", app("system", 0, 0, ""), NAME_OURS);
    must_int("the running system's settings", app("now", 0, 0, ""), NAME_OURS);
    /* other people's apps */
    must_int("someone's new app", app("myapp", 0, 0, ""), NAME_FINE);
    must_int("its update", app("myapp", 0, 1, ORIGIN_UNSIGNED), NAME_FINE);
    must_int("unsigned over a signed one", app("myapp", 0, 1, ORIGIN_COLIBRI), NAME_TAKEN);
    must_int("unsigned over one with no note", app("myapp", 0, 1, ""), NAME_TAKEN);
    must_int("signed over an unsigned one", app("myapp", 1, 1, ORIGIN_UNSIGNED), NAME_FINE);
    /* runtimes */
    must_int("unsigned as Java 21", runtime("java-21", "", 0, 1, ""), NAME_OURS);
    must_int("unsigned as a newer Java", runtime("java-99", "", 0, 0, ""), NAME_OURS);
    must_int("another name, but it says it is a Java", runtime("coffee", "java", 0, 0, ""), NAME_OURS);
    must_int("a new kind of runtime", runtime("ruby-3", "ruby", 0, 0, ""), NAME_FINE);
    must_int("signed: Java 25", runtime("java-25", "java", 1, 0, ""), NAME_FINE);
    name_family("java-21", f, sizeof(f)); must_str("family", f, "java");
    name_family("linux", f, sizeof(f)); must_str("family without a number", f, "linux");
    name_family("jdk-x21", f, sizeof(f)); must_str("no number of its own", f, "jdk-x21");
    name_family("21", f, sizeof(f)); must_str("only a number", f, "21");
    return checks_done();
}
