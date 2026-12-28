# Colibri Lite -- plan

## 1. Text system on PCs (x86-64)  -- started
- [x] Kernel from Colibri OS without the desktop; text console with terminal codes
- [x] Shell `sh` as a normal program; commands in /system/bin
- [x] Sign in on the console (`login`); first start makes the first account; `exit` / Ctrl+D signs out
- [x] Passwords: Argon2id (16 MB, 3 passes), random salt; wrong tries wait 1, 5, 10 ... min, locked after 10
- [x] Kernel random generator (RDRAND + timing + clock, BLAKE2b pool), `getrandom` for programs
- [x] Kernel rules: nothing starts before sign-in; password/settings/WiFi files for no program at all;
      all of /system changes only with sudo; Ctrl+C never ends the shell
- [ ] Serial console as a second terminal (headless machines)

## 2. Security base
- [ ] Kernel code read-only and data not executable (W^X), checked at every start
- [ ] Guard: regular fingerprint of the kernel code in memory; a change -> NLS lockdown
- [x] Cryptography: Monocypher 4.0.3 (audited, BSD-2/CC-0) in kernel and programs,
      self-test with known answers (RFC 7693, 7748, 8032) at every start; `b2sum`
- [ ] Storage always encrypted (XChaCha20-Poly1305, Argon2 for the password)
- [ ] Locking = forgetting the key in memory (instant); a recovery key from setup
- [ ] Audit log the system itself cannot rewrite unnoticed

## 3. Network tools
- [x] `ip` (+ `ip neigh`/`arp`, `ip route`), `ping`, `traceroute`, `host`/`nslookup`, `conns`/`netstat`/`ss`
- [x] `scan`: SYN scan (sudo) of ports and of whole networks (ping sweep); `nc` (TCP/UDP, connect and listen), `curl` (http)
- [x] Kernel: accepting connections (listen/accept), UDP for programs, scan probes, TTL (traceroute);
      unguessable TCP start numbers, DHCP and DNS ids
- [x] Firewall with two sides: local (servers on site, open by default) and outside (SIM/LTE, public
      WiFi: closed and invisible by default); rules in `/system/net.conf`, log (`fw log`)
- [x] `netd`: the network service, started by the kernel, applies `/system/net.conf` and watches it;
      `netconf` / `fw allow|deny` change it (sudo)
- [x] `https` in `curl` (BearSSL, TLS 1.2, Mozilla's list of authorities, signed); `dig`, `whois`, `ntp`/`date`, `speed`, `wifi`
- [x] `capture`: record packets (sudo), filters, pcap files for Wireshark
- [x] SSH: `sshd` service (keys, passwords only if allowed, no forwarding), `ssh`, `ssh-keygen`;
      curve25519 / ed25519 / chacha20-poly1305 only; programs run as the signed-in user
- [x] `ps`, `kill` (own programs; services and others' only with sudo), `shutdown`/`reboot`/`poweroff`, `df`, `uptime`/`free`
- [ ] Several cards at once (cable + LTE side by side), `scp`, TLS 1.3

## 4. Raspberry Pi 5 (ARM64)  -- started, see [PI5.md](PI5.md)
- [x] Split the kernel: arch/x86_64 and arch/aarch64
- [ ] Boot from the SD card (kernel_2712.img), serial console, timer, interrupts (GIC) -- works in QEMU, not yet tried on a real Pi
- [ ] Screen (firmware framebuffer), USB keyboard (xHCI on RP1), Ethernet (RP1)
- [ ] The guard one level above the main system (ARM EL2): the main system cannot switch it off

## 5. Control channel (reach the device from anywhere, see docs/CONTROL.md)
- [x] `ctld` service: commands sealed for the device (X25519 + XChaCha20-Poly1305), signed by an
      owner (Ed25519), counted once (counters survive restarts); answers sealed and signed
- [x] Owners and reports in `/system/control.conf`; the device key only readable by ctld
- [x] Regular reports to the owners (sealed for them, signed by the device)
- [x] `ctl` for the operator, on Colibri Lite and as a Mac program (`output/host/ctl`)
- [x] Over SIM: `modemd` drives a modem with standard AT commands on COM2-COM4 (SIM, network,
      signal, SMS); mobile data over PPP; the device switches to LTE when the cable fails and back
- [x] Signed SMS commands (own counter, survive restarts), answers by SMS; unsigned SMS ignored
- [ ] USB modems (most real LTE modules are USB: needs a USB serial driver once the module is known)
- [ ] Hardware keys for owners (YubiKey / Nitrokey sign instead of a key file)
- [ ] Dangerous commands need 2 of 3 owners

## 6b. Only genuine programs (see docs/INTEGRITY.md)
- [x] Root key in the kernel, signed list of all programs, checked at start, at every program
      start and once a second; listed programs cannot be changed, not even with sudo
- [x] Rules in the signed list (unknown/bad program: refuse or lockdown), extra signers, ctl sign
- [x] Storage encrypted (vault): key in the chip (emulator: a pretend chip; Pi 5: the OTP),
      split among the owners (K of N), a lockdown seals it, the owners open it again (docs/VAULT.md)
- [x] Pi 5: read the chip secret from the OTP (mailbox), and the burning tool (not yet burned on a device)
- [x] Secure Boot tools: boot key, boot.img + boot.sig in Raspberry Pi's format, signed card,
      bootloader settings, burning guide (docs/SECUREBOOT.md); tested on the Mac, not on a burned chip
- [ ] Secure Boot on a real Pi 5: test card (boot_ramdisk), then burning on the final devices only
- [ ] Colibri reports "secure boot on/off" from the chip (ctl status)

## 6. NLS mode (Never Leave the System)
- [x] Lockdown in the kernel: programs end, no sign-in, nothing starts, survives a restart
- [x] Triggers: owner from afar, sudo nls lock, kernel code changed (every 10 s), silence, attack
- [x] Unlock only from afar: K of N owners answer this lockdown's random question, waiting time, veto
- [x] Storage encrypted, its key wiped at the lockdown (the vault, docs/VAULT.md)
- [ ] The kernel checks the owners' signatures itself (now: only ctld may unlock)
- [ ] Sensors (ESP32 board with heartbeat) as a trigger; unlock only while the sensors are calm
- [ ] Triggers: motion sensor (I2C), case switch, power loss, failed guard check, remote command
- [ ] Lockdown: key wiped, main system stopped, only the guard runs
- [x] Unlock only with messages signed by the owners (network, also over LTE; lock by SMS)
- [ ] Everything configurable in one text file; drivers for common sensors and modems
