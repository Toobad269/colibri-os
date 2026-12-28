#!/usr/bin/env python3
"""Colibri Lite -- your own programs (docs/PROGRAMS.md).

Programs are written in C, against the Colibri SDK (sdk/include, bin/common.h). Each
programs/NAME.c becomes the command NAME in /system/bin. build.py compiles it with the
system's own commands and puts it into the signed list -- so it runs on the device like
any other command, and nobody can change it there.

    program.py new NAME       programs/NAME.c from a small template
    program.py check [NAME]   compile for the PC and the Pi 5 and show every problem (nothing is copied)
    program.py list           your programs
    program.py build          the whole system with your programs (build.py and build.py pi5)

A device built by tools/arm.py (armed) runs only what was in its signed list when it was
armed: to add a program to it, build and sign a new version with the same keys (docs/ARM.md).
"""
import os, re, subprocess, sys, tempfile

HERE = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
PROGS = os.path.join(HERE, "programs")
BIN = os.path.join(HERE, "bin")
CONFIG_H = os.path.join(HERE, "build.nosync", "colibri_config.h")
TEMPLATE = '''/* %(name)s -- what it does, in one line. (docs/PROGRAMS.md) */
#include "common.h"

int main(int argc, char **argv) {
    cmd_start(argc, argv);                 /* first thing: sets the program's name for messages */
    if (argc < 2) { fail("what? e.g. %(name)s something"); return 2; }
    printf("%(name)s got: %%s\\n", argv[1]);
    return 0;                              /* 0 = fine, 1 = did not work, 2 = wrong use */
}
'''


def names():
    return sorted(f[:-2] for f in os.listdir(PROGS) if f.endswith(".c")) if os.path.isdir(PROGS) else []


def check_name(name):
    if not re.fullmatch(r"[a-z][a-z0-9_-]{0,23}", name):
        sys.exit("A name: small letters, digits, - or _, up to 24, starting with a letter.")
    if os.path.exists(os.path.join(BIN, name + ".c")):
        sys.exit("'%s' is a system command already -- pick another name." % name)


def compile_one(name):
    """compile programs/NAME.c for both processors, only to see the problems"""
    sys.path.insert(0, HERE)
    import build                                   # the same flags as the real build
    build.make_config()
    ok = True
    for arch in ("x86_64", "aarch64"):
        flags = build.app_flags(arch)
        with tempfile.TemporaryDirectory() as tmp:
            r = subprocess.run(flags + ["-I" + BIN, "-I" + PROGS, "-c", "-o", os.path.join(tmp, "x.o"),
                                os.path.join(PROGS, name + ".c")], capture_output=True, text=True)
        out = (r.stdout + r.stderr).replace(HERE + os.sep, "")
        print("  %-8s %-8s %s" % (name, "PC" if arch == "x86_64" else "Pi 5", "ok" if r.returncode == 0 else "PROBLEMS"))
        if out.strip():
            print(out.rstrip())
        ok = ok and r.returncode == 0
    return ok


def main(argv):
    if len(argv) < 2 or argv[1] in ("-h", "--help", "help"):
        print(__doc__)
        return 0
    cmd = argv[1]
    if cmd == "new":
        if len(argv) != 3:
            sys.exit("program.py new NAME")
        name = argv[2]
        check_name(name)
        os.makedirs(PROGS, exist_ok=True)
        path = os.path.join(PROGS, name + ".c")
        if os.path.exists(path):
            sys.exit("programs/%s.c is there already." % name)
        open(path, "w").write(TEMPLATE % {"name": name})
        print("Made programs/%s.c -- write your program, then: python3 tools/program.py check %s" % (name, name))
        return 0
    if cmd == "list":
        for n in names():
            print("  " + n)
        if not names():
            print("  (none yet: python3 tools/program.py new NAME)")
        return 0
    if cmd == "check":
        todo = argv[2:] or names()
        for n in todo:
            check_name(n) if not os.path.exists(os.path.join(PROGS, n + ".c")) else None
            if not os.path.exists(os.path.join(PROGS, n + ".c")):
                sys.exit("no programs/%s.c" % n)
        return 0 if all([compile_one(n) for n in todo]) else 1
    if cmd == "build":
        for args in ([], ["pi5"]):
            r = subprocess.run([sys.executable, os.path.join(HERE, "build.py")] + args)
            if r.returncode:
                return r.returncode
        return 0
    sys.exit("unknown: %s  (program.py --help)" % cmd)


if __name__ == "__main__":
    sys.exit(main(sys.argv))
