#!/usr/bin/env python3
"""Maven for Colibri: makes the folder the runtime "maven" is packed from (runtimes/maven/runtime.json).
From Apache's official binary, downloaded once by hand with its checksum (see runtimes/maven/README.md)
into extern.nosync/linux-dl/maven/:
    python3 tools/prepare_maven.py          -> extern.nosync/linux-dl/maven/colibri
Maven's own bin/mvn is a bash script (Colibri has no bash): bin/mvn here is runtimes/maven/launcher.c,
which finds the newest JDK and starts Maven's starter with it. Left out: the scripts for Windows and bash."""
import glob, os, shutil, subprocess, sys
HERE = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
DL = os.path.join(HERE, "extern.nosync", "linux-dl", "maven")
GLIBC = os.path.join(HERE, "extern.nosync", "linux-dl", "glibc", "root", "usr", "lib", "x86_64-linux-gnu")   # (Linux Base's)
LLVM = "/opt/homebrew/opt/llvm/bin/"
LLD = "/opt/homebrew/bin/ld.lld"


def build_launcher(out):
    obj = os.path.join(DL, "launcher.o")
    subprocess.run([LLVM + "clang", "--target=x86_64-linux-gnu", "-O2", "-fPIE", "-ffreestanding", "-fno-stack-protector",
                    "-Wall", "-Wextra", "-c", os.path.join(HERE, "runtimes", "maven", "launcher.c"), "-o", obj], check=True)
    subprocess.run([LLD, "-pie", "--dynamic-linker", "/lib64/ld-linux-x86-64.so.2", "--as-needed", "-e", "_start",
                    "-o", os.path.join(out, "bin", "mvn"), obj, os.path.join(GLIBC, "libc.so.6")], check=True)
    subprocess.run([LLVM + "llvm-strip", "--strip-unneeded", os.path.join(out, "bin", "mvn")], check=True)
    os.remove(obj)


def main():
    tars = sorted(glob.glob(os.path.join(DL, "apache-maven-*-bin.tar.gz")))
    if not tars:
        sys.exit("no download in " + DL + " (see runtimes/maven/README.md)")
    raw, out = os.path.join(DL, "root"), os.path.join(DL, "colibri")
    shutil.rmtree(raw, ignore_errors=True)
    shutil.rmtree(out, ignore_errors=True)
    os.makedirs(raw)
    subprocess.run(["tar", "-xzf", tars[-1], "-C", raw], check=True)
    shutil.copytree(glob.glob(os.path.join(raw, "apache-maven-*"))[0], out, symlinks=False)
    shutil.rmtree(raw)
    for p in glob.glob(os.path.join(out, "bin", "*")):
        if not p.endswith("m2.conf"):
            os.remove(p)
    build_launcher(out)
    size = sum(os.path.getsize(os.path.join(b, n)) for b, d, ns in os.walk(out) for n in ns)
    print("Maven for Colibri: %s (%d MB, %s)" % (out, size >> 20, os.path.basename(tars[-1])))


main()
