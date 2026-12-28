# Colibri Lite -- versions

Four numbers, `A.B.C.D`:

* **D** -- small changes (fixes, a new option). After 9 the next step raises C instead.
* **C** -- medium changes (a new command, a new driver).
* **B** -- big changes (a new part of the system, a security round).
* **A** -- stays 0 until the first real release.

`VERSION` and `kernel/base.h` carry the number; `uptime` and crash reports show it.

## 0.15.5.8 -- 28 Dec 2026

Fifth review, a security update. **Update devices with a modem first, and every device before
`sudo arm chip`.**

* **Mobile data** (high): a much too long PPP request from the network side could write past a buffer
  in the modem service. Every option is checked for room now (`tests/ppp_test.py`).
* **A chip added later** (high, found while testing): the device took its own control key, which
  was plain until then, for a planted file, locked down and could not be opened again, not even by
  its owners. Now those files are locked with the chip at that start.
* **The plain setup key** never stands next to a chip slot in `vault.key`, not even for one save, and
  one that was left there is removed at the next start.
* **Older copies of SSH key lists** (`authorized_keys`) no longer open: a key taken out does not come
  back with an old copy of the file from the card, also not after the list was deleted.
* `lock_after_bad` counts only messages in an owner's name with a wrong signature: rubbish sent to
  the port can no longer lock the device.
* Emergency console: keys stay hidden also through paths like `/system/./users.key`; what was shown
  after the password is wiped before the console opens again.
* TCP: a broken option at the end of a header is not read past its end.

## 0.15.5.7 -- 13 Dec 2026

Fourth review (3 small):

* S1: after the owners open a vault whose accounts file was gone, nobody at the device can make
  an account; the owners make the first one over the control line (`users first NAME PASSWORD`).
* The old carry-over that made a first account by itself never makes one without a password.
* Passwords: at least 12 characters by default (R1, SECURITY.md).

## 0.15.5.4 -- 13 Dec 2026

Reachable from anywhere, sensors, flashing (4 medium, 4 small):

* **Control over a normal SIM** (medium): `via PORT` in the device file -- the device reports
  out, `ctl` answers through the operator's NAT. Commands, lock and unlock work that way.
* **Header pins and I2C** on the Pi 5 (medium): `c_gpio_*`, `c_i2c` for services and sudo, only
  the pins in config/colibri.conf (`gpio_pins`, `i2c_pins`); commands `gpio` and `i2c`.
* **Sensor values in the reports** (medium): temperature, fan, battery, and your own lines from
  /system/control/report-extra. Example service `programs/casewatch.c` (a case switch locks down).
* **tools/flash.py** (medium): puts Colibri on a stick or SD card (macOS, Linux), asks twice,
  reads everything back; `--update` keeps the data.
* Private APN with user name and password (PAP) in modem.conf (small).
* Up to three own services (`own_service_2`, `own_service_3`) (small).
* A report goes out at once when the network changes (small).
* Fix: a setting saved during a lockdown no longer overwrites an encrypted file with plain
  text (small).
* New guides: docs/REMOTE.md, docs/SENSORS.md.

## 0.15.1.0 -- 13 Dec 2026

Third outside review (medium):

* Saving is safe against a power cut: new content goes to new places on the stick, then one
  directory sector switches over, then the old content is freed. vault.key is written last.
* The owners can open the vault even when a required file is damaged (it starts empty, the
  log says so). Unlocking also demands vault.key's seal.
* The signed program list carries the version (`release`); vault.key remembers the newest the
  stick has run, an older one = lockdown.
* Only the modem and control services handle SMS; sending by `modem sms` not in a lockdown.
* Known limit, written down: a copy of the whole card from earlier still opens (needs storage
  that cannot be set back -- CM5 eMMC RPMB or a security chip).

## 0.15.0.0 -- 13 Dec 2026

Two outside security reviews worked through.

* The vault keeps a list of required files, each with a version sealed into its
  encryption: a missing, replaced or older copy = lockdown. vault.key is sealed by the
  data key and, with a chip, by the chip; its seal may not be removed.
* Armed Pi 5: every real lockdown burns a bit into the chip, so an old card copy no
  longer opens; binding also happens after `sudo arm chip`; when full, only the owners open.
* Pi: files from boot.img are trusted and never replaced from the card.
* Kernel modules only from the signed list, none on armed devices.
* F8 console off on armed devices, closes by itself, at most wait + 5 minutes without
  the password, never shows protected files or the lock reason.
* Armed: wrong passwords lead to a lockdown, no reset, only netd sets the network,
  `arm chip` only at the device.
* Kernel: FAT reader checks the card's numbers; many system call checks; TCP (MSS 0,
  RST, half-open limits); DNS only from our server; ARP/DHCP hardened; memory limit.
* Keyboard code 6 digits, 3 tries, 2 minutes. SIM PIN only for sudo programs.
* Old passwords become Argon2 at the next sign-in.
* New command `info` (what a command does); commands without a file explain themselves
  instead of waiting; `passwd` asks the old password first.
* Builds on Linux too (tools found on the PATH).

## How 0.1.0.0 became 0.15.0.0

Every saved change since 0.1.0.0, counted by the rule above (docs-only changes do not count):

| Version | Kind | Change |
|---|---|---|
| 0.2.0.0 | big | Cryptography (Monocypher, start-up self-test) |
| 0.3.0.0 | big | Sign-in (login, accounts, Argon2id) |
| 0.3.1.0 | medium | Kernel split (PC parts in their own folder) |
| 0.4.0.0 | big | Network (firewall, netd, network commands) |
| 0.5.0.0 | big | Control channel (ctld, ctl) |
| 0.6.0.0 | big | Kernel for the Raspberry Pi 5 / CM5 |
| 0.7.0.0 | big | NLS lockdown |
| 0.7.0.1 | small | Pi: checked against the official device trees |
| 0.7.1.0 | medium | Pi: SD card driver, log, LED |
| 0.8.0.0 | big | SIM / LTE modem, signed SMS |
| 0.8.1.0 | medium | Pi: data from the card |
| 0.9.0.0 | big | Only genuine programs (signed list) |
| 0.10.0.0 | big | Vault (encrypted storage) |
| 0.10.1.0 | medium | Network commands (https, dig, whois, ntp, ...) |
| 0.11.0.0 | big | SSH |
| 0.11.1.0 | medium | Clean-up; ps, kill, shutdown, df, uptime |
| 0.12.0.0 | big | Secure boot |
| 0.12.0.1-3 | small | Desktop leftovers out; %s fix; power button |
| 0.12.1.0 | medium | Pi: USB keyboard |
| 0.12.1.1-4 | small | USB fixes; Enter; lockdown screen |
| 0.12.2.0 | medium | Build-time settings (colibri.conf) |
| 0.12.3.0 | medium | All settings in config/ |
| 0.12.4.0 | medium | Remote unlock interface |
| 0.12.5.0 | medium | Pi: chip secret (OTP) |
| 0.12.5.1 | small | Log and SMS encrypted |
| 0.12.6.0 | medium | Vault files encrypted in memory too |
| 0.12.6.1 | small | Control key with its own chip lock |
| 0.12.7.0 | medium | Pi: Ethernet driver |
| 0.12.8.0 | medium | Keyboard check at every start |
| 0.12.8.1-3 | small | Keyboard check screen; boot messages; command check |
| 0.12.9.0 | medium | Emergency console, crash reports, fan |
| 0.13.0.0 | big | Clock from time servers, own programs, arming |
| 0.13.0.1 | small | own_service |
| 0.14.0.0 | big | First outside review fixed |
| 0.14.1.0 | medium | Rest of the first review |
| 0.14.2.0 | medium | info command |
| 0.14.2.1 | small | Commands explain themselves |
| 0.15.0.0 | big | Second outside review fixed |
| 0.15.1.0 | medium | Third outside review (power-cut-safe saving, version lock) |
| 0.15.2.0 | medium | Control over a normal SIM (`via`) |
| 0.15.3.0 | medium | Header pins and I2C, commands `gpio`, `i2c` |
| 0.15.4.0 | medium | Sensor values and own lines in the reports, casewatch example |
| 0.15.5.0 | medium | tools/flash.py |
| 0.15.5.4 | 4 small | Private APN login, three own services, report on network change, sealed-file fix |
| 0.15.5.7 | 3 small | Fourth review: S1 (accounts only by the owners after loss), no password-less account, 12-character passwords |
| 0.15.5.8 | security | Fifth review: PPP buffer, adding a chip later, setup key, old SSH key lists, lockdown by rubbish |

## 0.1.0.0

The first version: text system for PCs and the Raspberry Pi 5, NLS lockdown, vault,
control channel, SSH, modem, network commands.
