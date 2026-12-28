# Colibri Lite on the Raspberry Pi 5 / Compute Module 5

Status (stage 1): the ARM64 kernel boots in QEMU (`virt` machine, Cortex-A76,
GIC-400, entered at EL2 like on the Pi 5) to the text console with sign-in,
shell, pipes, sudo and all 30 commands. It has **not run on a real Pi 5 yet**.

## Building and running in QEMU

```
python3 build.py pi5                          # -> output/Pi5-SD/
COLIBRI_ARCH=pi5 python3 tools/run.py         # window, keys through the serial port (terminal)
COLIBRI_ARCH=pi5 python3 tools/run.py test.txt    # script mode, like the PC version
```

Extra switches for `tools/run.py`:

- `COLIBRI_EL1=1` -- start the kernel at EL1 instead of EL2 (both must work)
- `COLIBRI_APPEND=crashtest` -- kernel command line; `crashtest` crashes on
  purpose right after the screen is up, to check the red crash screen
- `COLIBRI_MEM=1G` -- memory size (default 2G)
- `COLIBRI_DTB=build.nosync/pi-firmware/bcm2711-rpi-4-b.dtb` -- instead of `virt`,
  QEMU's Raspberry Pi 4 (`raspi4b`) with the official Pi 4 device tree. The Pi 4
  is the closest QEMU has: same GIC-400, PL011, VideoCore mailbox and
  `soc` address translation as the Pi 5, so it tests the mailbox screen
  (640 x 480 there), the crash screen on a small screen and the shell.
- `COLIBRI_SD=sd.img` (with `COLIBRI_DTB`) -- an SD card for the Pi 4 in QEMU,
  made with `python3 tools/stick_image.py --sd sd.img` from `output/Pi5-SD`.
  QEMU puts its card on the controller at 0x7e300000, which the real Pi 4
  uses for Wi-Fi, so the test needs a changed copy of the device tree:

  ```
  cp bcm2711-rpi-4-b.dtb pi4-qemu-sd.dtb
  fdtput -d pi4-qemu-sd.dtb /soc/mmcnr@7e300000 non-removable
  fdtput -t s pi4-qemu-sd.dtb /emmc2bus/mmc@7e340000 status disabled
  ```

  A card image above 2 GB (`truncate` it, the file can stay sparse) makes
  QEMU's card an SDHC card like the real ones.

`output/Pi5-SD/` holds:

| File | What |
|---|---|
| `kernel_2712.img` | the kernel (Linux arm64 Image format, position independent) |
| `colibri.cpio` | initramfs: all programs (`/system/bin`) and the start folders |
| `config.txt` | firmware settings: 64 bit, kernel name, initramfs, framebuffer, debug UART |
| `bcm2712-*.dtb` | the official device trees, copied from `build.nosync/pi-firmware/` if they are there |
| `COLIBRI/` | the folder the kernel may write into: `COLIBRI/SYSTEM/LOG.TXT` is the log |

The device trees are not in git (they come from the Raspberry Pi firmware
repository, `github.com/raspberrypi/firmware`, folder `boot/`). Put
`bcm2712-rpi-5-b.dtb`, `bcm2712-rpi-cm5-cm5io.dtb` (and for the QEMU Pi 4 test
`bcm2711-rpi-4-b.dtb`) into `build.nosync/pi-firmware/`.

## Layout of the code

- `kernel/arch/x86_64/` -- PC parts: UEFI boot, GDT/IDT/APIC, PS/2, ACPI, x86 page tables
- `kernel/arch/aarch64/` -- ARM64 parts:
  - `boot.c` -- Image header, EL2 -> EL1, self relocation, initramfs reader, `arch_boot`
  - `fdt.c` -- device tree reader (all hardware is found through it, no fixed addresses)
  - `cpu.c` -- exception vectors, GIC-400, generic timer, scheduler hooks, FP/SIMD switch
  - `memory.c` -- page tables, MMU, page bitmap from `/memory` and reserved ranges
  - `screen.c` -- framebuffer: `simple-framebuffer` node, QEMU ramfb, VideoCore mailbox
  - `sdcard.c` -- the SD card slot (standard SD Host Controller, no DMA); it answers
    fat.c under the PC's USB stick names, so fat.c saves the log and changes onto the card
  - `sdload.c` -- at start, `\COLIBRI` from the card into memory (what the PC's boot.c
    does through UEFI); runs where the PC starts USB, before accounts and settings are read
  - `earlycon.c` -- log on screen from the first moment, ACT LED blink codes
  - `panic.c` -- red crash screen with registers and the last log lines
  - `platform.c` -- PL011 serial port (log out, keys in), PL031 clock, PSCI reboot/off
  - `stubs.c` -- the PC-only features (USB, network, Wi-Fi, guard, rescue ...) as "not there"
  - `all.c` -- unity build list (portable files are included as `../../x.c`)
- `kernel/*.c` -- portable: console, processes, files, users, crypto, pipes, gfx ...
- Each arch has an `arch.h` (found through `-I kernel/arch/<arch>`) with the small
  helpers the portable code needs: interrupts on/off, the saved register frame,
  syscall registers, page-table bits, fault decoding, cache maintenance.

Still PC-only (not built for ARM64): `usb.c`, `hid.c`, `net.c`, `wifi.c`,
`nvidia.c`, `hardware.c`, `guard.c`, `module.c`, `rescue.c`, `panic.c`, `acpi.c`.

### How the ARM64 kernel starts

1. The Pi firmware loads `kernel_2712.img` and `colibri.cpio`, puts the device
   tree address in `x0` and jumps to the start at EL2.
2. `primary_entry`: remembers the device tree, applies its own relocations,
   drops to EL1. A tiny EL2 vector table stays behind; it answers every `hvc`
   with -1. This is the place for the later guard (stage 6).
3. `arch_boot` (MMU still off): device tree, serial port, ACT LED (1 blink),
   find the screen, page tables + MMU on, screen log on (2 blinks), initramfs.
4. `kernel_main` (portable, same as on the PC) -- memory, timer, console, login.

### Choices

- Kernel at EL1, programs at EL0, one address space layout like on the PC:
  kernel identity-mapped in the low half, programs at 0x4000_0000_0000.
  No ASIDs yet: a process switch writes TTBR0 and flushes the TLB.
- Syscalls: `svc #0`, number in `x8`, arguments `x0..x4`, result `x0`
  (same numbers as on the PC, `sdk/abi.h`).
- Timer: virtual generic timer (PPI 27), 1000 Hz.
- Screen order: `simple-framebuffer` from the device tree, then QEMU ramfb,
  then the VideoCore mailbox (asks the firmware for 32-bit pixels).
- The kernel is built with `-mgeneral-regs-only -mstrict-align` because parts
  run before the MMU (and the caches) are on.

## First test on a real Pi 5

Use a spare SD card or USB stick, not the card of a Pi that runs something you need.
For a test the EEPROM, OTP and secure boot are never touched.

SD card:

1. Format the second SD card as FAT32 (one partition, MBR).
2. Copy everything from `output/Pi5-SD/` onto it.
3. The device trees are already in `output/Pi5-SD/` when
   `build.nosync/pi-firmware/` has them (see above). The Pi 5 keeps its
   firmware in the EEPROM, so no `start*.elf` files are needed.
   Newer Pi 5 boards (chip stepping D0) look for `bcm2712d0-rpi-5-b.dtb`
   first and, as far as we know, fall back to `bcm2712-rpi-5-b.dtb`. If
   nothing happens at all, that file is the first thing to add.
4. Optional: a file `cmdline.txt` with the word `crashtest` checks the crash screen.

What to look for (take photos):

| What you see | Meaning |
|---|---|
| Nothing at all, LED never blinks | firmware did not start our kernel (file names, `config.txt`, DTB) |
| ACT LED blinks once, then nothing on screen | kernel runs, screen not found or MMU problem |
| ACT LED blinks twice, then stays on | kernel runs with the MMU on and has a screen |
| LED on, goes dark briefly every 2 seconds | the kernel is running (timer interrupts work) |
| LED stays on without the short dark moments | the kernel hangs (before or without the timer) |
| Text log on screen | everything up to here works -- photo of the last lines |
| Red screen "Colibri had to stop." | crash -- photo of the whole screen |
| LED blinks fast without end | crash (also when the screen does not work) |

Without a USB keyboard driver the shell cannot be used on the Pi yet; the
login screen is the goal of stage 1. Keys work through the serial port.

The log on the SD card: 20 seconds after the start, then every minute, the
kernel writes its whole log to `COLIBRI/SYSTEM/LOG.TXT` on the card (only
because the `COLIBRI` folder is there; nothing outside it is written). So:
wait about a minute, switch the Pi off, put the card into the Mac and send
that file. The log line `SD card: ...` says whether the card worked.
At the next start everything in `COLIBRI/` is read back (accounts,
settings, documents), so an account made on the Pi is still there.

Without a second SD card: a USB stick. The Pi 5's bootloader, as it comes
from the factory (`BOOT_ORDER=0xf461`: SD card, NVMe, USB), starts from a USB
stick when there is no SD card in the slot -- no EEPROM change. That means
shutting the Pi down cleanly, taking its SD card out (it stays unchanged) and
putting it back afterwards. Nothing is written to the Pi itself. Only the
screen and the LED report then: Colibri has no USB driver for the Pi yet,
so there is no log file on the stick. (If the Pi's boot order was changed
once, the stick is not tried; that can only be checked on the Pi.)

Optional serial cable: the Pi 5 has a 3-pin debug UART connector (JST SH)
between the HDMI ports, 3.3 V, 115200 baud. A Raspberry Pi Debug Probe or a
3.3 V USB-TTL adapter shows the full log and allows typing. An ESP32 could
pass the bytes on too. Never use a 5 V adapter.

### Checked so far

- The official Pi 5 and CM5 device trees, read by our own `fdt.c` (compiled
  for the Mac): serial port uart10 at 0x10_7d00_1000 (`stdout-path`), GIC-400
  at 0x10_7fff_9000, mailbox at 0x10_7c01_3880 (no `dma-ranges`: the
  mailbox gets plain addresses), PSCI by `smc`, ACT LED = pin 9 of
  `gpio@7d517c00`, active low (that GPIO block has banks of 17 and 6 lines;
  `led_init` follows `brcm,gpio-bank-widths`). The files have no
  `simple-framebuffer`, so the mailbox path is the one that will be used.
- The mailbox screen, the GIC, the timer, the crash screen and the shell on
  QEMU's Raspberry Pi 4 with the official Pi 4 device tree.

### Unknowns

- Whether the Pi 5 firmware adds a `simple-framebuffer` node at boot (then
  that is used instead of the mailbox). Neither path has run on a real Pi.
- The pixel order and address the real Pi 5 mailbox answers (handled for
  both orders and for the 0xC0000000 bus alias).
- Which UART `stdout-path` points to with `enable_uart=1`.
- Cache behaviour of the framebuffer (mapped normal non-cacheable).
- The SD card on the real Pi 5: the driver keeps the signal voltage the
  firmware left (1.8 V or 3.3 V) and runs at 25 MHz; only 3.3 V was tested
  (QEMU). Card detection is forced on ("card inside"), as the Pi wires it to
  a GPIO.

## Security parts on the Pi

The same as on the PC (merged 13.12.): the NLS lockdown (`nls.c`, it watches the
kernel's code between `_text_start` and `_text_end` from `kernel.ld`), the signed
program list (`integrity.c`; `build.py pi5` signs the programs in the initramfs),
the vault (`vault.c`, without the chip for now) and all services (netd, ctld,
modemd, sshd). Programs, `/system/core` and the signed list come **only from
boot.img**: copies on the SD card are ignored (`sdload.c`), so with secure boot
(`docs/SECUREBOOT.md`) nobody can slip in another or an older program.

## Later stages (planned, not built)

1. **Serial console polish** -- done enough for debugging; later a full
   terminal on the debug UART.
2. **USB keyboard** -- built (13.12.), not yet tried on a real Pi. The USB
   ports sit in RP1 behind PCIe. `config.txt` says `pciex4_reset=0`, so the
   firmware leaves PCIe and RP1 set up from its own USB boot (Raspberry Pi's
   documented way for bare-metal code). `rp1.c` checks the PCIe link
   (status register 0x4068), finds the two DWC3 controllers in the device
   tree (0x1f_0020_0000 and 0x1f_0030_0000), switches them to host mode and
   hands them to `usb.c`, the PC's xHCI driver. RP1 sees memory at +64 GB
   (`dma-ranges`, `fdt_dma_address_deep`) and not through the caches: every
   page the controller touches comes from an 8 MB uncached pool
   (`dma_alloc` in `memory.c`). Tested in QEMU (virt + qemu-xhci); the
   addresses were checked against the official Pi 5 and CM5 device trees.
   Without an SD card the Pi saves on the USB stick it started from
   (`blk_*` in `sdcard.c`), so `COLIBRI/SYSTEM/log.txt` lands there.
3. **SD card** -- saving and reading back at start work (`sdcard.c`,
   `sdload.c`, `fat.c`; tested in QEMU). Still to do: DMA, a faster clock.
4. **Ethernet** -- the Cadence GEM MAC (`cdns,macb`) on RP1. The network stack
   (`net.c`) already runs on the Pi (TCP/IP, firewall, TUN for PPP); it only
   finds no card yet (PCI answers "empty" until stage 2).
4b. **Chip secret** -- read the OTP device secret through the mailbox
   (`arch_chip_secret` in `platform.c`), so the vault opens itself at start.
5. **Clock** -- the Pi 5 RTC through the firmware mailbox (now: 2026-01-01 + uptime).
6. **Guard at EL2** -- the EL2 vector table kept at boot becomes the guard:
   own page tables (stage 2 translation) so the main system cannot change or
   switch it off. Like `guard.c` on the PC, but in hardware.
7. Rescue console, crash memory across restarts (`rescue.c`) for ARM64.
8. More cores (PSCI `CPU_ON`), ASIDs, faster scheduling.
