# Reaching the device from anywhere

You want to send commands to a device in another building (or country), get its reports and
unlock it after a lockdown -- also when the main lines are broken. There are three ways. Pick
by what the place offers. All three use the same signed, sealed control channel (CONTROL.md):
nobody can read or fake a command on the way, whichever way it takes.

| | Works when | Needs | `ctl` device file |
|---|---|---|---|
| **1. Cable / VPN** | the building's network is up | an address you can reach (fixed IP, port forwarding or a VPN) | `at 10.8.0.20 4455` |
| **2. Private APN** | cable down, mobile network up | a SIM with a private APN from the operator | `at 10.200.0.7 4455` |
| **3. Normal SIM** | cable down, mobile network up | any data SIM | `via 4456` |
| SMS (any SIM) | even without mobile data | a SIM that takes SMS | `ctl sms ...` (CONTROL.md) |

Way 1 and 2 are the same for `ctl`: the device has an address you can send to. Way 3 turns it
around: the device calls you. Use more than one: if the cable fails, the device moves to the
mobile network by itself (CONTROL.md, "Mobile data") and sends its reports from there.

## 1. Cable or VPN

Give the device a fixed address in `config/net.conf` and let the firewall take the control port
from where your computer is:

    zone cable local                  # or: outside, if the cable goes to the internet
    allow udp 4455 from 0.0.0.0/0     # the control port (only signed packets get an answer)

From outside the building you need a way in: port forwarding of UDP 4455 on the router, or a
VPN into the building's network (your IT sets that up; Colibri only needs to be reachable).

## 2. Private APN (the operator gives the SIM a reachable address)

A private APN is a small private network inside the operator's mobile network: your SIMs and
your server are in it, nobody else. It is the professional way for devices in the field.
Most mobile operators sell it to companies ("private APN", "Corporate APN", "M2M APN", "IoT VPN").

**What to ask the operator for**

1. A private APN for N SIM cards (data, SMS on).
2. **Fixed** IP addresses for the SIMs (each device always gets the same one).
3. That the SIMs and your server/VPN can reach each other, **UDP port 4455** both ways.
4. User name and password for the APN, if they use them (PAP -- Colibri does not do CHAP).
5. The APN's name (e.g. `corp.example.net`).

**On the device** (`config/modem.conf` -> /system/modem.conf, set when you build):

    apn corp.example.net
    apn_user devices         # only if the operator gave you one
    apn_password secret      # stored with the device's other secrets (vault)
    data on

**In net.conf**: the mobile side is `outside` (strict) by default. In a private APN only your own
network can reach the device, so you may make it `local`:

    zone lte local

Keep it `outside` if the operator's APN is shared with others.

**On your computer**: the device file says `at FIXED-IP 4455` -- the rest is as with a cable.

## 3. A normal data SIM (`via`)

A normal SIM gets an address behind the operator's NAT: nobody outside can send to it. But the
device can send out, and a reply to what it sent comes back in. So the device reports to your
computer regularly, and `ctl` answers on the same way.

**On the device** (`config/control.conf`, when you build): reports to a computer that has a
public address (a server, or a router with UDP port 4456 forwarded to your computer):

    report 203.0.113.5 4456 every 20 to alice

Short intervals keep the way through the NAT open: 20 to 30 seconds is right for most operators.

**On your computer**, the device file has `via` and the port the reports come to, instead of `at`:

    device site-1 Def...= Uvw...=
    via 4456

Then use `ctl` as always:

    ctl send alice.key site.dev "ip ; modem"
    ctl unlock alice.key site.dev

`ctl` waits for the next report (at most 10 minutes), checks it is genuine, and sends the command
back to where the report came from. Tested in the test machine through a NAT (QEMU's).

**Limits**: a command waits until the next report (up to the interval). Some operators change
the NAT port often; then a shorter interval helps. Reports and commands use mobile data (a
report is about 300 bytes: every 20 s is about 40 MB a month).

## After a lockdown

All three ways keep working in a lockdown: the network and the control service run on, the
reports go on (with the reason). Unlocking works the same way: `ctl unlock` (UNLOCK.md).
