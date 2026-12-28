# The control channel

Send commands to a Colibri Lite device from anywhere, safely, and get its reports.

## How it is safe

- **Only the device can read a command.** Every command is sealed for the device's own key
  (X25519 + XChaCha20-Poly1305). Someone listening on the line sees noise.
- **Only an owner can make a command.** Every command is signed with the owner's key (Ed25519).
  The device runs nothing that is not signed by an owner listed in `/system/control.conf`.
- **A command counts once.** Each carries a counter (the sender's clock in ms); the device only
  takes a higher one than the last from that owner and remembers it across restarts. A recorded
  command sent again is refused.
- **For this device only.** A command names the device's fingerprint; it does nothing elsewhere.
- **No answer to anything else.** A packet that does not check out gets no reply at all, so a
  port scan cannot even tell the device is there. It is only counted (`bad messages` in reports).
- **The device's secret key** (`/system/control/device.key`) can be read by `ctld` only; not by
  owners' commands, not with sudo.

The answers are sealed with the same session key and signed by the device; reports are sealed
for the owner they go to and signed by the device.

## Setting it up

On the operator's computer (Mac: `output/host/ctl`, or `ctl` on another Colibri Lite):

    ctl keygen alice

This makes `alice.key` (the SECRET key: keep it safe, whoever has it controls the device) and
prints a line like `owner alice AbC...= XyZ...=` and a fingerprint.

Put these lines into `config/control.conf` and build Colibri again (`python3 build.py`).
Owners never change while the device runs -- not even with sudo:

    owner alice AbC...= XyZ...=
    report 203.0.113.5 4456 every 60 to alice

On the device, `ctl add LINE` only checks a line (and shows an owner's fingerprint to
compare); `ctl id` prints the device's public line.

Put the device's line into a file on the operator's computer, with where to reach it:

    device site-1 Def...= Uvw...=
    at 192.168.1.50 4455

or, when the device cannot be reached from outside (a normal SIM, behind NAT), with the port its
reports come to -- `ctl` then waits for a report and answers on its way back (REMOTE.md):

    device site-1 Def...= Uvw...=
    via 4456

## Using it

    ctl status alice.key site.dev
    ctl send alice.key site.dev "ip ; conns"
    ctl listen 4456 alice.key site.dev            show the reports as they come

Commands run as `sh -c "..."` with sudo, at most `timeout` seconds (default 60); the answer
comes back in parts of 1100 bytes (up to 44 KB). A lost part is asked for again automatically.

## Settings: /system/control.conf

    name site-1                                   shown in reports
    port 4455                                        UDP port (the firewall rule in net.conf must match)
    timeout 60                                       seconds a command may run
    owner NAME <ed25519> <x25519>                    who may send commands
    report IP PORT every SECONDS to NAME             regular reports (also right after a network change)

A report carries the sensor values (temperature, fan, battery) and the lines your services
write into `/system/control/report-extra` (SENSORS.md).

## The lockdown (NLS)

The device locks down when an owner says so (`ctl lock KEY DEVICE "reason"`), when someone with
sudo says so (`sudo nls lock reason`), when the kernel finds its own code changed in memory
(checked every 10 seconds), or by the settings below. Then every program ends, nobody can sign in,
nothing new can start (not with sudo, not from the emergency console) and a restart does not
end it. Only the network and the control line keep running, so the reports go on
("LOCKED DOWN: reason").

Unlocking only from afar:

    ctl unlock alice.key site.dev      alice agrees (answers this lockdown's own random question)
    ctl unlock anna.key site.dev       anna agrees -> enough: the waiting time starts
    ctl veto anna.key site.dev         any owner can object meanwhile: all approvals gone

A recorded approval is worth nothing later: each lockdown, and each objection, makes a new
question. There is no `nls unlock` on the device.

    unlock_needs 2           how many different owners must agree (default 2, or 1 with one owner)
    unlock_wait 600          seconds of waiting between enough approvals and the unlock
    lock_if_silent 48        lock down if no owner sent a genuine command for 48 hours (0 = off)
    lock_after_bad 20        lock down after 20 messages within an hour in an owner's name whose
                             signature is wrong (0 = off). Rubbish sent to the port is ignored and does
                             not count; it takes the device's public key and an owner's name to trigger this

Test: `sudo nls test-tamper` pretends the kernel's code changed.

## Over SIM: mobile data and SMS

When the main lines break, the device can still be reached through a SIM card. The service
`modemd` looks for an LTE modem on the serial ports COM2-COM4 and talks to it with the standard
AT commands that almost every modem understands (Quectel, SIMCom, Sierra, u-blox ...).

Settings in `/system/modem.conf` (all optional):

    port auto          which port the AT commands go to (auto, com2, com3, com4)
    data_port auto     a second port for mobile data (auto, none, or com2-com4)
    pin 1234           the SIM's PIN, if it has one (tried once only: no lockout by guessing)
    apn internet       the operator's access point name, e.g. internet.example.net
    data on            mobile data on or off
    sms on             SMS commands on or off

`modem` shows the modem, SIM, network, signal, data and SMS counts.

**Mobile data.** The modem dials in (PPP); the device gets an address from the operator. As
long as the cable (or WiFi) works, it stays on the cable. If the cable fails, the device moves to
the mobile network by itself, and back when the cable returns. On LTE the device is on the
*outside* side of the firewall (strict). `ctl` works over it like over the cable, as long as the
operator gives the SIM a reachable address (a public or private APN, with `apn_user` and
`apn_password` if the operator uses them). With a normal phone SIM, use `via` in the device
file: the device reports out, `ctl` answers through the NAT (REMOTE.md).

**SMS commands.** For short commands (at most 59 characters), make a signed SMS on your computer:

    ctl sms alice.key site.dev "ctl:lock door opened"

and send the printed text (about 110 characters) to the device's phone number. The device:
- runs it only if one of its owners signed it for exactly this device,
- runs every SMS only once (its own counter, kept over restarts),
- ignores any other SMS (no answer: strangers learn nothing),
- answers by SMS to the sender's number with the first 160 characters of the result.

`ctl:lock`, `ctl:status` and `ctl:veto` work by SMS too. Unlocking needs the device's random
question, so do it with `ctl unlock` over a network line (cable or mobile data).

Honest limits: an SMS is signed, not secret -- the operator can read the command and the answer.
Two SMS that overtake each other in the network: the older one is refused, so send the next
after the answer. With only one modem port, SMS wait while mobile data is on.

Testing without a modem: `tools/fake_modem.py` pretends to be one (see the file).

## Not yet

USB modems (most real modules are USB), hardware keys (YubiKey/Nitrokey), 2-of-3 owners for
dangerous commands. See docs/PLAN.md.
