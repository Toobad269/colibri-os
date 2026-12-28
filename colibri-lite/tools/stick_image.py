#!/usr/bin/env python3
"""Make a real FAT32 stick image (a file) from output/USB-Stick -- for testing
saving to the stick in QEMU:

    python3 tools/stick_image.py /path/stick.img
    COLIBRI_DISK=/path/stick.img python3 tools/run.py script.txt
    python3 tools/stick_image.py --big /path/stick.img      # 2.3 GB, 32 KB clusters (like a real stick)
    python3 tools/stick_image.py --check /path/stick.img    # macOS disk check + list files
    python3 tools/stick_image.py --sd /path/sd.img          # 256 MB SD card from output/Pi5-SD (for QEMU raspi4b)

Uses macOS hdiutil (mounts the image for a moment, not visible in Finder)."""
import os, re, subprocess, sys, tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
STICK = os.path.join(ROOT, "output", "USB-Stick")
PI5_SD = os.path.join(ROOT, "output", "Pi5-SD")


def run(*cmd):
    return subprocess.run(cmd, check=True, capture_output=True, text=True).stdout


def attach(img, mount):
    out = run("hdiutil", "attach", "-imagekey", "diskimage-class=CRawDiskImage",
              *([] if mount else ["-nomount"]), "-nobrowse", img)
    disk = re.search(r"(/dev/disk\d+)\s", out).group(1)
    part = re.search(r"(/dev/disk\d+s1)\s", out).group(1)
    vol = re.search(r"(/Volumes/.*)", out)
    return disk, part, vol.group(1).strip() if vol else None


def make(img, big=False, sd=False):
    """big: 2.3 GB with 32 KB clusters like a real stick -- reads of 32 KB at once"""
    with tempfile.TemporaryDirectory() as tmp:
        dmg = os.path.join(tmp, "s.dmg")
        run("hdiutil", "create", "-size", "2300m" if big else "256m" if sd else "200m", "-fs", "MS-DOS FAT32", "-volname", "COLTEST",
            "-layout", "MBRSPUD", dmg)
        if big:
            disk, part, _ = attach(dmg, False)
            try:
                run("newfs_msdos", "-F", "32", "-c", "64", "-v", "COLTEST", part)
            finally:
                run("hdiutil", "detach", disk)
        out = run("hdiutil", "attach", "-nobrowse", dmg)
        vol = re.search(r"(/Volumes/.*)", out).group(1).strip()
        try:
            subprocess.run(["cp", "-RX", (PI5_SD if sd else STICK) + "/", vol + "/"], check=True)
        finally:
            run("hdiutil", "detach", vol)
        if os.path.exists(img):
            os.remove(img)
        run("hdiutil", "convert", dmg, "-format", "UDTO", "-o", img)
        if os.path.exists(img + ".cdr"):
            os.rename(img + ".cdr", img)
        if sd:                                   # QEMU wants an SD card size that is a power of two
            with open(img, "r+b") as f:
                f.truncate(256 << 20)
    print("Stick image:", img)


def check(img):
    disk, part, _ = attach(img, False)
    try:
        r = subprocess.run(["fsck_msdos", "-n", part], capture_output=True, text=True)
        print(r.stdout + r.stderr)
        run("diskutil", "mount", "readOnly", part)
        vol = re.search(r"Mount Point:\s*(\S.*)", run("diskutil", "info", part)).group(1).strip()
        for base, dirs, files in os.walk(os.path.join(vol, "COLIBRI")):
            if "fonts" in base:
                continue
            for f in dirs:
                print(f"  folder  {os.path.join(base, f)[len(vol):]}")
            for f in files:
                if f.startswith("._"):
                    continue
                p = os.path.join(base, f)
                print(f"{os.path.getsize(p):8d}  {p[len(vol):]}")
    finally:
        run("hdiutil", "detach", disk)


if __name__ == "__main__":
    if len(sys.argv) == 3 and sys.argv[1] == "--check":
        check(sys.argv[2])
    elif len(sys.argv) == 3 and sys.argv[1] == "--sd":
        make(sys.argv[2], sd=True)
    elif len(sys.argv) == 3 and sys.argv[1] == "--big":
        make(sys.argv[2], True)
    elif len(sys.argv) == 2:
        make(sys.argv[1])
    else:
        print(__doc__)
