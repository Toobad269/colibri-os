#!/usr/bin/env python3
"""Colibri Lite -- arm: make the version for FINISHED devices (docs/ARM.md).

    arm.py check                     what is set for arming, and what is still a test setting
    arm.py card DEST -k BOOTKEY      build the armed Pi version and write the signed card to DEST
                                     (DEST: the SD card's or stick's top folder)

Armed means: only the programs in the signed list run, nothing new can be added on the
device, the vault uses the chip. arm.py never burns anything: the boot key goes into the
chip with Raspberry Pi's tools (docs/SECUREBOOT.md step 5), the chip secret with
"sudo arm chip" on the device. Both are FOREVER -- only on finished devices.
"""
import os, re, subprocess, sys

HERE = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))


def conf(path):
    out = {}
    for raw in open(os.path.join(HERE, path)):
        line = raw.split("#")[0].strip()
        if "=" in line:
            k, _, v = (x.strip() for x in line.partition("="))
            out[k] = v
        elif line:
            w = line.split()
            out[" ".join(w[:-1])] = w[-1]
    return out


def check():
    """test settings that should not go onto a finished device: (warnings, blockers)"""
    c, i = conf("config/colibri.conf"), conf("config/integrity.conf")
    warn, block = [], []
    if i.get("policy unknown_program") == "allow":
        block.append("config/integrity.conf: policy unknown_program allow (any program runs)")
    if i.get("policy vault") == "off":
        block.append("config/integrity.conf: policy vault off (nothing encrypted)")
    if i.get("policy vault_chip") == "ignore":
        warn.append("config/integrity.conf: policy vault_chip ignore (the owners open the vault after every start)")
    if c.get("keyboard_check_every_start") == "0":
        warn.append("config/colibri.conf: keyboard_check_every_start = 0")
    if c.get("rescue_console") == "1":
        warn.append("config/colibri.conf: rescue_console = 1 -- an armed device switches the F8 console off anyway")
    if c.get("chip_counter") == "0":
        warn.append("config/colibri.conf: chip_counter = 0 (an old copy of the card can undo a lockdown)")
    owners = re.findall(r"^\s*owner\s", open(os.path.join(HERE, "config/control.conf")).read(), re.M)
    if not owners:
        block.append("config/control.conf: no owner lines -- nobody could ever unlock a lockdown or send a command")
    if c.get("crash_program", '""') == '""':
        warn.append("config/colibri.conf: crash_program is empty (crash reports stay on the device)")
    for k in ("rescue_wait_minutes", "rescue_hold_seconds"):
        if k in c and int(c[k]) < 5:
            warn.append("config/colibri.conf: %s = %s (short)" % (k, c[k]))
    if re.search(r"^\s*signer\s", open(os.path.join(HERE, "config/integrity.conf")).read(), re.M):
        warn.append("config/integrity.conf: signer lines -- an armed device ignores them (no extra programs)")
    return warn, block


def main(argv):
    if len(argv) < 2 or argv[1] in ("-h", "--help", "help"):
        print(__doc__)
        return 0
    warn, block = check()
    for w in warn:
        print("  note:    " + w)
    for b in block:
        print("  BLOCKED: " + b)
    if argv[1] == "check":
        print("  ready to arm" if not block else "  not ready: fix the BLOCKED lines")
        return 1 if block else 0
    if argv[1] != "card" or len(argv) < 5 or argv[3] not in ("-k", "-H"):
        sys.exit("arm.py card DEST -k BOOTKEY   (or -H WRAPPER, see docs/SECUREBOOT.md)")
    if block:
        sys.exit("  not armed: fix the BLOCKED lines first")
    dest = argv[2]
    if not os.path.isdir(dest):
        sys.exit("  no folder " + dest)
    env = dict(os.environ, COLIBRI_ARMED="1")
    r = subprocess.run([sys.executable, os.path.join(HERE, "build.py"), "pi5"], env=env)
    try:
        if r.returncode:
            return r.returncode
        r = subprocess.run([sys.executable, os.path.join(HERE, "tools", "secureboot.py"), "card",
                            os.path.join(HERE, "output", "Pi5-SD"), dest] + argv[3:])
        if r.returncode:
            return r.returncode
    finally:
        # the next normal build is a test build again
        subprocess.run([sys.executable, "-c", "import sys; sys.path.insert(0, %r); import build; build.make_config()" % HERE])
    print("\n  Armed card ready in %s.\n  Next, on each FINISHED device (FOREVER):\n"
          "    1. burn the boot key: docs/SECUREBOOT.md step 5\n"
          "    2. start it with this card, sign in, then: sudo arm chip\n"
          "    3. restart, then: arm   (everything green)" % dest)
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
