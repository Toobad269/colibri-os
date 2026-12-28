#!/usr/bin/env python3
"""Pack a folder into a "newc" cpio file -- the initramfs format the
Raspberry Pi firmware and QEMU hand to the kernel (boot.c reads it).

    python3 tools/cpio.py folder out.cpio"""
import os
import sys


def entry(out, name, mode, data=b""):
    nb = name.encode() + b"\0"
    head = "070701" + "".join("%08X" % v for v in (
        entry.ino, mode, 0, 0, 1, 0, len(data), 0, 0, 0, 0, len(nb), 0))
    entry.ino += 1
    out += head.encode() + nb
    out += b"\0" * (-len(out) % 4)
    out += data
    out += b"\0" * (-len(out) % 4)


entry.ino = 1


def main():
    root, dst = sys.argv[1], sys.argv[2]
    out = bytearray()
    for folder, dirs, files in os.walk(root):
        dirs.sort()
        rel = os.path.relpath(folder, root)
        if rel != ".":
            entry(out, rel, 0o040755)
        for f in sorted(files):
            if f.startswith("."):
                continue
            p = os.path.join(folder, f)
            entry(out, os.path.normpath(os.path.join(rel, f)), 0o100755, open(p, "rb").read())
    entry(out, "TRAILER!!!", 0)
    out += b"\0" * (-len(out) % 512)
    open(dst, "wb").write(out)


if __name__ == "__main__":
    main()
