# Signed programs: only genuine programs run

Goal: nobody can quietly change what runs on the device -- not a program with sudo, not
someone who takes the stick out and edits it on another computer.

## How it works

- **The root key.** Whoever builds Colibri Lite has a root key (`keys.nosync/root.key`, made by
  the first build, or your own with `COLIBRI_ROOT_KEY=/path/NAME.key python3 build.py`).
  Its public half is built into the kernel. Keep the secret file offline and keep a copy:
  whoever has it decides which programs the devices run.
- **The signed list.** Every build writes `/system/manifest.txt`: each program in
  `/system/bin` and `/system/core` with its BLAKE2b fingerprint, the rules (below), and the root
  key's Ed25519 signature over all of it.
- **The kernel** (`kernel/integrity.c`):
  - checks the list's signature when it starts -- missing or changed: lockdown, nothing runs;
  - checks every listed program when it starts, and the program's fingerprint each time it is
    started -- changed: lockdown (or only refused, see the rules);
  - refuses any change to a listed program, the list, or a folder holding them -- also with
    sudo (`... is a signed system program -- it cannot be changed on this device`);
  - looks at one listed program per second while running, so a change in memory is found too.
- **Programs not in the list** do not start -- unless a *signer* named in the list signed them.

## The rules: config/integrity.conf

They go into the signed list when it is made, so nobody can change them on the device.

    policy unknown_program refuse|lockdown|allow   not listed and not signed (default refuse)
    policy bad_program lockdown|refuse              listed but changed, or a wrong signature
    signer alice <64 hex>                           may approve extra programs

`ctl rootpub alice.key` prints the 64 hex letters of a key (any key from `ctl keygen`).

## Adding a program without a new build

On your computer:

    ctl sign alice.key mytool /system/tools/mytool

makes `mytool.sig`. Copy `mytool` and `mytool.sig` to exactly that place on the device. It
runs only there and only unchanged; a signature for another place or another file is
treated like a changed program.

## Updating

Build again (or run `ctl manifest ROOT.key <stick>/COLIBRI config/integrity.conf`) and copy the
new programs together with the new `MANIFEST.TXT` to the stick, with the device switched off.

## Honest limits

- This protects the programs. Settings and data that change on the device (control.conf,
  net.conf, accounts, documents) are not signed: they need the storage encryption (next step),
  whose key lives in the chip.
- The kernel itself is checked by the computer's firmware only with Secure Boot (last step,
  only on the final devices: on a Raspberry Pi 5 it is burnt into the chip for good). Until
  then someone who replaces the kernel file can switch all of this off.
- Tested in the emulator only.
