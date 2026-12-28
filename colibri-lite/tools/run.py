#!/usr/bin/env python3
"""
Start Colibri OS in the emulator (QEMU).

    python3 tools/run.py                with a window, to try it out
    python3 tools/run.py script.txt     without a window, following a script
    COLIBRI_RETINA=1 python3 tools/run.py ...   screen with 2560 x 1600 pixels (Retina)
    COLIBRI_USB=1 python3 tools/run.py ...      keyboard and mouse over USB
    COLIBRI_DISK=stick.img python3 tools/run.py ...   a real (writable) FAT32 stick image instead of output/USB-Stick
    COLIBRI_ARCH=pi5 python3 tools/run.py ...         the ARM64 build (python3 build.py pi5) in QEMU "virt":
                                                     Cortex-A76 like the Pi 5, GIC-400, started at EL2;
                                                     the keys go through the serial port (window mode:
                                                     type into this terminal)
    COLIBRI_ARCH=pi5 COLIBRI_DTB=bcm2711-rpi-4-b.dtb ...   instead a Raspberry Pi 4 ("raspi4b") with the
                                                     official device tree: tests the VideoCore mailbox screen
                                                     (+ COLIBRI_SD=sd.img: an SD card, tools/stick_image.py --sd)

QEMU emulates a real PC (CPU, memory, screen, PS/2, USB). The folder
output/USB-Stick acts as the USB stick.

Script: one line per step, "milliseconds command ...", e.g.
    3000 shot /tmp/a.png        save a screenshot
    3500 type Hello             type text (German keyboard layout)
    3600 key f9                 press a key (QEMU key name)
    3700 mouse 40 -20           move the mouse (relative)
    3800 click                  left click
    3900 wheel 3                scroll (positive = down)
    4000 monitor set_link net0 off   a QEMU monitor command (here: pull the network cable)
COLIBRI_SERIALS="tcp:127.0.0.1:5602 tcp:127.0.0.1:5603" adds COM2, COM3 (e.g. tools/fake_modem.py)
COLIBRI_CHIP=secret.bin gives the vault a pretend chip secret (like a Raspberry Pi 5's OTP)
    9000 end
The kernel log (serial port) is printed afterwards. In window mode it is
in build.nosync/kernel-log.txt
With COLIBRI_ARCH=pi5, "type" and "key" go to the serial port -- with
COLIBRI_USB=1 to a USB keyboard instead (key names for the serial port:
ret, backspace, tab, esc, up, down, left, right, ctrl-c, ctrl-d ...).
"""

import os
import socket
import subprocess
import sys
import time

HERE = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
STICK = os.path.join(HERE, "output", "USB-Stick")
BUILD = os.path.join(HERE, "build.nosync")
QEMU = "/opt/homebrew/bin/qemu-system-x86_64"
FIRMWARE = "/opt/homebrew/share/qemu/edk2-x86_64-code.fd"
QEMU_ARM = "/opt/homebrew/bin/qemu-system-aarch64"
PI5_SD = os.path.join(HERE, "output", "Pi5-SD")
SERIAL_KEYS = {"ret": "\r", "kp_enter": "\r", "backspace": "\x7f", "tab": "\t", "esc": "\x1b", "spc": " ",
               "up": "\x1b[A", "down": "\x1b[B", "right": "\x1b[C", "left": "\x1b[D",
               "home": "\x1b[H", "end": "\x1b[F", "delete": "\x1b[3~", "pgup": "\x1b[5~", "pgdn": "\x1b[6~"}


def serial_key(name):
    """a QEMU key name as the bytes a terminal would send"""
    if name in SERIAL_KEYS:
        return SERIAL_KEYS[name]
    if name.startswith("ctrl-") and len(name) == 6:
        return chr(ord(name[5].lower()) - ord("a") + 1)
    return name if len(name) == 1 else ""


def arm_command(sock, serial_sock, log, script):
    """QEMU "virt" as close to a Pi 5 as it gets: Cortex-A76, GIC-400 (GICv2),
    started at EL2 with a device tree; the screen is ramfb"""
    el2 = "off" if os.environ.get("COLIBRI_EL1") else "on"      # COLIBRI_EL1=1: start at EL1 (no EL2)
    cmd = [QEMU_ARM, "-machine", "virt,gic-version=2,virtualization=" + el2, "-cpu", "cortex-a76",
           "-m", os.environ.get("COLIBRI_MEM", "2G"),
           "-kernel", os.path.join(PI5_SD, "kernel_2712.img"),
           "-initrd", os.path.join(PI5_SD, "colibri.cpio"),
           "-device", "ramfb", "-monitor", "unix:%s,server,nowait" % sock, "-no-reboot"]
    if os.environ.get("COLIBRI_DTB"):                          # a Raspberry Pi 4 in QEMU: mailbox screen, Pi device tree
        cmd = [QEMU_ARM, "-machine", "raspi4b", "-dtb", os.environ["COLIBRI_DTB"],
               "-kernel", os.path.join(PI5_SD, "kernel_2712.img"),
               "-initrd", os.path.join(PI5_SD, "colibri.cpio"),
               "-monitor", "unix:%s,server,nowait" % sock, "-no-reboot"]
        if os.environ.get("COLIBRI_SD"):                       # an SD card image (tools/stick_image.py --sd)
            cmd += ["-drive", "if=sd,format=raw,file=" + os.environ["COLIBRI_SD"]]
    if os.environ.get("COLIBRI_USB") and not os.environ.get("COLIBRI_DTB"):
        # a USB keyboard on an xHCI on QEMU's PCIe (our usb.c, found by rp1.c); keys then go there
        cmd += ["-device", "qemu-xhci", "-device", "usb-kbd"]
        if os.environ.get("COLIBRI_SD"):                       # the card image as a USB stick (a Pi 5 without SD card)
            cmd += ["-drive", "if=none,id=stick,format=raw,file=" + os.environ["COLIBRI_SD"], "-device", "usb-storage,drive=stick"]
    if os.environ.get("COLIBRI_APPEND"):                       # the command line (Pi: cmdline.txt), e.g. crashtest
        cmd += ["-append", os.environ["COLIBRI_APPEND"]]
    if script:
        cmd += ["-chardev", "socket,id=ser0,path=%s,server=on,wait=off,logfile=%s" % (serial_sock, log),
                "-serial", "chardev:ser0", "-display", "none"]
    else:
        cmd += ["-serial", "stdio"]
    return cmd

# map the German layout onto US keys (QEMU thinks in US keys)
KEYS = {" ": "spc", "\n": "ret", ".": "dot", ",": "comma", "-": "slash", "z": "y", "y": "z",
        "Z": "shift-y", "Y": "shift-z", "/": "shift-7", ">": "shift-less", "<": "less",
        '"': "shift-2", ":": "shift-dot", ";": "shift-comma", "+": "bracket_right",
        "*": "shift-bracket_right", "=": "shift-0", "_": "shift-slash", "(": "shift-8",
        ")": "shift-9", "!": "shift-1", "?": "shift-minus", "%": "shift-5", "&": "shift-6",
        "#": "backslash", "'": "shift-backslash", "|": "alt_r-less", "@": "alt_r-q", "$": "shift-4"}


def key_for(c):
    if c in KEYS:
        return KEYS[c]
    if c.isupper():
        return "shift-" + key_for(c.lower())
    return c


def main():
    script = sys.argv[1] if len(sys.argv) > 1 else None
    sock = "/tmp/colibri-%d.sock" % os.getpid()   # short path (macOS allows max. 104 chars)
    # with a script: own log file, so several tests can run at the same time
    log = os.path.join(BUILD, "kernel-log-%d.txt" % os.getpid() if script else "kernel-log.txt")
    os.makedirs(BUILD, exist_ok=True)
    if os.path.exists(sock):
        os.remove(sock)
    arm = os.environ.get("COLIBRI_ARCH", "") in ("pi5", "arm64", "aarch64")
    serial_sock = "/tmp/colibri-%d-serial.sock" % os.getpid()
    cmd = [QEMU, "-machine", "q35", "-m", "2G", "-cpu", "max",
           "-drive", "if=pflash,format=raw,readonly=on,file=" + FIRMWARE,
           "-drive", ("if=none,id=stick,format=raw,file=" + os.environ["COLIBRI_DISK"]) if os.environ.get("COLIBRI_DISK")
                     else "if=none,id=stick,format=raw,readonly=on,file=fat:" + STICK,
           "-device", "qemu-xhci", "-device", "usb-storage,drive=stick",
           "-serial", "file:" + log, "-monitor", "unix:%s,server,nowait" % sock,
           "-no-reboot",
           # network: an Intel card connected to the Mac's internet (DHCP 10.0.2.15, router 10.0.2.2, DNS 10.0.2.3)
           "-netdev", "user,id=net0" + "".join(",hostfwd=" + f for f in os.environ.get("COLIBRI_FWD", "").split() if f),
           "-device", os.environ.get("COLIBRI_NIC", "e1000e") + ",netdev=net0"]
    for s in os.environ.get("COLIBRI_SERIALS", "").split():      # COM2, COM3, ... (COM1 is the log)
        cmd += ["-serial", s]   # COLIBRI_FWD="tcp::5555-:7000": Mac port 5555 -> Colibri 7000
    if os.environ.get("COLIBRI_CHIP"):     # a pretend chip secret for the vault (a file, 16-64 bytes)
        cmd += ["-fw_cfg", "name=opt/colibri/chip,file=" + os.environ["COLIBRI_CHIP"]]
    if os.environ.get("COLIBRI_PCAP"):     # record all network packets (open with Wireshark / tcpdump -r)
        cmd += ["-object", "filter-dump,id=dump0,netdev=net0,file=" + os.environ["COLIBRI_PCAP"]]
    if os.environ.get("COLIBRI_USB"):
        # keyboard and mouse over USB (our own xHCI driver) instead of PS/2
        cmd += ["-device", "usb-kbd,id=usbkbd", "-device", "usb-mouse,id=usbmouse"]
    if os.environ.get("COLIBRI_HUB"):    # keyboard + mouse behind a USB hub (like a monitor or front panel)
        cmd += ["-device", "usb-hub,port=2", "-device", "usb-kbd,id=hubkbd,port=2.1", "-device", "usb-mouse,id=hubmouse,port=2.2"]
    if os.environ.get("COLIBRI_RETINA"):
        # a big screen: the graphics card tells the firmware 2560 x 1600 (EDID)
        cmd += ["-vga", "none", "-device", "VGA,edid=on,xres=2560,yres=1600,vgamem_mb=64"]
    if script:
        cmd += ["-display", "none"]
    if arm:
        cmd = arm_command(sock, serial_sock, log, script)
    p = subprocess.Popen(cmd)
    if not script:
        p.wait()
        return
    m = socket.socket(socket.AF_UNIX)
    for _ in range(100):
        try:
            m.connect(sock)
            break
        except OSError:
            if p.poll() is not None:
                sys.exit("QEMU did not start.")
            time.sleep(0.1)

    ser = None
    if arm and not os.environ.get("COLIBRI_USB"):                               # the keys go in through the serial port
        ser = socket.socket(socket.AF_UNIX)
        for _ in range(100):
            try:
                ser.connect(serial_sock)
                break
            except OSError:
                time.sleep(0.1)

    def serial(text):
        try:
            ser.sendall(text.encode())
        except OSError:
            pass

    def monitor(text):
        if p.poll() is not None:
            return                      # the PC was switched off
        try:
            m.sendall((text + "\n").encode())
        except OSError:
            return
        time.sleep(0.05)
        try:
            m.setblocking(False)
            got = m.recv(65536)
            if os.environ.get("COLIBRI_MONLOG"):       # keep QEMU's answers (e.g. "info registers")
                open(os.environ["COLIBRI_MONLOG"], "ab").write(got)
        except BlockingIOError:
            pass
        m.setblocking(True)

    start = time.time()
    for line in open(script):
        line = line.strip()
        if not line or line.startswith("#"):
            continue
        ms, what, *rest = line.split(None, 2) + [""]
        while (time.time() - start) * 1000 < int(ms):
            time.sleep(0.01)
        arg = rest[0] if rest else ""
        if what == "shot":
            ppm = arg + ".ppm"
            monitor("screendump " + ppm)
            time.sleep(0.4)
            from PIL import Image
            Image.open(ppm).save(arg)
            os.remove(ppm)
            print("[%6d ms] shot %s" % (int(ms), arg))
        elif what == "type" and ser:
            for c in arg:
                serial(c)
                time.sleep(0.01)
        elif what == "key" and ser:
            serial(serial_key(arg))
        elif what == "type":
            for c in arg:                 # about as fast as a quick person (QEMU drops keys otherwise)
                monitor("sendkey " + key_for(c))
                time.sleep(0.03)
        elif what == "key":
            monitor("sendkey " + arg)
        elif what == "monitor":
            monitor(arg)
            print("[%6d ms] monitor %s" % (int(ms), arg))
        elif what == "mouse":
            dx, dy = arg.split()
            monitor("mouse_move %s %s" % (dx, dy))
        elif what == "monitor":           # any QEMU monitor command, e.g. device_add usb-kbd,id=k2
            monitor(rest[0] if rest else "")
        elif what == "wheel":
            monitor("mouse_move 0 0 %d" % int(arg))
        elif what == "click":
            monitor("mouse_button 1")
            monitor("mouse_button 0")
        elif what == "down":              # hold the left button (drag with "mouse", then "up")
            monitor("mouse_button 1")
        elif what == "up":
            monitor("mouse_button 0")
        elif what == "rclick":
            monitor("mouse_button 2")
            monitor("mouse_button 0")
        elif what == "end":
            break
        else:
            print("unknown script command:", what)
    if p.poll() is not None:
        print("(QEMU has ended: the PC switched itself off)")
    monitor("quit")
    p.wait(timeout=10)
    if ser:
        ser.close()
        if os.path.exists(serial_sock):
            os.remove(serial_sock)
    print(open(log, errors="replace").read())
    os.remove(log)


if __name__ == "__main__":
    main()
