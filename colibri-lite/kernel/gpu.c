/* Graphics cards on the PCI bus: found, their memory windows, which one
   shows the picture. The device manager lists them; the crash guard keeps
   its vault in the picture card's spare memory. Colibri Lite has no
   graphics driver: the firmware's screen is all it draws on. */
#include "kernel.h"

typedef struct {
    u32 bus, dev, fn;
    u32 vendor, device, subsystem;      /* subsystem: vendor | device << 16 */
    u64 bar[6], bar_size[6];            /* memory windows (64-bit ones take two slots, the upper stays 0) */
    u32 irq;
} PciGpu;

#define MAX_GPUS 4
static PciGpu gpus[MAX_GPUS];
static int gpu_n;

/* Memory windows (BARs). With size = 1 also their sizes: that needs the
   usual trick of writing all ones and reading back, with the card's memory
   switched off for a moment (interrupts are off, nobody draws then). */
static void gpu_bars(PciGpu *g, int size) {
    u32 cmd = pci_read(g->bus, g->dev, g->fn, 4);
    int i;
    if (size) pci_write(g->bus, g->dev, g->fn, 4, cmd & ~3u);
    for (i = 0; i < 6; i++) {
        int off = 0x10 + 4 * i;
        u32 lo = pci_read(g->bus, g->dev, g->fn, off), hi = 0, slo, shi = 0;
        int is64 = (lo & 7) == 4;
        g->bar[i] = 0;
        g->bar_size[i] = 0;
        if (lo & 1) continue;                               /* I/O ports: not needed */
        if (is64 && i < 5) hi = pci_read(g->bus, g->dev, g->fn, off + 4);
        g->bar[i] = ((u64)hi << 32) | (lo & ~0xFu);
        if (size) {
            pci_write(g->bus, g->dev, g->fn, off, 0xFFFFFFFFu);
            slo = pci_read(g->bus, g->dev, g->fn, off) & ~0xFu;
            pci_write(g->bus, g->dev, g->fn, off, lo);
            if (is64 && i < 5) {
                pci_write(g->bus, g->dev, g->fn, off + 4, 0xFFFFFFFFu);
                shi = pci_read(g->bus, g->dev, g->fn, off + 4);
                pci_write(g->bus, g->dev, g->fn, off + 4, hi);
            } else shi = 0xFFFFFFFFu;
            g->bar_size[i] = ~(((u64)shi << 32) | slo) + 1;
        }
        if (is64) i++;                                      /* the upper half takes the next slot */
    }
    if (size) pci_write(g->bus, g->dev, g->fn, 4, cmd);
}

static void gpus_find(void) {
    int bus, dev, fn;
    gpu_n = 0;
    for (bus = 0; bus < 256; bus++)
        for (dev = 0; dev < 32; dev++)
            for (fn = 0; fn < 8; fn++) {
                u32 id = pci_read(bus, dev, fn, 0), cls;
                if ((id & 0xFFFF) == 0xFFFF) { if (fn == 0) break; continue; }
                cls = pci_read(bus, dev, fn, 8) >> 16;
                if ((cls >> 8) == 0x03 && gpu_n < MAX_GPUS) {        /* display controller */
                    PciGpu *g = &gpus[gpu_n++];
                    memset(g, 0, sizeof(*g));
                    g->bus = bus; g->dev = dev; g->fn = fn;
                    g->vendor = id & 0xFFFF;
                    g->device = id >> 16;
                    g->subsystem = pci_read(bus, dev, fn, 0x2C);
                    g->irq = pci_read(bus, dev, fn, 0x3C) & 0xFF;
                    gpu_bars(g, 0);
                }
                if (fn == 0 && !(pci_read(bus, dev, fn, 0x0C) & 0x800000)) break;
            }
}

/* Which card shows the picture right now? The one whose memory window
   contains the firmware's framebuffer. */
static int gpu_shows_screen(const PciGpu *g) {
    int i;
    for (i = 0; i < 6; i++)
        if (g->bar[i] && boot_info.fb_addr >= g->bar[i] && boot_info.fb_addr < g->bar[i] + (g->bar_size[i] ? g->bar_size[i] : 0x10000000ull))
            return 1;
    return 0;
}
