/* Colibri Lite -- what all commands in /system/bin share (bin/common.c is
   linked into every one of them).

   Every command is its own small program, like on Linux: the shell (or any
   program) starts it with c_spawn_ex. It reads from 0 (stdin), writes to 1
   (stdout) and its errors to 2 (stderr). When 1 is the console (isatty),
   commands may colour their output; into a pipe or a file they write plain
   text, one thing per line. How to add a command: docs/EXTENDING.md. */
#pragma once
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define C_STR_(x) #x
#define C_STR(x) C_STR_(x)                  /* a number from config/colibri.conf as text */
#include <errno.h>
#include <unistd.h>
#include <fcntl.h>
#include <dirent.h>
#include <sys/stat.h>
#include <colibri.h>

extern const char *prog;                /* the command's name, for messages: set by cmd_start */
extern int on_screen;                   /* stdout is the console */

void cmd_start(int argc, char **argv);  /* first thing in main */
void fail(const char *fmt, ...);        /* "prog: ..." on stderr */
void fail_signed(const char *path);     /* errno EROFS: a signed program, never changed on the device */
void fail_missing(const char *name);    /* "name: does not exist" -- or "someone else's" (errno EACCES) */
void full_path(const char *p, char *out, int max);   /* absolute, . and .. worked out */
int is_dir(const char *p);
int exists(const char *p);
int is_system_path(const char *full);   /* /system: changing it needs sudo */
int have_sudo(void);                    /* this command runs with sudo */
int nls_locked(void);                   /* the device is in lockdown */
long now_ms(void);                      /* milliseconds since the start (never jumps) */
long now_s(void);                       /* seconds since the start */
int ask_yes(const char *question);      /* question on stderr, answer from stdin: 1 = yes */
int read_secret(const char *prompt, char *out, int max);   /* a password: the typing is not shown. 0 = ok */
const char *why(int err);               /* a kernel answer (-C_E...) in words */
void size_text(char *t, int max, long n);
/* colours (only when on_screen): folder, dim, ok, warn, off */
const char *col(int which);
enum { C_FOLDER, C_DIM, C_OK, C_WARN, C_OFF };

/* Text commands: every line of the files given (or of stdin when none) to fn.
   Returns 1 if a file could not be read. */
int no_input(void);                     /* no file, typed input: explains and returns 1 (then stop) */
int each_line(int argc, char **argv, int first, void (*fn)(const char *line, const char *file));
