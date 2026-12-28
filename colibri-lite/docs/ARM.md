# Arming a device (scharf stellen)

While you build and test, a Colibri Lite device is open: you can try programs, sign extra
ones with `ctl sign`, use test settings. **Armed**, it runs only what is in its signed list
and nothing new can be added on the device -- and the stick opens only in that one device.

Arming has three parts. Two of them are **forever** -- only on finished devices, never on
a test Pi.

| Part | What it does | Where | Can it be undone? |
|---|---|---|---|
| 1. The armed version | only the programs in the signed list run; no `ctl sign` extras, no `unknown_program allow` | `tools/arm.py card` on the Mac | yes (a new card) |
| 2. Secure boot | the chip starts only a boot image signed with your boot key | Raspberry Pi's tools, docs/SECUREBOOT.md step 5 | **no -- forever** |
| 3. The chip secret | a random secret burned into the chip; the vault opens only with it | `sudo arm chip` on the device | **no -- forever** |

Without 2, someone can put a different system on the card. Without 3, someone can move
the card into another Pi and try there. With all three, the device starts only your
signed system, and your data opens only in this device.

## Step by step

1. **Check the settings.**
   ```bash
   python3 tools/arm.py check
   ```
   BLOCKED lines must be fixed (e.g. `policy vault off`). Notes are fine if you mean them
   (e.g. `crash_program` is empty). An armed device always switches off: the F8 emergency
   console, the reset (`reset`), the kernel modules, and changing the firewall with sudo
   (only netd sets the network). Too many wrong passwords start a lockdown. Every lockdown
   is counted in the chip (`chip_counter`), so an old copy of the card no longer opens.
   `sudo arm chip` works only at the device: not over SSH, not as an owner's command.
   Everything is set in the code (`config/*.conf`) -- an armed device takes no settings
   from outside.

2. **The boot key** (once per customer, keep it offline):
   ```bash
   python3 tools/secureboot.py keygen keys.nosync/boot
   ```

3. **The armed card** (the SD card or eMMC's top folder):
   ```bash
   python3 tools/arm.py card /Volumes/CARD -k keys.nosync/boot/boot-private.pem
   ```
   It builds the Pi version with `armed = 1`, makes `boot.img`, signs it, checks the
   signature. The next normal `build.py` is a test version again.

4. **Burn the boot key into the chip** -- docs/SECUREBOOT.md step 5 (needs a Linux
   computer and Raspberry Pi's `usbboot`). **Forever.**

5. **Start the device with the card**, sign in at the device (not over SSH), and:
   ```
   sudo arm chip
   ```
   It asks twice (`yes`, then `BURN`). **Forever.** Then restart. The vault now opens
   with the chip, and the plain setup key is deleted.

6. **Check:** `arm` shows every line green.

## What `arm` shows

```
Arming (docs/ARM.md)
  this version           armed: only the signed programs, nothing new
  chip secret            burned (OTP)
  vault                  opens only on this chip
  emergency console      on (F8)
```

## Updates

Build, then `tools/arm.py card` again with the same boot key. Accounts, settings and the
vault on the card stay. Nothing is burned again.

## Lose the boot key, lose the updates

A burned device starts only what that key signed. Keep two copies offline (or use a
hardware key, docs/SECUREBOOT.md). Whoever has the key can give the devices a new system.
