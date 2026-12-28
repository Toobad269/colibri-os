# The vault: data on the stick is encrypted

Everything the device writes for itself -- accounts, passwords, settings, `control.conf`,
documents -- is stored encrypted on the stick (XChaCha20-Poly1305, one random 256-bit
data key). Someone who takes the stick or SD card out sees only noise, and a changed byte
is noticed. The code is `kernel/vault.c`.

## Where the key is kept

The data key is locked several ways in `/system/vault.key` (only the kernel reads it):

| slot    | what opens it                                   | when                              |
|---------|-------------------------------------------------|-----------------------------------|
| chip    | a secret only this computer's chip knows        | at every normal start, by itself  |
| owners  | any K of the N owners together (Shamir's method)| after a lockdown, or with no chip |
| setup   | nothing: the key lies there plain               | only while there is no chip and no owner yet -- `vault` says **NOT PROTECTED** |

* **Chip:** on a Raspberry Pi 5 this is the OTP memory (one-time programmable: bits that
  can be burned once and never changed). In the emulator a pretend chip stands in:
  `COLIBRI_CHIP=secret.bin python3 tools/run.py`. A normal PC has no such chip: there the
  owners must open the vault after every start.
* **Owners:** the `owner` lines and `unlock_needs` in `/system/control.conf` (see
  docs/CONTROL.md). The key is split into one part per owner; each part is locked for that
  owner's own key, so only they can open it. Any `unlock_needs` of them give the key back,
  fewer give nothing. When the owners change, new parts are made at once.

## What happens

* **Normal start:** the chip opens the vault, nobody has to do anything.
* **Lockdown** (any trigger, see docs/CONTROL.md): the files in memory are encrypted again,
  the key is wiped, and the chip slot is deleted. From now on even the chip cannot open it.
* **Start without the chip** (the card put into another computer, or a PC): the vault stays
  sealed and the device locks down: "the storage is sealed".
* **Unlock:** each owner runs `ctl unlock KEY DEVICE` on their own computer. `ctl` fetches
  their locked part, opens it with their key and sends it back with the answer to this
  lockdown's question. With enough parts and after the waiting time (`unlock_wait`, nobody
  objected with `ctl veto`) the kernel puts the key together, checks it, opens the files and
  makes a new chip slot. A veto throws away all parts given so far.
* **Changed on the stick:** an encrypted file that does not check out is not used, and the
  device locks down. A plain file where only encrypted ones belong (put there from outside)
  is ignored. `vault` counts both; the log names them.

## The rules (in the signed list, see docs/INTEGRITY.md)

In `config/integrity.conf`, signed into `/system/manifest.txt` when built -- so nobody can
change them on the device:

    policy vault on|off              encrypt or not (off: only for testing)
    policy vault_chip use|ignore     use the chip's secret, or always need the owners
    plain /some/path                 more paths left plain ("/" at the end: a whole folder)

Always plain (needed before the key is there): the programs and their signatures, the signed
list, `vault.key`, `nls.state`, the device's control key and counters, `net.conf`,
`modem.conf`, and `vault-owners.conf` (a plain copy of the owners from
`control.conf`, so the control line works while sealed -- changing it gains nothing, the
real parts are needed).

## Commands

    vault                     the state: open or sealed, chip, owners, ignored files
    ctl unlock KEY DEVICE     one owner's approval, with their key part

## Honest limits

* **File names and sizes are not hidden**, only the contents.
* **The log and incoming SMS are encrypted** too (`encrypt_log`, `encrypt_sms` in
  `config/colibri.conf`); while the vault is sealed they wait in memory and are not saved.
* **Without a chip** (PC, or Pi 5 before the OTP is burned) the device needs the owners at
  every start, or -- with no owners -- the key lies plain on the stick.
* **An old copy of the stick** (from before a lockdown): on an ARMED Pi 5 every lockdown
  burns one more bit into the chip (`chip_counter`, 256 lockdowns at most -- only lockdowns
  that really close the vault count, and only when there are owners) and the chip key changes
  with it -- an older copy no longer opens. When all 256 are used, the chip no longer opens the
  vault by itself: the owners open it at every start. The binding also happens at the first
  start after `sudo arm chip`. On a PC, or a device that is not armed,
  an old copy still opens with the chip.
* **Files that must stay.** `vault.key` lists files that may never go missing (`need` lines):
  the accounts (`users.key`), the settings, the device's control key and the owners' message
  counters. One missing = lockdown at the next start (deleting the accounts no longer gives
  a new sudo account). `vault.key` itself is signed with the vault key ("mac") and, with a
  chip, with a key from the chip ("chipmac"): a changed or missing `vault.key` on a device
  with a chip = lockdown.
* **Older copies of single files**: every required file (accounts, settings with the password
  counters, the owners' message counters, the silence timer) carries a version number sealed
  into its encryption; `vault.key` keeps the newest. An older copy no longer opens = lockdown.
  A file that is there but not genuine (plain, or changed) counts as missing.
* **Lists of SSH keys** (`authorized_keys`, `kept` lines) carry such a version too, but may go
  missing. A deleted list counts on, so its last copy does not open either.
  `control.conf` needs none: nobody can change it on the device, a new one comes with a new build
  (on the Pi inside the signed boot.img).
* **A chip added later** (`sudo arm chip`): the device's own key, counters and `modem.conf`, plain
  until then, are locked with the chip at the next start, and the plain setup key goes. A flash
  card may still hold old copies of it in places no longer used: for the best protection burn the
  chip before the device gets its data.
* **A power cut while saving** leaves every file whole: the new content goes into new places
  on the stick, one directory sector switches the file over, and only then the old content is
  freed. `vault.key` is written after all other files. If a required file is damaged anyway
  (a broken card), the owners can still open the vault: the damaged file starts empty and the
  log says so If it was the accounts file, nobody at the device may make a new
  account: the owners make the first one, `ctl send KEY DEVICE "users first NAME PASSWORD"`.
* **An older system version** (an older signed program list, `release` line) on the stick =
  lockdown: `vault.key` remembers the newest version this stick has run.
* **A copy of the WHOLE card** from earlier still opens as it was -- with its older password
  wait times. Someone with the device can so get a few more password tries per copy. After a
  lockdown on an ARMED Pi 5 the chip has moved on and older copies no longer open. Fully
  closing this needs storage that counts every write and cannot be set back (the RPMB part of
  the CM5's eMMC, or a security chip): not built yet -- see SECURITY.md (R1). Until then: long passwords
  (`password_min_length`), and sign-in at the device only where it is watched.
* **The modem keeps running in a lockdown** on purpose: it is how the owners reach the device
  and how the reports go out. It only passes SMS to the control service and sends what the
  control service puts in its outbox; programs that could use it are stopped.
* **The seal of vault.key** (`mac`) may not be removed: without it, a vault.key that lists
  owners or required files (or any on an armed device) = lockdown.
* **The device's control key is plain** on the stick without a chip, so a thief can pretend
  to be this device towards the owners -- but cannot unlock it.
* **WiFi does not work while sealed** (`wifi.txt` is encrypted); use cable or mobile data.
* **The Pi 5 chip** (OTP) is read and burned through the firmware (`sudo arm chip`, the
  lockdown counter). Not tried on real hardware yet. Burning is for good -- only on the
  final devices.
* Like everything here: before real use, a security expert should review it.
