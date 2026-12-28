/* Colibri Lite -- reading the device tree.
   On ARM there is no PCI list or ACPI to ask what is where: the firmware
   (Raspberry Pi) or the emulator (QEMU) hands over a "device tree" -- a
   small binary file that lists memory, the interrupt controller, the serial
   port, the screen ... with their addresses. Its address comes in x0.

   Format (devicetree.org, "flattened device tree"): a header, a block of
   tokens (begin node + name, property + length + name + value, end node)
   and a block of property names. All numbers are big-endian.

   This file only reads bytes one at a time: it also runs before the MMU is
   on, when the processor treats all memory as device memory and does not
   allow unaligned reads. A node is named by its offset in the token block. */
#include "kernel.h"

#define FDT_BEGIN_NODE 1
#define FDT_END_NODE   2
#define FDT_PROP       3
#define FDT_NOP        4
#define FDT_END        9

static const u8 *fdt_blob, *fdt_tok, *fdt_str;
static u32 fdt_tok_size;
u64 fdt_address, fdt_total;            /* where it is and how big (memory.c keeps it) */

static u32 fdt_be32(const u8 *p) { return (u32)p[0] << 24 | (u32)p[1] << 16 | (u32)p[2] << 8 | p[3]; }
static u64 fdt_cells(const u8 *p, int n) {
    u64 v = 0;
    while (n-- > 0) { v = v << 32 | fdt_be32(p); p += 4; }
    return v;
}
static int fdt_slen(const char *s) { int n = 0; while (s[n]) n++; return n; }
static int fdt_seq(const char *a, const char *b) { while (*a && *a == *b) { a++; b++; } return *a == *b; }
static u32 fdt_align4(u32 v) { return (v + 3) & ~3u; }

/* 1 = a device tree is there */
int fdt_init(u64 addr) {
    const u8 *h = (const u8 *)addr;
    if (!addr || (addr & 3) || fdt_be32(h) != 0xD00DFEED) return 0;
    fdt_blob = h;
    fdt_address = addr;
    fdt_total = fdt_be32(h + 4);
    fdt_tok = h + fdt_be32(h + 8);
    fdt_str = h + fdt_be32(h + 12);
    fdt_tok_size = fdt_be32(h + 36);
    return 1;
}

static u32 fdt_token(int off) { return off >= 0 && (u32)off + 4 <= fdt_tok_size ? fdt_be32(fdt_tok + off) : FDT_END; }
const char *fdt_name(int node) { return (const char *)fdt_tok + node + 4; }
static int fdt_body(int node) { return node + 4 + fdt_align4(fdt_slen(fdt_name(node)) + 1); }

/* After the properties of a node: its first child (or its end) */
static int fdt_after_props(int node) {
    int off = fdt_body(node);
    for (;;) {
        u32 t = fdt_token(off);
        if (t == FDT_PROP) off += 12 + fdt_align4(fdt_be32(fdt_tok + off + 4));
        else if (t == FDT_NOP) off += 4;
        else return off;
    }
}

/* Behind a whole node with all its children; -1 = broken */
static int fdt_skip(int node) {
    int depth = 0, off = node;
    for (int guard = 0; guard < 1000000; guard++) {
        u32 t = fdt_token(off);
        if (t == FDT_BEGIN_NODE) { depth++; off = fdt_body(off); }
        else if (t == FDT_END_NODE) { off += 4; if (--depth == 0) return off; }
        else if (t == FDT_PROP) off += 12 + fdt_align4(fdt_be32(fdt_tok + off + 4));
        else if (t == FDT_NOP) off += 4;
        else return -1;
    }
    return -1;
}

int fdt_root(void) {
    int off = 0;
    if (!fdt_blob) return -1;
    while (fdt_token(off) == FDT_NOP) off += 4;
    return fdt_token(off) == FDT_BEGIN_NODE ? off : -1;
}

int fdt_child(int node) {
    int off = node < 0 ? -1 : fdt_after_props(node);
    return fdt_token(off) == FDT_BEGIN_NODE ? off : -1;
}

int fdt_sibling(int node) {
    int off = node < 0 ? -1 : fdt_skip(node);
    while (fdt_token(off) == FDT_NOP) off += 4;
    return fdt_token(off) == FDT_BEGIN_NODE ? off : -1;
}

/* Every node, one after the other (start with -1) */
int fdt_next(int node) {
    int off = node < 0 ? fdt_root() : fdt_body(node);
    if (node < 0) return off;
    for (;;) {
        u32 t = fdt_token(off);
        if (t == FDT_BEGIN_NODE) return off;
        if (t == FDT_PROP) off += 12 + fdt_align4(fdt_be32(fdt_tok + off + 4));
        else if (t == FDT_NOP || t == FDT_END_NODE) off += 4;
        else return -1;
    }
}

const u8 *fdt_prop(int node, const char *name, int *len) {
    int off;
    if (node < 0) return 0;
    off = fdt_body(node);
    for (;;) {
        u32 t = fdt_token(off);
        if (t == FDT_PROP) {
            u32 l = fdt_be32(fdt_tok + off + 4);
            if (fdt_seq((const char *)fdt_str + fdt_be32(fdt_tok + off + 8), name)) {
                if (len) *len = (int)l;
                return fdt_tok + off + 12;
            }
            off += 12 + fdt_align4(l);
        } else if (t == FDT_NOP) off += 4;
        else return 0;
    }
}

u32 fdt_prop_u32(int node, const char *name, u32 fallback) {
    int len;
    const u8 *p = fdt_prop(node, name, &len);
    return p && len >= 4 ? fdt_be32(p) : fallback;
}

/* the parent: walk from the root and remember the way */
int fdt_parent(int node) {
    int stack[32], depth = 0, off = fdt_root();
    for (int guard = 0; off >= 0 && guard < 1000000; guard++) {
        u32 t = fdt_token(off);
        if (t == FDT_BEGIN_NODE) {
            if (off == node) return depth ? stack[depth - 1] : -1;
            if (depth < 32) stack[depth] = off;
            depth++;
            off = fdt_body(off);
        } else if (t == FDT_END_NODE) { depth--; off += 4; }
        else if (t == FDT_PROP) off += 12 + fdt_align4(fdt_be32(fdt_tok + off + 4));
        else if (t == FDT_NOP) off += 4;
        else return -1;
    }
    return -1;
}

/* "compatible" is a list of names, one after the other */
int fdt_is_compatible(int node, const char *what) {
    int len, i = 0;
    const u8 *p = fdt_prop(node, "compatible", &len);
    if (!p) return 0;
    while (i < len) {
        if (fdt_seq((const char *)p + i, what)) return 1;
        i += fdt_slen((const char *)p + i) + 1;
    }
    return 0;
}

int fdt_enabled(int node) {
    int len;
    const u8 *p = fdt_prop(node, "status", &len);
    return !p || fdt_seq((const char *)p, "okay") || fdt_seq((const char *)p, "ok");
}

/* the first switched-on node that is compatible with "what", after "from" (-1 = from the start) */
int fdt_find_compatible(const char *what, int from) {
    for (int n = fdt_next(from); n >= 0; n = fdt_next(n))
        if (fdt_is_compatible(n, what) && fdt_enabled(n)) return n;
    return -1;
}

/* name matches "memory" or "memory@40000000" */
static int fdt_name_is(int node, const char *want, int want_len) {
    const char *n = fdt_name(node);
    int has_at = 0;
    for (int i = 0; i < want_len; i++) {
        if (n[i] != want[i]) return 0;
        if (want[i] == '@') has_at = 1;
    }
    return n[want_len] == 0 || (n[want_len] == '@' && !has_at);
}

/* a node by its path, e.g. "/chosen" or "/soc/serial@7d001000" */
int fdt_path(const char *path) {
    int node = fdt_root();
    while (node >= 0 && *path) {
        int n = 0, c;
        while (*path == '/') path++;
        if (!*path) break;
        while (path[n] && path[n] != '/') n++;
        for (c = fdt_child(node); c >= 0 && !fdt_name_is(c, path, n); c = fdt_sibling(c)) ;
        node = c;
        path += n;
    }
    return node;
}

int fdt_by_phandle(u32 ph) {
    for (int n = fdt_next(-1); n >= 0; n = fdt_next(n))
        if (fdt_prop_u32(n, "phandle", 0) == ph || fdt_prop_u32(n, "linux,phandle", 0) == ph) return n;
    return -1;
}

static int fdt_address_cells(int bus) { return (int)fdt_prop_u32(bus, "#address-cells", 2); }
static int fdt_size_cells(int bus) { return (int)fdt_prop_u32(bus, "#size-cells", 1); }

/* An address on the bus of "node"'s parent, as the processor sees it: through
   the "ranges" of every bus above (a missing "ranges" is taken as 1:1) */
u64 fdt_translate(int node, u64 addr) {
    int bus = fdt_parent(node);
    while (bus >= 0) {
        int up = fdt_parent(bus), len;
        const u8 *r;
        if (up < 0) break;                       /* the root: processor addresses */
        r = fdt_prop(bus, "ranges", &len);
        if (r && len > 0) {
            int ca = fdt_address_cells(bus), pa = fdt_address_cells(up), sc = fdt_size_cells(bus);
            int step = (ca + pa + sc) * 4, found = 0;
            for (int i = 0; i + step <= len; i += step) {
                u64 child = fdt_cells(r + i, ca), parent = fdt_cells(r + i + ca * 4, pa), size = fdt_cells(r + i + (ca + pa) * 4, sc);
                if (ca == 3) child &= 0xFFFFFFFFFFFFull;   /* PCI: leave out the flags cell */
                if (addr >= child && addr - child < size) { addr = addr - child + parent; found = 1; break; }
            }
            if (!found) return addr;
        }
        bus = up;
    }
    return addr;
}

/* entry nr of "reg", translated; 1 = there */
int fdt_reg(int node, int nr, u64 *addr, u64 *size) {
    int len, bus = fdt_parent(node), ac, sc;
    const u8 *p = fdt_prop(node, "reg", &len);
    if (!p || bus < 0) return 0;
    ac = fdt_address_cells(bus);
    sc = fdt_size_cells(bus);
    if ((nr + 1) * (ac + sc) * 4 > len) return 0;
    p += nr * (ac + sc) * 4;
    *addr = fdt_translate(node, fdt_cells(p, ac));
    if (size) *size = fdt_cells(p + ac * 4, sc);
    return 1;
}

/* A processor address as one bus hands it down to its children: through its
   "dma-ranges" (none: 1:1). PCI addresses: the flags cell is left out. */
static u64 fdt_dma_down(int bus, u64 addr) {
    int up = bus >= 0 ? fdt_parent(bus) : -1, len;
    const u8 *r = bus >= 0 ? fdt_prop(bus, "dma-ranges", &len) : 0;
    if (r && len > 0 && up >= 0) {
        int ca = fdt_address_cells(bus), pa = fdt_address_cells(up), sc = fdt_size_cells(bus), step = (ca + pa + sc) * 4;
        for (int i = 0; i + step <= len; i += step) {
            u64 child = fdt_cells(r + i, ca), parent = fdt_cells(r + i + ca * 4, pa), size = fdt_cells(r + i + (ca + pa) * 4, sc);
            if (ca == 3) child &= 0xFFFFFFFFFFFFull;
            if (pa == 3) parent &= 0xFFFFFFFFFFFFull;
            if (addr >= parent && addr - parent < size) return addr - parent + child;
        }
    }
    return addr;
}

/* A device address seen from the device (DMA, e.g. the VideoCore mailbox):
   through "dma-ranges" of the bus above; 1:1 if there are none */
u64 fdt_dma_address(int node, u64 phys) { return fdt_dma_down(fdt_parent(node), phys); }

/* The same through every bus on the way down from the root -- for a device
   behind a bridge (Pi 5: USB inside RP1, behind PCIe: memory at +64 GB) */
u64 fdt_dma_address_deep(int node, u64 phys) {
    int chain[16], n = 0;
    for (int b = fdt_parent(node); b >= 0 && fdt_parent(b) >= 0 && n < 16; b = fdt_parent(b)) chain[n++] = b;
    while (n--) phys = fdt_dma_down(chain[n], phys);
    return phys;
}

/* Memory: every node "memory@..." with device_type "memory"; i = the i-th range */
int fdt_memory(int i, u64 *addr, u64 *size) {
    for (int n = fdt_next(-1); n >= 0; n = fdt_next(n)) {
        int len, k;
        const u8 *t = fdt_prop(n, "device_type", &len);
        if (!t || !fdt_seq((const char *)t, "memory")) continue;
        for (k = 0; fdt_reg(n, k, addr, size); k++) if (i-- == 0) return 1;
    }
    return 0;
}

/* Memory the kernel must not use: the header's list (/memreserve/), then
   /reserved-memory (firmware, the processor's EL3 part on the Pi) */
int fdt_reserved(int i, u64 *addr, u64 *size) {
    const u8 *m = fdt_blob ? fdt_blob + fdt_be32(fdt_blob + 16) : 0;
    int rm, c;
    for (; m; m += 16) {
        u64 a = fdt_cells(m, 2), s = fdt_cells(m + 8, 2);
        if (!a && !s) break;
        if (i-- == 0) { *addr = a; *size = s; return 1; }
    }
    rm = fdt_path("/reserved-memory");
    for (c = fdt_child(rm); c >= 0; c = fdt_sibling(c))
        for (int k = 0; fdt_reg(c, k, addr, size); k++) if (i-- == 0) return 1;
    return 0;
}

/* /chosen: what the firmware hands over (initramfs, the serial port for messages) */
int fdt_initrd(u64 *start, u64 *end) {
    int ch = fdt_path("/chosen"), l1, l2;
    const u8 *a = fdt_prop(ch, "linux,initrd-start", &l1), *b = fdt_prop(ch, "linux,initrd-end", &l2);
    if (!a || !b) return 0;
    *start = fdt_cells(a, l1 / 4);
    *end = fdt_cells(b, l2 / 4);
    return *end > *start;
}

/* the node of the console the firmware names ("serial10:115200n8" or a path) */
int fdt_stdout(void) {
    int len, n = 0;
    char path[128];
    const u8 *p = fdt_prop(fdt_path("/chosen"), "stdout-path", &len);
    if (!p) p = fdt_prop(fdt_path("/chosen"), "linux,stdout-path", &len);
    if (!p) return -1;
    while (n < 127 && p[n] && p[n] != ':') { path[n] = p[n]; n++; }
    path[n] = 0;
    if (path[0] != '/') {                       /* an alias */
        const u8 *a = fdt_prop(fdt_path("/aliases"), path, &len);
        if (!a) return -1;
        return fdt_path((const char *)a);
    }
    return fdt_path(path);
}
