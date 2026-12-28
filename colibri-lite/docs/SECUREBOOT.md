# Colibri Lite -- secure boot (Raspberry Pi 5 / Compute Module 5)

Building block 3 of 3. Block 1 (signed programs, `INTEGRITY.md`) makes sure the kernel runs
only programs on the signed list; block 2 (the vault, `VAULT.md`) keeps the data unreadable
off the device. Both trust the kernel. Secure boot makes sure **the kernel itself** is ours:
the chip starts nothing that was not signed with the customer's boot key.

## The chain of trust

```
chip (OTP)         fingerprint of the boot key, burned in once            <- cannot be changed
  |  checks
bootloader         EEPROM: settings signed, firmware counter-signed       <- secureboot/boot.conf
  |  checks
boot.img           kernel + programs + config.txt, signed (boot.sig)       <- tools/secureboot.py
  |  the kernel holds the Colibri root key (Ed25519) and checks
/system/manifest   signed list: every program and system file              <- INTEGRITY.md
  |  
data               encrypted in the vault                                  <- VAULT.md
```

Change one byte anywhere in this chain and the device refuses to start it (bootloader,
boot.img) or locks down (programs, system files).

## Two keys -- keep them apart

| Key | What | Made with | Where |
|---|---|---|---|
| boot key | RSA-2048 (Raspberry Pi's format); signs bootloader settings and boot.img | `tools/secureboot.py keygen` | offline; or a hardware key (below) |
| root key | Ed25519; signs the program list (block 1) | `build.py` (first build) | `keys.nosync/root.key`, offline |

Each customer makes **their own** keys. Never hand a key on in a ZIP or an image. Whoever
has the boot key can make a system the devices start; whoever loses it can never give
burned devices a new system (they keep running the old one).

## Steps

### 1. The boot key (once per customer)

```bash
python3 tools/secureboot.py keygen keys.nosync/boot
```

Makes `boot-private.pem` (secret, readable only by you) and `boot-public.pem`. It refuses to
overwrite an existing key. Put a copy of the private key on a USB stick in a safe.

**Hardware key instead of a file:** every signing step also takes `-H WRAPPER` instead of
`-k KEY`: a script that is called as `WRAPPER -a rsa2048-sha256 FILE` and prints the
PKCS#1 v1.5 signature in hex -- the same interface as Raspberry Pi's own tools, so one
wrapper (e.g. for a YubiKey/Nitrokey via PKCS#11) serves both.

### 2. Build the Pi version

```bash
python3 build.py pi5          # -> output/Pi5-SD/ (kernel_2712.img, colibri.cpio, config.txt, DTBs, COLIBRI/)
```

### 3. The signed card

```bash
python3 tools/secureboot.py card output/Pi5-SD /Volumes/CARD -k keys.nosync/boot/boot-private.pem
```

`/Volumes/CARD` is the SD card (FAT32). It gets:

| File | |
|---|---|
| `boot.img` | a FAT image with everything the firmware loads (no partition table, like `rpi-make-boot-image`) |
| `boot.sig` | SHA-256, time, RSA signature -- byte for byte the format of `rpi-eeprom-digest` |
| `config.txt` | one line: `boot_ramdisk=1` ("start from boot.img") |
| `COLIBRI/` | the data, if not there yet (an existing one is kept) |

Loose kernel files from an older unsigned card are removed: they would be a second way in.
The tool checks its own signature before it says "ready". Single steps:
`secureboot.py image`, `sign`, `verify` (see `secureboot.py --help`).

### 4. Test -- without burning anything

Any Raspberry Pi 5 starts this card the same way a burned one will (`boot_ramdisk=1`
makes the bootloader unpack boot.img and start from it). The signature is not enforced yet,
but everything else is exactly as later: if Colibri starts from this card, it will start on a
burned device. **Unlike the Pi 4, the Pi 5 cannot test a signed bootloader without burning
the key** (Raspberry Pi's own note): a signed EEPROM on an unburned chip does not start at all.

### 5. Burn -- only on finished devices. IRREVERSIBLE.

Needs a Linux computer (or WSL), Raspberry Pi's [usbboot](https://github.com/raspberrypi/usbboot)
with its submodules, OpenSSL, `xxd`, `python3-pycryptodome`, and a USB cable.

1. Copy `secureboot/boot.conf` to `usbboot/secure-boot-recovery5/boot.conf` (Colibri's
   bootloader settings: start only from SD/eMMC, no self-update).
2. Sign the bootloader settings and counter-sign the firmware:
   `cd secure-boot-recovery5 && ../tools/update-pieeprom.sh -f -k /path/boot-private.pem`
   (with a hardware key: `-f -H wrapper -p boot-public.pem`).
3. Copy `secureboot/recovery-config.txt` to `secure-boot-recovery5/config.txt` and remove the
   `#` before `program_pubkey=1`. Optional, after that: `program_jtag_lock=1`.
4. Device into USB boot mode: CM5 -- fit the nRPIBOOT jumper on the IO board; Pi 5 -- hold the
   power button while connecting power. Then:
   `mkdir -p metadata && ../rpiboot -d . -j metadata`
5. Keep `metadata/*.json`: `CUSTOMER_KEY_HASH` must be the same on every device of the
   customer; `SECURE_BOOT_PROVISION: success` says the key is in the chip.
6. Remove the jumper, put in the signed card (step 3), start. On the debug port (3-pin
   connector, 115200 baud) the bootloader writes `rsa-verify pass` for the settings and for
   boot.img.

From now on the device starts only a boot.img signed with this boot key, and takes a new
bootloader only through `rpiboot` and signed -- for that, `update-pieeprom.sh -fr`
(recovery.bin must then be counter-signed too).

### 6. Updates

A new Colibri version: build, then step 3 again with the same key. The old card's `COLIBRI/`
(accounts, settings, vault) stays. Nothing has to be burned again.

## What it does not protect against

- someone with the boot key (or the root key) -- guard them, use a hardware key
- reading the memory of a running device (cold boot, probes on the board): the vault's key
  is in memory while the device is open; a lockdown seals the vault
- a device that was never burned: then step 4's card starts, but so would any other

## Not yet

- Colibri does not yet read the chip itself to report "secure boot on / off" in `ctl status`
  (comes with the Pi port: the same OTP access as the vault's chip key).
- PCs (x86): UEFI secure boot is not set up. It would need the customer's own keys enrolled
  in each PC's firmware; the target devices are the Pi 5 / CM5.
