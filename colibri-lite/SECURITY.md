# Colibri Lite -- security: what it protects, and what it does not

Read this before you put a device where it matters.

## Known security gap that software cannot close

### R1 -- A copy of the whole card from earlier

**What happens.** Someone with the device makes a copy of the whole SD card (or eMMC) at
one moment, and later writes that copy back. The device then starts exactly as it was at
that moment -- including its password wait times and wrong-password counters. Every copy
gives a few more password tries at the device's keyboard.

Single files cannot be set back (each required file carries a version that `vault.key`
checks, see docs/VAULT.md), an older system version cannot be put on (see `release` in
docs/VAULT.md), and on an **armed** Raspberry Pi 5 every lockdown moves the chip's counter on,
so a copy from before a lockdown no longer opens. What stays possible is setting back the
*whole* card to a moment *before* the attacker's own wrong passwords.

**Why software cannot fix it.** To notice "this card is older than it should be", the device
needs one place that counts upward with every save and that nobody -- not even someone with
the card in a card reader -- can set back. A normal SD card has no such place: everything on
it can be copied and written back. The Pi 5's chip (OTP) can count, but only 256 times in
its whole life, so it cannot count every save.

**What closes it (hardware):**
- the **RPMB** part of an eMMC (the Compute Module 5 with eMMC has one): a counter that only
  goes up, protected by a key that is burned once, or
- a **security chip** (TPM / secure element) on the board.

Colibri Lite does not use either yet.

**What to do until then:**
- long passwords (`password_min_length` in config/colibri.conf, 12 by default; a short sentence
  is best) -- the attacker still has to guess it, and every few tries cost a whole
  card-out, write-back and restart, and Argon2id makes each guess slow,
- put the device where taking out its card is noticed (a sealed case, a case switch that
  triggers a lockdown: `programs/casewatch.c`, docs/SENSORS.md),
- arm the device (docs/ARM.md) and add owners: then a lockdown seals the data for good.

### Fixed: S1 -- the accounts file deleted, then unlocked by the owners

Found in a fourth review. Deleting `/system/users.key` locks the device down (it is a required
file). If the owners then unlocked it anyway, the device had no account -- and an old
carry-over from Colibri OS even made one **with sudo and no password**. Now (0.15.5.7):
`vault.key` remembers, under its seal, that the accounts were lost; nobody at the device can
make an account then, none is made by itself, and only the owners make the first one over the
control line: `ctl send KEY DEVICE "users first NAME PASSWORD"`. Still: when the reason of a
lockdown is "the accounts file is missing", ask yourself why before you unlock.

### Fixed in 0.15.5.8 -- fifth review

| | |
|---|---|
| Modem service: a too long PPP request wrote past a buffer (up to 0.15.5.7) | The other side of the mobile data connection could crash the service or worse. Only devices with a modem. **Update.** |
| A chip added to a device already in use locked it for good | Update **before** `sudo arm chip`. |
| An older `authorized_keys` could be put back on the card | Such lists carry a version now. |
| Rubbish sent to the control port could lock the device (only with `lock_after_bad`) | Only messages in an owner's name count. |

## Other honest limits

| | |
|---|---|
| Without the chip (PC, a Pi 5 that is not armed) | the key that opens the storage lies on the card: it protects only against a quick look, not against a thief. |
| Not tested on real hardware yet | burning the chip (`arm chip`), secure boot on a burned Pi 5, temperature/fan, holding F8. They follow the official documentation, but nobody here has done them on a device. |
| SMS | signed, not secret: the phone operator can read commands and answers. |
| A normal phone SIM | works through the device's own reports (`via` in the device file, docs/REMOTE.md): a command waits up to one report interval. A private APN is faster and does not depend on the operator's NAT. |
| Sensors | GPIO works on a real Pi 5 (a switch on GPIO 17 read as 0/1, 13 Dec). I2C runs there (`i2c scan` finishes), but no sensor has been read on real hardware yet. I2C is done by the processor (about 50 kHz). |
| Modems | only modems on a serial port (e.g. a HAT on the 40-pin header); USB modems not yet. |
| Reviews | the code was reviewed five times from outside (by an AI, from the source); no professional audit, no penetration test on a real device. |
| Cryptography | Monocypher and BearSSL, unchanged (other people's audited code). |

## Reporting a problem

Write down what you did, what you expected and what happened, and the version
(`uptime` shows it, or the `VERSION` file).
