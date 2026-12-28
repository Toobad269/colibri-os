#!/usr/bin/env python3
"""
Build Colibri Lite

    python3 build.py            PCs (x86-64, UEFI)
    python3 build.py pi5        Raspberry Pi 5 / Compute Module 5 (ARM64), also runs in QEMU virt

PC result:   output/USB-Stick/EFI/BOOT/BOOTX64.EFI   (the kernel)
             output/USB-Stick/COLIBRI/SYSTEM/BIN/     (the shell and the commands)
             (copy the contents of output/USB-Stick onto a FAT32 stick)
Pi 5 result: output/Pi5-SD/kernel_2712.img   (the kernel, a Linux-style "Image")
             output/Pi5-SD/colibri.cpio      (the files: shell and commands, as initramfs)
             output/Pi5-SD/config.txt        (tells the Pi firmware what to load)
             output/Pi5-SD/bcm2712-*.dtb     (only if build.nosync/pi-firmware/ has them:
                                              the official device trees, not part of this repository)
             (docs/PI5.md says how to make an SD card)

Colibri Lite is Colibri OS without a desktop: the same kernel, a text console
instead of windows, and every command a small program of its own.
"""

import fcntl
import os, re, struct
import shutil
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
BUILD = os.path.join(HERE, "build.nosync")
STICK = os.path.join(HERE, "output", "USB-Stick")

# config/colibri.conf -> a header every part of Colibri is compiled with (CFG_...)
CONFIG_H = os.path.join(HERE, "build.nosync", "colibri_config.h")


def make_config():
    """the settings of this build: config/colibri.conf as #defines"""
    lines = ["/* made by build.py from config/colibri.conf -- do not edit */", "#pragma once"]
    for raw in open(os.path.join(HERE, "config", "colibri.conf")):
        line = raw.split("#")[0].strip()
        if not line:
            continue
        name, _, value = (x.strip() for x in line.partition("="))
        if not name.replace("_", "").isalnum() or not value:
            sys.exit("config/colibri.conf: cannot read: " + raw.strip())
        key = "CFG_" + name.upper()
        if value.startswith('"'):                                # text, e.g. a program's path
            if not value.endswith('"') or len(value) < 2 or '\\' in value or '"' in value[1:-1]:
                sys.exit("config/colibri.conf: bad text: " + raw.strip())
            lines.append("#define %s %s" % (key, value))
            continue
        if name == "armed" and os.environ.get("COLIBRI_ARMED") == "1":
            value = "1"                                          # tools/arm.py: the build for finished devices
        nums = [int(v) for v in value.split(",")]
        if len(nums) > 1 or name.endswith("_minutes") and "," in value or name.endswith("_pins"):
            lines.append("#define %s { %s }" % (key, ", ".join(map(str, nums))))
            lines.append("#define %s_COUNT %d" % (key, len(nums)))
        else:
            lines.append("#define %s %d" % (key, nums[0]))
    os.makedirs(os.path.dirname(CONFIG_H), exist_ok=True)
    text = "\n".join(lines) + "\n"
    if not os.path.exists(CONFIG_H) or open(CONFIG_H).read() != text:
        open(CONFIG_H, "w").write(text)
PI5_SD = os.path.join(HERE, "output", "Pi5-SD")
def release():
    """the version (VERSION file): goes into the signed program list"""
    v = open(os.path.join(HERE, "VERSION")).read().strip()
    if '#define VERSION "%s"' % v not in open(os.path.join(HERE, "kernel", "base.h")).read():
        sys.exit("VERSION and kernel/base.h name different versions")
    return v


def tool(name, *mac_paths):
    """a build tool: the Mac's Homebrew place first, else wherever the PATH has it (Linux)"""
    for p in mac_paths:
        if os.path.exists(p):
            return p
    found = shutil.which(name)
    if not found:
        sys.exit("  %s is missing -- install LLVM/lld (Mac: brew install llvm lld; Debian/Ubuntu: apt install clang lld llvm)" % name)
    return found


LLD = tool("ld.lld", "/opt/homebrew/bin/ld.lld")

KERNEL_FLAGS = [
    "clang", "-target", "x86_64-unknown-windows", "-std=gnu17",
    "-ffreestanding", "-fno-stack-protector", "-fshort-wchar", "-mno-red-zone",
    "-mno-stack-arg-probe", "-mgeneral-regs-only", "-fno-asynchronous-unwind-tables",
    "-fno-unwind-tables", "-fno-strict-aliasing", "-O2",
    "-fno-omit-frame-pointer", "-mno-omit-leaf-frame-pointer",
    "-Wall", "-Wextra", "-Wno-unused-parameter", "-Werror=implicit-function-declaration",
    "-Werror=incompatible-pointer-types", "-Werror=return-type",
    "-I" + os.path.join(HERE, "kernel"), "-I" + os.path.join(HERE, "kernel", "arch", "x86_64"),
    "-include", CONFIG_H,
]

# ARM64 kernel: position independent (boot.c fixes its own addresses), no
# floating point in the kernel, no unaligned accesses (the start runs with the MMU off)
A64_KERNEL_FLAGS = [
    "clang", "-target", "aarch64-none-elf", "-std=gnu17",
    "-ffreestanding", "-fno-stack-protector", "-mgeneral-regs-only", "-mstrict-align",
    "-fPIE", "-fvisibility=hidden", "-fno-asynchronous-unwind-tables",
    "-fno-unwind-tables", "-fno-strict-aliasing", "-O2",
    "-fno-omit-frame-pointer", "-mno-omit-leaf-frame-pointer",
    "-Wall", "-Wextra", "-Wno-unused-parameter", "-Wno-unused-function", "-Werror=implicit-function-declaration",
    "-Werror=incompatible-pointer-types", "-Werror=return-type",
    "-I" + os.path.join(HERE, "kernel"), "-I" + os.path.join(HERE, "kernel", "arch", "aarch64"),
    "-include", CONFIG_H,
]

APP_FLAGS = [
    "clang", "-include", CONFIG_H, "-target", "x86_64-unknown-linux-gnu", "-std=gnu17", "-ffreestanding", "-nostdlibinc", "-DCOLIBRI_PROGRAM",
    "-I" + os.path.join(HERE, "sdk", "include"), "-I" + os.path.join(HERE, "crypto"),
    "-I" + os.path.join(HERE, "crypto", "bearssl", "inc"), "-fPIE", "-fno-stack-protector", "-O2",
    "-ffunction-sections", "-fdata-sections",
    "-Wall", "-Wno-unused-function", "-Werror=implicit-function-declaration",   # shared headers: each program uses some
]


def run(cmd):
    r = subprocess.run(cmd)
    if r.returncode:
        sys.exit("Failed: " + " ".join(cmd[:4]) + " ...")


def app_flags(arch):
    """The flags for programs: the same for both processors, only the target differs"""
    if arch == "x86_64":
        return APP_FLAGS
    return [("aarch64-unknown-linux-gnu" if f == "x86_64-unknown-linux-gnu" else f) for f in APP_FLAGS]


LLVM_AR = tool("llvm-ar", "/opt/homebrew/opt/llvm/bin/llvm-ar")
BEARSSL = os.path.join(HERE, "crypto", "bearssl")
BEARSSL_FLAGS = ["-I" + os.path.join(BEARSSL, "inc"), "-I" + os.path.join(BEARSSL, "src"),
                 "-DBR_USE_URANDOM=0", "-DBR_USE_GETENTROPY=0", "-DBR_USE_UNIX_TIME=0",
                 "-DBR_USE_WIN32_RAND=0", "-DBR_USE_WIN32_TIME=0", "-Wno-all"]


def build_bearssl(arch="x86_64"):
    """BearSSL (TLS, certificates): an archive, so a program only takes what it uses.
    Built once; again only when a file in crypto/bearssl is newer."""
    base = BUILD if arch == "x86_64" else os.path.join(BUILD, arch)
    folder = os.path.join(base, "bearssl")
    lib = os.path.join(base, "libbearssl.a")
    os.makedirs(folder, exist_ok=True)
    sources = []
    for root, _, files in os.walk(os.path.join(BEARSSL, "src")):
        sources += [os.path.join(root, f) for f in files if f.endswith(".c")]
    jobs, objects = [], []
    for src in sorted(sources):
        o = os.path.join(folder, os.path.relpath(src, BEARSSL).replace(os.sep, "_")[:-2] + ".o")
        objects.append(o)
        if not os.path.exists(o) or os.path.getmtime(src) > os.path.getmtime(o):
            jobs.append(subprocess.Popen(app_flags(arch) + BEARSSL_FLAGS + ["-c", "-o", o, src]))
            if len(jobs) >= 8:
                if jobs.pop(0).wait():
                    sys.exit("Failed: BearSSL")
    if any(j.wait() for j in jobs):
        sys.exit("Failed: BearSSL")
    if not os.path.exists(lib) or any(os.path.getmtime(o) > os.path.getmtime(lib) for o in objects):
        if os.path.exists(lib):
            os.remove(lib)
        run([LLVM_AR, "rcs", lib] + objects)
    return lib


def build_sdk(arch="x86_64"):
    flags = app_flags(arch)
    folder = os.path.join(BUILD, "sdk") if arch == "x86_64" else os.path.join(BUILD, arch, "sdk")
    os.makedirs(folder, exist_ok=True)
    objects = []
    for f in sorted(os.listdir(os.path.join(HERE, "sdk", "lib"))):
        if f.endswith(".c"):
            o = os.path.join(folder, f[:-2] + ".o")
            run(flags + ["-c", "-o", o, os.path.join(HERE, "sdk", "lib", f)])
            objects.append(o)
    # the cryptography (Monocypher): the same code as in the kernel
    for f in ("monocypher.c", "monocypher-ed25519.c"):
        o = os.path.join(folder, f[:-2] + ".o")
        run(flags + ["-c", "-o", o, os.path.join(HERE, "crypto", f)])
        objects.append(o)
    return objects


def build_commands(sdk, arch="x86_64", dst=None):
    """Every command is a small program in /system/bin (source: bin/<name>.c,
    bin/common.c is linked into each). Some answer to two names."""
    APP_FLAGS = app_flags(arch)
    src = os.path.join(HERE, "bin")
    dst = dst or os.path.join(STICK, "COLIBRI", "SYSTEM", "BIN")
    obj_dir = os.path.join(BUILD, "bin") if arch == "x86_64" else os.path.join(BUILD, arch, "bin")
    os.makedirs(obj_dir, exist_ok=True)
    if os.path.isdir(dst):
        shutil.rmtree(dst)
    os.makedirs(dst)
    common = os.path.join(obj_dir, "common.o")
    run(APP_FLAGS + ["-I" + src, "-c", "-o", common, os.path.join(src, "common.c")])
    aliases = {"rm": ["rmdir"], "cp": ["mv"], "head": ["tail"], "true": ["false"], "ls": ["dir"],
               "ip": ["arp"], "host": ["nslookup"], "conns": ["netstat", "ss"],
               "shutdown": ["reboot", "poweroff"], "uptime": ["free"]}
    made, failed = [], []
    own = os.path.join(HERE, "programs")             # your own programs (tools/program.py, docs/PROGRAMS.md)
    sources = [(src, f) for f in sorted(os.listdir(src))]
    if os.path.isdir(own):
        for f in sorted(os.listdir(own)):
            if f.endswith(".c") and os.path.exists(os.path.join(src, f)):
                sys.exit("  programs/%s: a system command has that name already -- pick another" % f)
            sources.append((own, f))
    for folder, f in sources:
        if not f.endswith(".c") or f == "common.c":
            continue
        name = f[:-2]
        o = os.path.join(obj_dir, name + ".o")
        prog = os.path.join(obj_dir, name)
        try:
            run(APP_FLAGS + ["-I" + src, "-I" + folder, "-c", "-o", o, os.path.join(folder, f)])
            run([LLD, "-static", "-pie", "--no-dynamic-linker", "-z", "norelro", "-z", "noexecstack",
                 "--gc-sections", "-e", "_start", "-o", prog, o, common] + sdk)
        except SystemExit as e:
            failed.append(name)
            continue
        for n in [name] + aliases.get(name, []):
            shutil.copy(prog, os.path.join(dst, n))
            made.append(n)
    write_command_texts(sources, aliases, dst)
    print("  Commands   %d in /system/bin: %s" % (len(made), " ".join(sorted(made))))
    if failed:
        sys.exit("  Commands that failed: " + " ".join(failed))


SHELL_BUILTINS = {
    "cd": "cd [FOLDER] -- go into a folder (no folder: your home, /documents)",
    "exit": "exit [CODE] -- end this shell (signs you out at the device)",
    "clear": "clear -- empty the screen",
    "history": "history -- the last 32 commands typed",
    "help": "help -- every command by name; info NAME says what one does",
}


def write_command_texts(sources, aliases, bin_dst):
    """/system/core/commands.txt for the info command: the comment at the top of each
    command's .c file. In core, so it is in the signed list like the programs."""
    entries = dict(SHELL_BUILTINS)
    for folder, f in sources:
        if not f.endswith(".c") or f == "common.c":
            continue
        text = open(os.path.join(folder, f), encoding="utf-8", errors="replace").read()
        m = re.match(r"\s*/\*(.*?)\*/", text, re.S)
        if not m:
            continue
        lines = m.group(1).strip("\n").splitlines()
        first = lines[0].strip()
        rest = [l.rstrip() for l in lines[1:]]
        while rest and not rest[-1].strip():
            rest.pop()
        indent = min((len(l) - len(l.lstrip()) for l in rest if l.strip()), default=0)
        body = "\n".join([first] + [l[indent:] for l in rest])
        for n in [f[:-2]] + aliases.get(f[:-2], []):
            entries[n] = body if n == f[:-2] else "%s -- the same program as %s\n%s" % (n, f[:-2], body)
    upper = os.path.basename(bin_dst) == "BIN"
    core = os.path.join(os.path.dirname(bin_dst), "CORE" if upper else "core")
    os.makedirs(core, exist_ok=True)
    with open(os.path.join(core, "COMMANDS.TXT" if upper else "commands.txt"), "w") as out:
        for n in sorted(entries):
            out.write("@%s\n%s\n" % (n, entries[n].replace("\n@", "\n @")))


def build_rescue_pack():
    """\\EFI\\BOOT\\RESCUE.PAK: a second copy of the system's programs, outside \\COLIBRI.
    The emergency console's "restore" (and "repair" after a crash) writes back what is
    missing or broken. Format: "CLBRESC1", count (u32), then per file: path length (u16),
    path (as the kernel names it), size (u32), the bytes."""
    system = os.path.join(STICK, "COLIBRI", "SYSTEM")
    def kernel_name(part):                      # the kernel turns all-capital names into lower case
        return part.lower() if part == part.upper() else part
    entries = []
    for sub in ("BIN", "CORE"):
        for root, _, files in os.walk(os.path.join(system, sub)):
            for f in sorted(files):
                full = os.path.join(root, f)
                rel = os.path.relpath(full, system).split(os.sep)
                entries.append(("/system/" + "/".join(kernel_name(p) for p in rel), full))
    entries.append(("/system/manifest.txt", os.path.join(system, "MANIFEST.TXT")))
    out = bytearray(b"CLBRESC1" + struct.pack("<I", len(entries)))
    for path, full in entries:
        data = open(full, "rb").read()
        p = path.encode()
        out += struct.pack("<H", len(p)) + p + struct.pack("<I", len(data)) + data
    with open(os.path.join(STICK, "EFI", "BOOT", "RESCUE.PAK"), "wb") as f:
        f.write(out)


def build_pi5(ctl, root_key):
    """The ARM64 kernel as a Linux-style "Image" (what the Pi 5 firmware and
    QEMU load), the files as an initramfs, and config.txt"""
    kernel = os.path.join(HERE, "kernel")
    arch_dir = os.path.join(kernel, "arch", "aarch64")
    out = os.path.join(BUILD, "aarch64")
    os.makedirs(out, exist_ok=True)
    obj = os.path.join(out, "lite.o")
    elf = os.path.join(out, "kernel.elf")
    image = os.path.join(out, "kernel_2712.img")
    run(A64_KERNEL_FLAGS + ["-c", "-o", obj, os.path.join(arch_dir, "all.c")])
    run([LLD, "-T", os.path.join(arch_dir, "kernel.ld"), "-pie", "--no-dynamic-linker", "-Bsymbolic",
         "-z", "norelro", "-z", "max-page-size=4096", "--no-undefined", "-o", elf, obj])
    run([sys.executable, os.path.join(HERE, "tools", "elf_image.py"), elf, image])

    # the files: what lies in \COLIBRI on a PC stick, as one cpio file
    root = os.path.join(out, "root")
    if os.path.isdir(root):
        shutil.rmtree(root)
    sdk = build_sdk("aarch64") + [build_bearssl("aarch64")]
    build_commands(sdk, "aarch64", os.path.join(root, "system", "bin"))
    for d in ("documents", "downloads"):
        os.makedirs(os.path.join(root, d), exist_ok=True)
    # the same system files as on a PC stick; inside boot.img they are covered by secure boot too
    system = os.path.join(root, "system")
    for src, dst in (("config/net.conf", "net.conf"), ("config/modem.conf", "modem.conf"),
                     ("config/sshd.conf", "ssh/sshd.conf"), ("config/control.conf", "control.conf"),
                     ("system/core/cacert.pem", "core/cacert.pem")):
        os.makedirs(os.path.dirname(os.path.join(system, dst)), exist_ok=True)
        shutil.copy(os.path.join(HERE, src), os.path.join(system, dst))
    # the signed list of programs (kernel/integrity.c checks it), as for the PC
    run([ctl, "manifest", root_key, root, os.path.join(HERE, "config", "integrity.conf"), release()])
    if os.path.exists(os.path.join(system, "MANIFEST.TXT")):     # older ctl: capitals
        os.replace(os.path.join(system, "MANIFEST.TXT"), os.path.join(system, "manifest.txt"))
    cpio = os.path.join(out, "colibri.cpio")
    run([sys.executable, os.path.join(HERE, "tools", "cpio.py"), root, cpio])

    if os.path.isdir(PI5_SD):
        shutil.rmtree(PI5_SD)
    os.makedirs(PI5_SD)
    shutil.copy(image, os.path.join(PI5_SD, "kernel_2712.img"))
    shutil.copy(cpio, os.path.join(PI5_SD, "colibri.cpio"))
    shutil.copy(os.path.join(arch_dir, "config.txt"), os.path.join(PI5_SD, "config.txt"))
    # the COLIBRI folder: only with it does the kernel write onto the SD card (fat.c),
    # the log goes to COLIBRI/SYSTEM/LOG.TXT
    os.makedirs(os.path.join(PI5_SD, "COLIBRI", "SYSTEM"))
    with open(os.path.join(PI5_SD, "COLIBRI", "README.TXT"), "w") as f:
        f.write("Colibri Lite saves into this folder: system/log.txt is the log of the last start\r\n"
                "(written 20 seconds after the start, then every minute).\r\n")
    # the Pi's device trees come from github.com/raspberrypi/firmware (boot/), kept outside git
    firmware = os.path.join(BUILD, "pi-firmware")
    dtbs = sorted(f for f in os.listdir(firmware) if f.startswith("bcm2712") and f.endswith(".dtb")) \
        if os.path.isdir(firmware) else []
    for f in dtbs:
        shutil.copy(os.path.join(firmware, f), os.path.join(PI5_SD, f))
    print("  Device tree " + (", ".join(dtbs) if dtbs else
                              "missing: put bcm2712-rpi-5-b.dtb into build.nosync/pi-firmware/ (docs/PI5.md)"))
    print("  Kernel     %d KB (ARM64 Image), files %d KB (initramfs)" %
          (os.path.getsize(image) >> 10, os.path.getsize(cpio) >> 10))
    print("Done.  " + os.path.relpath(PI5_SD, HERE) + "/")


def main():
    make_config()
    os.makedirs(BUILD, exist_ok=True)
    global _lock
    _lock = open(os.path.join(BUILD, "build.lock"), "w")
    fcntl.flock(_lock, fcntl.LOCK_EX)

    kernel = os.path.join(HERE, "kernel")
    font_data = os.path.join(kernel, "font_data.h")
    font_tool = os.path.join(HERE, "tools", "font.py")
    if not os.path.exists(font_data) or os.path.getmtime(font_tool) > os.path.getmtime(font_data):
        run([sys.executable, font_tool, font_data])

    # the operator's side of the control channel, for this Mac (ctl keygen / send / listen / manifest)
    host = os.path.join(HERE, "output", "host")
    ctl = os.path.join(host, "ctl")
    os.makedirs(host, exist_ok=True)
    run(["clang", "-O2", "-Wall", "-Wno-unused-function", "-I", os.path.join(HERE, "crypto"), "-o", ctl,
         os.path.join(HERE, "bin", "ctl.c"), os.path.join(HERE, "crypto", "monocypher.c"),
         os.path.join(HERE, "crypto", "monocypher-ed25519.c")])

    # the root key: its public half goes into the kernel, it signs the list of programs.
    # Your own: COLIBRI_ROOT_KEY=/path/to/NAME.key. Without one, a key for this computer is made
    # once in keys.nosync/ (never in git; whoever has it can make programs the device runs).
    root_key = os.environ.get("COLIBRI_ROOT_KEY") or os.path.join(HERE, "keys.nosync", "root.key")
    if not os.path.exists(root_key):
        if os.environ.get("COLIBRI_ROOT_KEY"):
            sys.exit("  COLIBRI_ROOT_KEY: no such file " + root_key)
        os.makedirs(os.path.dirname(root_key), exist_ok=True)
        subprocess.run([ctl, "keygen", "root"], cwd=os.path.dirname(root_key), check=True, stdout=subprocess.DEVNULL)
        print("  Root key     made: " + os.path.relpath(root_key, HERE) + "  (keep it secret, keep a copy)")
    pub = subprocess.run([ctl, "rootpub", root_key], check=True, capture_output=True, text=True).stdout.strip()
    if len(pub) != 64:
        sys.exit("  cannot read the root key " + root_key)
    header = "/* made by build.py: the root key's public half -- only programs it signed run */\n" \
             "static const u8 integrity_root_pub[32] = {" + ", ".join("0x" + pub[i:i + 2] for i in range(0, 64, 2)) + "};\n"
    rk = os.path.join(kernel, "rootkey_data.h")
    if not os.path.exists(rk) or open(rk).read() != header:
        open(rk, "w").write(header)


    if sys.argv[1:] in (["pi5"], ["arm64"], ["aarch64"]):
        build_pi5(ctl, root_key)
        return
    if sys.argv[1:]:
        sys.exit("Usage: python3 build.py [pi5]")

    obj = os.path.join(BUILD, "lite.obj")
    efi = os.path.join(BUILD, "BOOTX64.EFI")
    syms = os.path.join(BUILD, "kernel.sym")
    run(KERNEL_FLAGS + ["-c", "-o", obj, os.path.join(kernel, "all.c")])
    run([sys.executable, os.path.join(HERE, "tools", "pe_link.py"), obj, efi, "efi_main", syms])

    sdk = build_sdk() + [build_bearssl()]
    build_commands(sdk)
    os.makedirs(os.path.join(STICK, "EFI", "BOOT"), exist_ok=True)
    shutil.copy(efi, os.path.join(STICK, "EFI", "BOOT", "BOOTX64.EFI"))
    os.makedirs(os.path.join(STICK, "COLIBRI", "SYSTEM"), exist_ok=True)
    shutil.copy(syms, os.path.join(STICK, "COLIBRI", "SYSTEM", "KERNEL.SYM"))
    shutil.copy(os.path.join(HERE, "config", "net.conf"), os.path.join(STICK, "COLIBRI", "SYSTEM", "NET.CONF"))
    os.makedirs(os.path.join(STICK, "COLIBRI", "SYSTEM", "SSH"), exist_ok=True)
    shutil.copy(os.path.join(HERE, "config", "sshd.conf"), os.path.join(STICK, "COLIBRI", "SYSTEM", "SSH", "SSHD.CONF"))
    shutil.copy(os.path.join(HERE, "config", "modem.conf"), os.path.join(STICK, "COLIBRI", "SYSTEM", "MODEM.CONF"))
    shutil.copy(os.path.join(HERE, "config", "control.conf"), os.path.join(STICK, "COLIBRI", "SYSTEM", "CONTROL.CONF"))
    # the trusted authorities for https (Mozilla's list, from curl.se/ca); in CORE, so it is signed
    os.makedirs(os.path.join(STICK, "COLIBRI", "SYSTEM", "CORE"), exist_ok=True)
    shutil.copy(os.path.join(HERE, "system", "core", "cacert.pem"), os.path.join(STICK, "COLIBRI", "SYSTEM", "CORE", "CACERT.PEM"))
    for d in ("DOCUMENTS", "DOWNLOADS"):
        os.makedirs(os.path.join(STICK, "COLIBRI", d), exist_ok=True)
    # the signed list of programs (kernel/integrity.c checks it)
    run([ctl, "manifest", root_key, os.path.join(STICK, "COLIBRI"), os.path.join(HERE, "config", "integrity.conf"), release()])
    build_rescue_pack()
    print("  For the Mac  output/host/ctl  (the control channel, operator side)")
    print("Done.  " + os.path.relpath(STICK, HERE) + "/")


if __name__ == "__main__":
    main()
