#!/usr/bin/env python3
"""The Java Development Kit for Colibri: makes the folder the runtime "jdk-21" is packed from
(runtimes/jdk-21/runtime.json) -- Java with its compiler (javac, jar, jshell ...), for making programs
(Virtual Bird, Maven). The runtimes "java-*" have only what runs programs (a JRE).
From Eclipse Temurin's official build for Linux (glibc), downloaded once by hand with its checksum
(see runtimes/jdk-21/README.md) into extern.nosync/linux-dl/jdk/:
    python3 tools/prepare_jdk.py            -> extern.nosync/linux-dl/jdk/colibri
Left out: jmods (only jlink needs them), the sources (lib/src.zip), the manual pages and the demos.
Links become real copies (FAT has none)."""
import glob, os, shutil, subprocess, sys
HERE = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
DL = os.path.join(HERE, "extern.nosync", "linux-dl", "jdk")
LEFT_OUT = ["jmods", "lib/src.zip", "man", "demo", "sample"]


def main():
    tars = sorted(glob.glob(os.path.join(DL, "OpenJDK*U-jdk_x64_linux_hotspot_*.tar.gz")))
    if not tars:
        sys.exit("no download in " + DL + " (see runtimes/jdk-21/README.md)")
    raw, out = os.path.join(DL, "root"), os.path.join(DL, "colibri")
    shutil.rmtree(raw, ignore_errors=True)
    shutil.rmtree(out, ignore_errors=True)
    os.makedirs(raw)
    subprocess.run(["tar", "-xzf", tars[-1], "-C", raw], check=True)
    src = glob.glob(os.path.join(raw, "jdk-*"))[0]
    shutil.copytree(src, out, symlinks=False)
    for gone in LEFT_OUT:
        p = os.path.join(out, gone)
        if os.path.isdir(p): shutil.rmtree(p)
        elif os.path.exists(p): os.remove(p)
    shutil.rmtree(raw)
    size = sum(os.path.getsize(os.path.join(b, n)) for b, d, ns in os.walk(out) for n in ns)
    print("JDK for Colibri: %s (%d MB, %s)" % (out, size >> 20, os.path.basename(tars[-1])))


main()
