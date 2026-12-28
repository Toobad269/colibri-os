#!/usr/bin/env python3
"""Colibri Lite -- secure boot for the Raspberry Pi 5 / Compute Module 5 (see docs/SECUREBOOT.md).

The Pi 5's boot ROM and bootloader check, in signed-boot mode, that boot.img (a FAT image with
the kernel, the programs and config.txt) carries a valid RSA-2048 signature in boot.sig, made
with the boot key whose fingerprint is burned into the chip (OTP). This tool makes those files
in exactly the format of Raspberry Pi's own rpi-eeprom-digest:

    <sha256 of boot.img, hex>
    ts: <unix time>
    rsa2048: <PKCS#1 v1.5 SHA-256 signature, hex>

It never touches a device or burns anything; burning the key is done with Raspberry Pi's
official tools, on the finished devices only (docs/SECUREBOOT.md, irreversible).

    secureboot.py keygen DIR                    a new boot key: DIR/boot-private.pem, boot-public.pem
    secureboot.py image  SRC OUT.img            boot.img from a built Pi folder (python3 build.py pi5)
    secureboot.py sign   IMG -k KEY [-o SIG]    boot.sig (or -H WRAPPER: a hardware key does the signing)
    secureboot.py verify IMG SIG -k PUBLIC      the signature fits (exit 0) or not (exit 1)
    secureboot.py card   SRC DEST -k KEY        all at once: DEST gets boot.img, boot.sig, config.txt
                                                (DEST: the SD card's top folder; COLIBRI/ there is kept)
"""
import hashlib, os, re, shutil, subprocess, sys, tempfile, time

OPENSSL = os.environ.get("OPENSSL", "openssl")
# what goes into boot.img from a built Pi folder: everything the firmware loads, nothing else.
# The data (COLIBRI/) stays outside: it is protected by the signed list and the vault instead.
BOOT_FILES = re.compile(r"^(config\.txt|kernel_2712\.img|colibri\.cpio|.*\.dtb|overlays)$")
# the config.txt next to boot.img on the card: "unpack boot.img and start from it".
# With the key burned in the chip, the bootloader takes only a signed boot.img anyway;
# without it (testing), this line makes a normal Pi 5 start the same way.
OUTER_CONFIG = """# Colibri Lite -- start from the signed boot.img (see docs/SECUREBOOT.md)
boot_ramdisk=1
"""


def die(msg):
    print("secureboot: " + msg, file=sys.stderr)
    sys.exit(1)


def run(*cmd, **kw):
    r = subprocess.run(cmd, capture_output=True, text=True, **kw)
    if r.returncode:
        die(f"{cmd[0]} failed: {(r.stderr or r.stdout).strip()}")
    return r.stdout


def sha256_file(path):
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for block in iter(lambda: f.read(1 << 20), b""):
            h.update(block)
    return h.hexdigest()


def key_bits(pem, public=False):
    out = run(OPENSSL, "rsa", *(["-pubin"] if public else []), "-in", pem, "-noout", "-text")
    m = re.search(r"(?:Private-Key|Public-Key): \((\d+) bit", out)
    return int(m.group(1)) if m else 0


# --- keygen -------------------------------------------------------------------------------------
def keygen(folder):
    os.makedirs(folder, exist_ok=True)
    priv = os.path.join(folder, "boot-private.pem")
    pub = os.path.join(folder, "boot-public.pem")
    if os.path.exists(priv):
        die(f"{priv} is there already -- a new boot key would lock out every device made with the old one")
    old = os.umask(0o077)
    try:
        run(OPENSSL, "genrsa", "-out", priv, "2048")
    finally:
        os.umask(old)
    os.chmod(priv, 0o600)
    run(OPENSSL, "rsa", "-in", priv, "-pubout", "-out", pub)
    print(f"Boot key made:\n  {priv}   SECRET: whoever has it can sign a system the devices start\n  {pub}    may be shared")
    print("Keep a copy of the private key offline (a USB stick in a safe). Lost = no new system for burned devices.")


# --- image ----------------------------------------------------------------------------------------
def boot_files(src):
    names = sorted(n for n in os.listdir(src) if BOOT_FILES.match(n))
    for need in ("config.txt", "kernel_2712.img"):
        if need not in names:
            die(f"{src} has no {need} -- build the Pi version first (python3 build.py pi5)")
    return names


def tree_size(path):
    if os.path.isfile(path):
        return os.path.getsize(path)
    return sum(os.path.getsize(os.path.join(d, f)) for d, _, fs in os.walk(path) for f in fs)


def image(src, out, size_mb=None):
    """A FAT image without partition table (like Raspberry Pi's rpi-make-boot-image), made with macOS tools."""
    if sys.platform != "darwin":
        die("making boot.img needs macOS (hdiutil, newfs_msdos); on Linux use Raspberry Pi's rpi-make-boot-image")
    names = boot_files(src)
    need = sum(tree_size(os.path.join(src, n)) for n in names)
    if size_mb is None:
        size_mb = max(32, (need * 2 // (1 << 20)) + 8)     # room for the FAT and a little more
    with tempfile.TemporaryDirectory() as tmp:
        raw = os.path.join(tmp, "boot.img")
        with open(raw, "wb") as f:
            f.truncate(size_mb << 20)
        disk = run("hdiutil", "attach", "-imagekey", "diskimage-class=CRawDiskImage", "-nomount", "-nobrowse", raw).split()[0]
        try:
            run("newfs_msdos", "-F", "16" if size_mb <= 1024 else "32", "-v", "COLIBRIBOOT", disk.replace("/dev/disk", "/dev/rdisk"))
        finally:
            run("hdiutil", "detach", disk)
        mnt = os.path.join(tmp, "mnt")
        os.mkdir(mnt)
        out_attach = run("hdiutil", "attach", "-imagekey", "diskimage-class=CRawDiskImage", "-nobrowse",
                         "-mountpoint", mnt, raw)
        disk = out_attach.split()[0]
        try:
            for n in names:
                s = os.path.join(src, n)
                if os.path.isdir(s):
                    run("cp", "-RX", s, mnt + "/")
                else:
                    run("cp", "-X", s, os.path.join(mnt, n))
            # what macOS puts on every disk it mounts: not part of a boot image
            for d, dirs, files in os.walk(mnt):
                for f in files:
                    if f.startswith("._") or f == ".DS_Store":
                        os.remove(os.path.join(d, f))
            for junk in (".fseventsd", ".Spotlight-V100", ".Trashes", ".TemporaryItems"):
                shutil.rmtree(os.path.join(mnt, junk), ignore_errors=True)
            inside = sorted(os.listdir(mnt))
        finally:
            run("hdiutil", "detach", disk)
        shutil.copyfile(raw, out)
    print(f"boot.img: {out} ({size_mb} MB) with {', '.join(inside)}")


# --- sign / verify --------------------------------------------------------------------------------
def sign(img, out=None, key=None, hsm=None, ts=None):
    if not (key or hsm):
        die("sign needs -k boot-private.pem or -H hsm-wrapper")
    out = out or os.path.splitext(img)[0] + ".sig"
    if ts is None:
        ts = int(os.environ.get("SOURCE_DATE_EPOCH") or time.time())
    if hsm:                                            # same call as Raspberry Pi's tools make
        sig_hex = run(hsm, "-a", "rsa2048-sha256", img).strip().lower()
    else:
        if key_bits(key) != 2048:
            die(f"{key} is no 2048-bit RSA key -- the Pi 5 bootloader only knows RSA-2048")
        with tempfile.TemporaryDirectory() as tmp:
            raw = os.path.join(tmp, "sig.bin")
            run(OPENSSL, "dgst", "-sha256", "-sign", key, "-out", raw, img)
            sig_hex = open(raw, "rb").read().hex()
    if not re.fullmatch(r"[0-9a-f]{512}", sig_hex):
        die("the signature is not 256 bytes of RSA-2048")
    with open(out, "w") as f:
        f.write(f"{sha256_file(img)}\nts: {ts}\nrsa2048: {sig_hex}\n")
    print(f"boot.sig: {out}")
    return out


def read_sig(path):
    lines = open(path).read().split("\n")
    fields = {"sha256": lines[0].strip()}
    for line in lines[1:]:
        if ":" in line:
            k, v = line.split(":", 1)
            fields[k.strip()] = v.strip()
    return fields


def verify(img, sig, pub, quiet=False):
    f = read_sig(sig)
    problems = []
    if f["sha256"] != sha256_file(img):
        problems.append("the image is not the one that was signed (SHA-256 differs)")
    if "rsa2048" not in f:
        problems.append("no RSA signature in the .sig file")
    else:
        with tempfile.TemporaryDirectory() as tmp:
            raw = os.path.join(tmp, "sig.bin")
            open(raw, "wb").write(bytes.fromhex(f["rsa2048"]))
            r = subprocess.run([OPENSSL, "dgst", "-sha256", "-verify", pub, "-signature", raw, img],
                               capture_output=True, text=True)
            if r.returncode:
                problems.append("the RSA signature does not fit this key")
    if not quiet:
        if problems:
            print("NOT VALID: " + "; ".join(problems))
        else:
            print(f"valid: {img} signed {time.strftime('%Y-%m-%d %H:%M UTC', time.gmtime(int(f.get('ts', 0))))}")
    return not problems


# --- card -----------------------------------------------------------------------------------------
def card(src, dest, key=None, hsm=None, pub=None):
    if not os.path.isdir(dest):
        die(f"{dest} is no folder")
    boot_files(src)
    img = os.path.join(dest, "boot.img")
    image(src, img)
    sig = sign(img, os.path.join(dest, "boot.sig"), key=key, hsm=hsm)
    pub = pub or (key and key.replace("private", "public"))
    if pub and os.path.exists(pub) and not verify(img, sig, pub):
        die("the new signature does not check out -- nothing else changed")
    with open(os.path.join(dest, "config.txt"), "w") as f:
        f.write(OUTER_CONFIG)
    # the loose boot files from an older unsigned card would be a second way in: away with them
    for n in os.listdir(dest):
        if BOOT_FILES.match(n) and n != "config.txt":
            p = os.path.join(dest, n)
            shutil.rmtree(p) if os.path.isdir(p) else os.remove(p)
            print(f"removed loose {n} (it is inside boot.img now)")
    if os.path.isdir(os.path.join(src, "COLIBRI")) and not os.path.isdir(os.path.join(dest, "COLIBRI")):
        run("cp", "-RX", os.path.join(src, "COLIBRI"), dest + "/")
    print(f"Card ready: {dest} (boot.img, boot.sig, config.txt, COLIBRI/)")


def main(argv):
    def opt(flag):
        if flag in argv:
            i = argv.index(flag)
            if i + 1 >= len(argv):
                die(f"{flag} needs a value")
            v = argv[i + 1]
            del argv[i:i + 2]
            return v
        return None
    key, hsm, out, pub, size = opt("-k"), opt("-H"), opt("-o"), opt("-p"), opt("--size")
    if len(argv) < 2 or argv[1] in ("-h", "--help", "help"):
        print(__doc__)
        return 0
    cmd, args = argv[1], argv[2:]
    if cmd == "keygen" and len(args) == 1:
        keygen(args[0])
    elif cmd == "image" and len(args) == 2:
        image(args[0], args[1], int(size) if size else None)
    elif cmd == "sign" and len(args) == 1:
        sign(args[0], out, key, hsm)
    elif cmd == "verify" and len(args) == 2 and key:
        return 0 if verify(args[0], args[1], key) else 1
    elif cmd == "card" and len(args) == 2:
        card(args[0], args[1], key, hsm, pub)
    else:
        print(__doc__)
        return 2
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
