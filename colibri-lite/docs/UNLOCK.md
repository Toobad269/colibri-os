# Your own remote unlock

Colibri Lite does not decide how a locked-down device is opened again. The kernel only
offers the pieces; the unlock itself is a program you write. The shipped `bin/ctld.c`
(owners with keys, k of n must agree, a waiting time with veto) is one example.

## The rules the kernel keeps (you cannot weaken them from a program)

- Exactly one program may unlock: `unlock_program` in `config/colibri.conf`. It must lie
  in the signed image (`/system/bin`), runs as a service, and no other program -- not even
  one with sudo -- can call the functions below that end a lockdown.
- A lockdown survives a restart. There is no unlock on the device itself.
- Each lockdown has its own random question (32 bytes). Only your program sees it; tie
  every approval to it, so an approval recorded earlier is worth nothing later.
- While locked, nothing new starts and nothing reaches the screen; the network and your
  program keep running, so it can still report and receive.

## The functions (sdk/include/colibri.h)

| Function                          | Who                 | What                                                 |
|-----------------------------------|---------------------|------------------------------------------------------|
| `c_nls_status(&st)`               | everyone            | locked?, reason, since, count; `st.challenge` only for your program |
| `c_nls_lock(reason)`              | sudo or a service   | lock down now                                        |
| `c_nls_new_challenge()`           | your program        | throw the question away, make a new one (e.g. on a veto) |
| `c_nls_unlock()`                  | your program        | end the lockdown (also tries to open the vault)       |
| `c_vault_status(&vs)`             | everyone            | is the vault open, sealed, how many parts are needed  |
| `c_vault_owners(&o)`              | your program        | split the vault key for these owners (k of n)         |
| `c_vault_part(name, out)`         | your program        | an owner's locked part, to send to that owner         |
| `c_vault_give(name, part)`        | your program        | an owner's opened part, back from them                |
| `c_vault_forget()`                | your program        | forget the parts given so far                         |

Your program also reads `/system/control/device.key` (the device's own key pair, made on
the first start); no other program can. For the network and the SIM line use the normal
socket calls and `modemd` (docs/CONTROL.md).

## The shape of an unlocker

    for (;;) {
        wait for a message (UDP, TCP, SMS through modemd, a sensor ...);
        check it: who sent it, is it signed, is it fresh, is it about st.challenge?
        if it should lock:   c_nls_lock("why");
        if enough proof:     c_nls_unlock();          // the kernel lets only you do this
        if something is off: c_nls_new_challenge();   // all proof so far is void
        report what happened (the reason never goes on the device's screen);
    }

Name it in `config/colibri.conf` (`unlock_program = "/system/bin/yours"`), put the .c file
in `bin/`, build, sign. Test it in QEMU first (`sudo nls lock test`, then your messages).
