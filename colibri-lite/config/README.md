# config/ -- everything a build of Colibri Lite can be adapted with

Edit these files, then build (`python3 build.py pi5`) and sign (`tools/secureboot.py`).
They become part of the image: the running device cannot change them, and a copy on the
card or stick is ignored (Pi). Once the device is armed with Secure Boot, only someone
with your signing key can make a build with other settings.

| File            | What it sets                                                            |
|-----------------|-------------------------------------------------------------------------|
| colibri.conf    | passwords, sign-in waiting times, sudo, lockdown checks (numbers)       |
| control.conf    | the control line: port, owners (public keys), reports, lockdown rules   |
| net.conf        | network: addresses, firewall (local side open, outside closed)          |
| modem.conf      | mobile modem (SIM/LTE): APN, PIN source, when to switch over            |
| sshd.conf       | SSH server: port, who may sign in                                       |
| integrity.conf  | who may sign programs (the signed list of programs)                     |

A new setting in colibri.conf is `CFG_<NAME>` in C (kernel and programs), e.g.
`nls_check_seconds = 10` -> `CFG_NLS_CHECK_SECONDS`. How to add one: docs/EXTENDING.md.

On the PC version the .conf files still come from the stick (no Secure Boot there yet).
