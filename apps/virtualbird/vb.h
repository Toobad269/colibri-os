/* Virtual Bird -- a code editor for every language: a project folder, tabs of files,
   and Run / Build / Test through plugins. */
#ifndef VB_H
#define VB_H
#include <colibri.h>

/* --- Plugins (plugins.c) ---------------------------------------------------------
   A plugin is one small JSON file: what it is for (file endings, or a file that marks
   a project, like pom.xml), what it needs (a runtime, asked for with c_runtime_need)
   and the commands for Run, Build, Test and Clean. Nothing about one language is
   written in the program itself: Python, Java, Maven ... are all just plugins.
   The built-in ones lie in /apps/virtualbird/data/plugins, the person's own in
   USER_PLUGINS (one with the same name replaces the built-in one). */
#define USER_PLUGINS "/documents/.virtualbird/plugins"
#define MAX_PLUGINS 64
#define MAX_PATTERNS 4
#define MAX_NEEDS 4
enum { DO_RUN, DO_BUILD, DO_TEST, DO_CLEAN, DO_KINDS };

typedef struct {
    char id[32];                    /* its file's name: "maven" */
    char name[48];                  /* "Maven" */
    char about[200];
    char files[96];                 /* endings it runs: "py pyw" (a project's plugin: the files it runs there) */
    char project[96];               /* a file at the top of a project that makes it the project's: "pom.xml" */
    char needs[MAX_NEEDS][64];      /* runtimes it needs, in order ("jdk>=17", then "maven"); [0][0] = 0: none */
    char how[DO_KINDS][256];        /* the commands; "" = it cannot */
    char errors[MAX_PATTERNS][96];  /* where its error messages say file and line, e.g. "{file}:{line}:{col}" */
    int own;                        /* the person's own (USER_PLUGINS) */
} Plugin;

extern Plugin plugins[MAX_PLUGINS];
extern int plugin_count;
void plugins_load(void);
const Plugin *plugin_for_file(const char *path);       /* by the file's ending (not a project's plugin); 0 = none */
int plugin_runs(const Plugin *p, const char *path);    /* is the file of a kind it runs (its "files")? */
const Plugin *plugin_for_project(const char *folder);  /* by a marker file in the folder; 0 = none */
const char *do_name(int what);                         /* "Run", "Build" ... */
/* the command with its places filled: {file} the file, {name} its name, {stem} without
   the ending, {folder} the project, {runtime} the folder of the runtime it needs first
   ("/system/runtimes/jdk-21": its own java, not the newest one), {class} the file as a class
   name of Java and its relatives ("org.example.Rechner"). 0 = a place is empty */
int plugin_command(const Plugin *p, int what, const char *file, const char *folder, const char *runtime, char *out, int max);
/* does line say where an error is, in the way pattern describes? file, line and column out */
int pattern_match(const char *pattern, const char *line, char *file, int max, int *ln, int *col);

/* --- The project's files on the left (tree.c) ----------------------------------- */
void tree_root(const char *folder);
void tree_reload(void);
/* -> 1 = a file was clicked (its path in file) */
int tree_draw(CWindow *win, CUi *ui, int x, int y, int w, int h, const char *current, char *file, int max);

#endif
