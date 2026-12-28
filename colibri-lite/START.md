# Colibri Lite -- start here

A small, text-only, security-first operating system for the Raspberry Pi 5 / Compute
Module 5 and for PCs. Written from scratch in C, no Linux underneath, open source (MIT).

## What you need (on a Mac)

| | Install |
|---|---|
| Python 3 | comes with the Xcode command line tools |
| clang | `xcode-select --install` |
| ld.lld | `brew install lld` |
| OpenSSL (secure boot) | `brew install openssl` |
| QEMU (test machine, optional) | `brew install qemu` |
| Pi 5 device trees | `bcm2712-rpi-5-b.dtb`, `bcm2712-rpi-cm5-cm5io.dtb` from github.com/raspberrypi/firmware (boot/) into `build.nosync/pi-firmware/` |

On Linux the build works the same with clang and lld; only `tools/secureboot.py image`
needs macOS (on Linux: Raspberry Pi's `rpi-make-boot-image`).

## First build

```bash
python3 build.py pi5        # Raspberry Pi 5  -> output/Pi5-SD/
python3 build.py            # PC (UEFI)       -> output/USB-Stick/
```

The first build makes your **root key** (`keys.nosync/root.key`): it signs the list of
programs. Keep it secret and keep a copy. It is never in this ZIP.

Put it on a stick or SD card (macOS or Linux):

```bash
python3 tools/flash.py               # which sticks and cards are there
python3 tools/flash.py pi5           # erase one, put the Pi 5 version on it (asks twice)
python3 tools/flash.py pc            # the PC version (UEFI)
python3 tools/flash.py pi5 --update  # a new version onto a Colibri stick, keeping its data
```

Or by hand: copy everything in `output/Pi5-SD/` (or `output/USB-Stick/`) onto a FAT32 stick.

Try it without hardware: `COLIBRI_ARCH=pi5 python3 tools/run.py` (QEMU).

## Make it yours -- everything is set in the code

| File | What |
|---|---|
| `config/colibri.conf` | the system: lockdown rules, timers, keyboard check, fan, crash reports, clock, emergency console |
| `config/net.conf` | network: addresses, DNS, time servers, firewall (`allow`/`deny`) |
| `config/integrity.conf` | which programs may run, the vault |
| `system/` | files that go onto the device (SSH, modem, ...) |

An armed device takes no settings from outside: change the file, build, sign.

**Before you use it where it matters, read [SECURITY.md](SECURITY.md)** -- what it protects and
what it does not (one gap only hardware can close).

## The guides (docs/)

| | |
|---|---|
| PROGRAMS.md | your own programs in C, `tools/program.py` |
| EXTENDING.md | where everything is in the code, how to add commands and services |
| ARM.md | arming a finished device |
| SECUREBOOT.md | the boot key, the signed card, burning it into the chip |
| VAULT.md | the encrypted storage |
| INTEGRITY.md | the signed list of programs |
| CONTROL.md | the control channel: commands from anywhere, signed |
| UNLOCK.md | unlocking a lockdown remotely (you program the rules) |
| REMOTE.md | reaching the device from anywhere: cable/VPN, private APN, a normal SIM |
| SENSORS.md | your sensors: pins, I2C, lockdown, values in the reports |
| CRASH.md | crash reports and where they go |
| MODEM.md | SIM / LTE modems, serial ports |
| PI5.md | the Raspberry Pi 5 port: what works, how to make a card |

## Status (honest)

Tested on a real Raspberry Pi 5: start, screen, USB keyboard, Ethernet (DHCP), the
power button, lockdown. Built but **not yet tested on real hardware**: temperature and
fan, the chip secret (`arm chip`), the crash report restart, holding F8. No WiFi on the
Pi (by design). Secure boot burning follows Raspberry Pi's official steps but was never
done on a device here.
