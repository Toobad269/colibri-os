/* Colibri Lite -- the device manager on ARM64: which USB controllers are there.

   Raspberry Pi 5 / CM5: USB sits in RP1, the Pi's own I/O chip, behind the
   processor's PCIe. RP1 holds two xHCI controllers (Synopsys DWC3, each with
   a USB 2 and a USB 3 port). Setting up PCIe and RP1 ourselves would be a
   big job; instead config.txt says pciex4_reset=0, and the firmware leaves
   PCIe and RP1 the way its USB boot needed them (Raspberry Pi's documented
   way for bare-metal systems). Then the controllers are plain memory
   addresses from the device tree, and usb.c (the PC's xHCI driver) runs them.
   Two things differ from a PC: RP1 sees memory at +64 GB (the "dma-ranges"),
   and it does not see the processor's caches (memory.c: dma_alloc).

   QEMU virt (for tests): a generic PCIe bus (ECAM) with an xHCI on it. */
#include "kernel.h"

int fdt_find_compatible(const char *what, int from);
int fdt_is_compatible(int node, const char *what);
int fdt_reg(int node, int nr, u64 *addr, u64 *size);
int fdt_parent(int node);
const u8 *fdt_prop(int node, const char *name, int *len);
u64 fdt_dma_address_deep(int node, u64 phys);

/* --- PCI configuration space (ECAM): QEMU virt only, the Pi 5 needs none --- */
static u64 ecam;

u32 pci_read(int bus, int dev, int fn, int off) {
    if (!ecam || bus) return 0xFFFFFFFF;
    return mmio_read32(ecam + ((u64)dev << 15 | (u64)fn << 12 | (u64)(off & 0xFFC)));
}
void pci_write(int bus, int dev, int fn, int off, u32 v) {
    if (!ecam || bus) return;
    mmio_write32(ecam + ((u64)dev << 15 | (u64)fn << 12 | (u64)(off & 0xFFC)), v);
}

/* every xHCI on bus 0 gets an address in the bus's memory window, then goes to usb.c */
static void ecam_scan(int host) {
    int len;
    const u8 *r = fdt_prop(host, "ranges", &len);
    u64 size, win = 0, win_end = 0;
    if (!fdt_reg(host, 0, &ecam, &size)) return;
    for (int i = 0; r && i + 28 <= len; i += 28) {   /* <flags pci-hi pci-lo cpu-hi cpu-lo size-hi size-lo> */
        u32 kind = fdt_be32(r + i) >> 24 & 3;
        if (kind == 3 || (kind == 2 && !win)) { win = fdt_cells(r + i + 12, 2); win_end = win + fdt_cells(r + i + 20, 2); }
    }
    for (int dev = 0; dev < 32 && win; dev++) {
        u32 id = pci_read(0, dev, 0, 0), cls = pci_read(0, dev, 0, 8) >> 8;
        HwPci p;
        if ((id & 0xFFFF) == 0xFFFF || cls != 0x0C0330) continue;
        win = (win + 0xFFFF) & ~0xFFFFull;
        if (win + 0x10000 > win_end) break;
        pci_write(0, dev, 0, 0x10, (u32)win);
        if ((pci_read(0, dev, 0, 0x10) & 6) == 4) pci_write(0, dev, 0, 0x14, (u32)(win >> 32));
        win += 0x10000;
        memset(&p, 0, sizeof(p));
        p.dev = (u8)dev;
        p.vendor = (u16)id;
        p.device = (u16)(id >> 16);
        p.cls = cls;
        usb_add_controller(&p);
    }
}

/* --- Raspberry Pi 5: the DWC3 controllers inside RP1 ---------------------------- */
#define DWC3_GCTL    0xC110                        /* global control: bits 13:12 host or device */
#define DWC3_GSNPSID 0xC120                        /* "5533..." (USB 3.0 core) or "333x..." (3.1, 3.2) */
/* the BCM2712's PCIe (Linux: drivers/pci/controller/pcie-brcmstb.c) */
#define PCIE_STATUS  0x4068                        /* bit 4 the wire, bit 5 the link */
#define PCIE_WIN_LO(w)    (0x400C + (w) * 8)       /* outbound window w: its PCI address */
#define PCIE_WIN_HI(w)    (0x4010 + (w) * 8)
#define PCIE_WIN_BL(w)    (0x4070 + (w) * 4)       /* processor base and limit, in MB (low 12 bits each) */
#define PCIE_WIN_BHI(w)   (0x4080 + (w) * 8)       /* ... and the bits above */
#define PCIE_WIN_LHI(w)   (0x4084 + (w) * 8)
#define PCIE_CFG_INDEX 0x9000                      /* config space of the devices behind it */
#define PCIE_CFG_DATA  0x8000

static u64 pcie_base;
void gem_start(int node, u64 base, u64 rp1);   /* gem.c: the network socket */
void thermal_start(u64 rp1);                   /* thermal.c: temperature and fan */
void gpio_start(u64 rp1);                     /* gpio.c: the header pins for programs */

/* inbound window w (1..10): RP1's reads and writes of PCI addresses [pci, pci+size)
   land in our memory at cpu. Returns the size, 0 = off. */
static u64 pcie_inbound(int w, u64 *pci, u64 *cpu) {
    u64 bar = w <= 3 ? 0x402C + 8 * (w - 1) : 0x40D4 + 8 * (w - 4);
    u64 remap = w <= 3 ? 0x40AC + 8 * (w - 1) : 0x410C + 8 * (w - 4);
    u32 lo = mmio_read32(pcie_base + bar), code = lo & 0x1F, rl = mmio_read32(pcie_base + remap);
    u64 size = code >= 0x1C ? 1ull << (code - 0x1C + 12) : code ? 1ull << (code + 15) : 0;
    if (!size || !(rl & 1)) return 0;
    *pci = (u64)mmio_read32(pcie_base + bar + 4) << 32 | (lo & ~0xFFFu);
    *cpu = (u64)mmio_read32(pcie_base + remap + 4) << 32 | (rl & ~0xFFFu);
    return size;
}

/* the offset RP1 sees our memory at, the way the firmware left it; else the device tree's */
static u64 rp1_dma_offset(int usb) {
    u64 page = (u64)dma_alloc(1), pci, cpu, size, off = fdt_dma_address_deep(usb, 0);
    int hit = 0;
    for (int w = 1; w <= 10 && pcie_base; w++)
        if ((size = pcie_inbound(w, &pci, &cpu))) {
            if (!hit && page >= cpu && page - cpu < size) { off = pci - cpu; hit = 1; }
        }
    if (page) dma_free((void *)page, 1);
    if (pcie_base && !hit) klog("USB: no inbound window holds device memory %p -- using the device tree's", page);
    return off;
}

/* RP1 is device 0 on bus 1 */
static u32 rp1_cfg(int off) {
    mmio_write32(pcie_base + PCIE_CFG_INDEX, 1u << 20);
    return mmio_read32(pcie_base + PCIE_CFG_DATA + (u64)(off & 0xFFC));
}
static void rp1_cfg_write(int off, u32 v) {
    mmio_write32(pcie_base + PCIE_CFG_INDEX, 1u << 20);
    mmio_write32(pcie_base + PCIE_CFG_DATA + (u64)(off & 0xFFC), v);
}

/* outbound window w: processor addresses [*cpu, *end) go to PCI address *pci; 0 = off */
static int pcie_window(int w, u64 *cpu, u64 *end, u64 *pci) {
    u32 bl = mmio_read32(pcie_base + PCIE_WIN_BL(w));
    u64 base_mb = (u64)(mmio_read32(pcie_base + PCIE_WIN_BHI(w)) & 0xFF) << 12 | ((bl >> 4) & 0xFFF);
    u64 limit_mb = (u64)(mmio_read32(pcie_base + PCIE_WIN_LHI(w)) & 0xFF) << 12 | (bl >> 20);
    if (limit_mb < base_mb || !(base_mb | limit_mb)) return 0;
    *cpu = base_mb << 20;
    *end = (limit_mb + 1) << 20;
    *pci = (u64)mmio_read32(pcie_base + PCIE_WIN_HI(w)) << 32 | mmio_read32(pcie_base + PCIE_WIN_LO(w));
    return 1;
}

/* no outbound window from the firmware: window 0 as the device tree's first memory range
   (Linux: brcm_pcie_set_outbound_win) */
static void pcie_window_from_tree(int pcie) {
    int len;
    const u8 *r = fdt_prop(pcie, "ranges", &len);
    for (int i = 0; r && i + 28 <= len; i += 28) {   /* <flags pci-hi pci-lo cpu-hi cpu-lo size-hi size-lo> */
        u64 pci = fdt_cells(r + i + 4, 2), cpu = fdt_cells(r + i + 12, 2), size = fdt_cells(r + i + 20, 2);
        u64 base_mb = cpu >> 20, limit_mb = (cpu + size - 1) >> 20;
        if ((fdt_be32(r + i) >> 24 & 3) != 2 || !size) continue;
        mmio_write32(pcie_base + PCIE_WIN_LO(0), (u32)pci);
        mmio_write32(pcie_base + PCIE_WIN_HI(0), (u32)(pci >> 32));
        mmio_write32(pcie_base + PCIE_WIN_BL(0), (u32)(limit_mb & 0xFFF) << 20 | (u32)(base_mb & 0xFFF) << 4);
        mmio_write32(pcie_base + PCIE_WIN_BHI(0), (u32)(base_mb >> 12) & 0xFF);
        mmio_write32(pcie_base + PCIE_WIN_LHI(0), (u32)(limit_mb >> 12) & 0xFF);
        klog("USB: no PCIe window from the firmware: window 0 set to %p -> PCI %p (%lu MB)", cpu, pci, size >> 20);
        return;
    }
}

/* Where RP1's peripherals (its BAR1) really are for the processor -- the way the
   firmware left PCIe, not where Linux's device tree would put them. 0 = not reachable.
   Every step goes into the log: this is the part a real Pi can surprise us with. */
static u64 rp1_find(int usb) {
    static int done;
    static u64 found;
    int pcie = fdt_parent(fdt_parent(usb));
    u32 st, id, cmd, bar1;
    u64 cpu, end, pci;
    if (done) return found;
    done = 1;
    if (pcie < 0 || !fdt_is_compatible(pcie, "brcm,bcm2712-pcie") || !fdt_reg(pcie, 0, &pcie_base, 0)) {
        u64 a;
        return found = fdt_reg(usb, 0, &a, 0) ? a - 0x200000 : 0;   /* no BCM2712 PCIe: trust the device tree */
    }
    st = mmio_read32(pcie_base + PCIE_STATUS);
    if ((st & 0x30) != 0x30) {
        klog("USB: RP1 not reachable (PCIe link down, %08x) -- config.txt needs pciex4_reset=0", st);
        return 0;
    }
    {   /* the root port: bus numbers 0 -> 1..1 (else config reads for RP1 never leave it),
           memory and bus master on -- what Linux's PCI core sets up */
        u32 bus = mmio_read32(pcie_base + 0x18), rc = mmio_read32(pcie_base + 4);
        if ((bus & 0xFFFF00) != 0x010100) mmio_write32(pcie_base + 0x18, (bus & 0xFF000000) | 0x010100);
        if ((rc & 6) != 6) mmio_write32(pcie_base + 4, (rc & 0xFFFF) | 6);
    }
    if (!pcie_window(0, &cpu, &end, &pci)) pcie_window_from_tree(pcie);
    id = rp1_cfg(0);
    cmd = rp1_cfg(4);
    bar1 = rp1_cfg(0x14) & ~0xFu;
    if ((id & 0xFFFF) != 0x1DE4)
        klog("USB: PCIe link up (%08x); device %04x:%04x, BAR1 %08x", st, id & 0xFFFF, id >> 16, rp1_cfg(0x14));
    if ((id & 0xFFFF) != 0x1DE4) { klog("USB: the device behind PCIe is not RP1"); return 0; }
    /* the window that holds BAR1 */
    for (int w = 0; w < 4; w++)
        if (pcie_window(w, &cpu, &end, &pci) && bar1 >= pci && bar1 - pci < end - cpu) {
            found = cpu + (bar1 - pci);
            break;
        }
    if (!found && pcie_window(0, &cpu, &end, &pci) && end - cpu >= 0x400000) {
        /* BAR1 lies in no window: put it at the start of window 0 */
        klog("USB: RP1's BAR1 is outside every window: moving it to PCI %p", pci);
        rp1_cfg_write(0x14, (u32)pci);
        found = cpu;
    }
    if (!found) { klog("USB: no PCIe window for RP1"); return 0; }
    if ((cmd & 6) != 6) {                               /* memory answers + RP1 may read our memory */
        rp1_cfg_write(4, (cmd & 0xFFFF) | 6);
        klog("USB: RP1 switched on for memory and DMA (command %04x)", rp1_cfg(4) & 0xFFFF);
    }
    {   /* the root port too must pass RP1's reads of our memory on */
        u32 rc = mmio_read32(pcie_base + 4);
        if ((rc & 6) != 6) mmio_write32(pcie_base + 4, (rc & 0xFFFF) | 6);
    }
    return found;
}

static void rp1_usb(int node) {
    u64 base, size, rp1;
    u32 id, gctl;
    if (!fdt_reg(node, 0, &base, &size) || !(rp1 = rp1_find(node))) return;
    /* the device tree's address minus where it thinks RP1 starts (PCI 0 -> 0x1f_0000_0000) */
    base = rp1 + (base & 0x3FFFFF);
    id = mmio_read32(base + DWC3_GSNPSID);
    if ((id >> 16) != 0x5533 && (id >> 20) != 0x333) { klog("USB: no DWC3 answers at %p (%08x)", base, id); return; }
    gctl = mmio_read32(base + DWC3_GCTL);
    if ((gctl & 0x3000) != 0x1000) mmio_write32(base + DWC3_GCTL, (gctl & ~0x3000u) | 0x1000);   /* host */
    dma_bus_offset = rp1_dma_offset(node);
    klog("USB: RP1 controller at %p (DWC3 %08x), memory seen at +%p", base, id, dma_bus_offset);
    usb_add_mmio(base);
}

void hardware_start(void) {
    int n, rp1 = 0;
    for (n = fdt_find_compatible("snps,dwc3", -1); n >= 0; n = fdt_find_compatible("snps,dwc3", n)) { rp1 = 1; rp1_usb(n); }
    if ((n = fdt_find_compatible("pci-host-ecam-generic", -1)) >= 0) ecam_scan(n);
    if ((n = fdt_find_compatible("raspberrypi,rp1-gem", -1)) >= 0) {   /* the network socket */
        u64 reg, rp1 = rp1_find(n);
        if (rp1 && fdt_reg(n, 0, &reg, 0)) gem_start(n, rp1 + (reg & 0x3FFFFF), rp1);
    }
    {
        int g = fdt_find_compatible("raspberrypi,rp1-gem", -1);
        thermal_start(g >= 0 ? rp1_find(g) : 0);   /* the sensor is in the chip; the fan needs RP1 */
        gpio_start(g >= 0 ? rp1_find(g) : 0);
    }
    if (rp1 && !usb_controllers()) klog("USB: no controller started -- no keyboard on this Pi");
}
