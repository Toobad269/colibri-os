/* Colibri Lite -- memory on ARM64.
   - Where memory is: the device tree (memory@... nodes), minus what is taken:
     our kernel, the device tree itself, the initramfs, the screen, and what
     the firmware keeps for itself (/memreserve/, /reserved-memory).
   - Page tables like on the PC (4 levels, 4 KB pages, address = real
     address), with ARM's bits. All 512 GB of the first level-0 entry start
     as device memory in 1 GB blocks (the Pi 5's devices sit at 64 GB); RAM
     becomes normal, cached memory in 2 MB blocks, the screen uncached.
   - The MMU goes on very early (boot.c): until then every read is a device
     read, slow and picky about alignment. The first tables come from a
     pool inside the kernel, because there is no page allocator yet. */
#include "kernel.h"

int fdt_memory(int i, u64 *addr, u64 *size);
int fdt_reserved(int i, u64 *addr, u64 *size);
extern u64 fdt_address, fdt_total;
extern char _start[], _end[];
u64 initrd_start, initrd_end;

/* descriptor bits (arch.h explains them) */
#define D_TABLE     3ull                    /* level 0-2: next table; level 3: page */
#define D_BLOCK     1ull                    /* level 1-2: 1 GB / 2 MB in one go */
#define D_ATTR(i)   ((u64)(i) << 2)         /* MAIR index: 0 normal, 1 device, 2 uncached */
#define D_INNER     (3ull << 8)
#define D_AF        (1ull << 10)
#define D_PXN       (1ull << 53)
#define D_UXN       (1ull << 54)
#define D_ADDR      0x0000FFFFFFFFF000ull
#define MAIR_VALUE  0x044400FFull           /* 0: normal write-back, 1: device nGnRnE, 2: normal uncached, 3: device nGnRE */

/* what a kernel block looks like (kind: 0 normal, 1 write-combining = uncached normal, 2 device) */
static u64 block_bits(int kind) {
    if (kind == 2) return D_BLOCK | D_ATTR(1) | D_AF | D_PXN | D_UXN;
    if (kind == 1) return D_BLOCK | D_ATTR(2) | D_INNER | D_AF | D_PXN | D_UXN;
    return D_BLOCK | D_ATTR(0) | D_INNER | D_AF | D_UXN;   /* programs (EL0) may not run kernel memory */
}

#define PT_POOL 48
static u64 pt_pool[PT_POOL][512] __attribute__((aligned(4096)));
static int pt_pool_used;

static u64 *pt_new(void) {
    u64 *t = 0;
    if (pt_pool_used < PT_POOL) t = pt_pool[pt_pool_used++];
    else if (page_bitmap) t = (u64 *)page_alloc();
    if (!t) panic("No memory for page tables");
    for (int i = 0; i < 512; i++) t[i] = 0;
    return t;
}

static int mmu_is_on(void) { return sysreg_read(sctlr_el1) & 1; }

/* change a live entry: break, forget, make (the ARM rules for changing a mapping) */
static void pt_set(u64 *e, u64 v) {
    if (*e == v) return;
    if ((*e & 1) && mmu_is_on()) {
        *e = 0;
        __asm__ volatile("dsb ishst; tlbi vmalle1is; dsb ish; isb" ::: "memory");
    }
    *e = v;
    __asm__ volatile("dsb ishst; isb" ::: "memory");
}

/* the level-2 table behind a level-1 entry; a 1 GB block is split into 512 blocks of 2 MB */
static u64 *pt_level2(u64 *l1e, u64 gb_addr) {
    u64 *t;
    if ((*l1e & 3) == D_TABLE) return (u64 *)(*l1e & D_ADDR);
    t = pt_new();
    if (*l1e & 1) for (int i = 0; i < 512; i++) t[i] = (gb_addr + ((u64)i << 21)) | (*l1e & ~D_ADDR);
    __asm__ volatile("dsb ishst" ::: "memory");
    pt_set(l1e, (u64)t | D_TABLE);
    return t;
}

/* virtual = physical from addr to addr+size, in 2 MB steps (kind: see block_bits) */
void map_range(u64 addr, u64 size, int kind) {
    u64 a, end = (addr + size + 0x1FFFFF) & ~0x1FFFFFull, bits = block_bits(kind);
    for (a = addr & ~0x1FFFFFull; a < end; a += 0x200000) {
        u64 *l1, *l1e;
        if (!kpml4) return;
        if (!(kpml4[(a >> 39) & 511] & 1)) kpml4[(a >> 39) & 511] = (u64)pt_new() | D_TABLE;
        l1 = (u64 *)(kpml4[(a >> 39) & 511] & D_ADDR);
        l1e = &l1[(a >> 30) & 511];
        if ((*l1e & 3) == D_BLOCK && (*l1e & ~D_ADDR) == bits) {   /* the whole GB is like that already */
            a = (a | 0x3FFFFFFF) - 0x1FFFFF;
            continue;
        }
        pt_set(&pt_level2(l1e, a & ~0x3FFFFFFFull)[(a >> 21) & 511], a | bits);
    }
}

/* --- The MMU on (from boot.c, before anything else needs speed) ---------- */
void mmu_on(BootInfo *info) {
    u64 a, s, l1, pa;
    int i;
    if (mmu_is_on()) {                             /* someone left it on: off first, we make our own */
        sysreg_write(sctlr_el1, sysreg_read(sctlr_el1) & ~5ull);
        isb();
    }
    kpml4 = pt_new();
    l1 = (u64)pt_new();
    kpml4[0] = l1 | D_TABLE;
    for (i = 0; i < 512; i++) ((u64 *)l1)[i] = ((u64)i << 30) | block_bits(2);
    for (i = 0; fdt_memory(i, &a, &s); i++) map_range(a, s, 0);
    if (!i) map_range((u64)_start, 64ull << 20, 0);   /* no memory in the device tree: at least ourselves */
    if (info->fb_addr) map_range(info->fb_addr, info->fb_size, 1);

    /* Lines in the data cache from the firmware's time would hide what we
       wrote with the cache off: forget them (the cache is off: nothing is lost) */
    for (a = (u64)_start & ~63ull; a < (u64)_end; a += 64) __asm__ volatile("dc ivac, %0" ::"r"(a));
    __asm__ volatile("dsb sy" ::: "memory");

    pa = sysreg_read(id_aa64mmfr0_el1) & 7;       /* how many address bits the processor has */
    if (pa > 5) pa = 5;
    sysreg_write(mair_el1, MAIR_VALUE);
    sysreg_write(tcr_el1, 16ull | (1ull << 8) | (1ull << 10) | (3ull << 12) | (1ull << 23) | (pa << 32));
    sysreg_write(ttbr0_el1, (u64)kpml4);
    __asm__ volatile("dsb ish; tlbi vmalle1; dsb ish; isb; ic iallu; dsb ish; isb" ::: "memory");
    /* MMU, data and instruction cache on; programs may use WFI/WFE, read
       CTR_EL0 and clean caches (DZE, UCT, UCI); SPAN: the kernel may touch program memory */
    sysreg_write(sctlr_el1, 0x30D00800ull | 1 | (1 << 2) | (1 << 12) | (1 << 14) | (1 << 15) | (1 << 16) | (1 << 18) | (1 << 26));
    isb();
}

/* --- The page bitmap (memory.c) from the device tree ---------------------- */
static void range_reserve(u64 start, u64 size) {
    u64 p, end = (start + size + PAGE_SIZE - 1) / PAGE_SIZE;
    for (p = start / PAGE_SIZE; p < end && p < bitmap_pages; p++)
        if (!page_is_used(p)) { page_mark_used(p); free_pages--; }
}

static int overlaps(u64 a, u64 n, u64 b, u64 m) { return a < b + m && b < a + n; }

/* is [a, a+n) free of everything that is taken? */
static int range_free(BootInfo *info, u64 a, u64 n) {
    u64 r, s;
    if (overlaps(a, n, (u64)_start, (u64)_end - (u64)_start)) return 0;
    if (overlaps(a, n, fdt_address, fdt_total)) return 0;
    if (initrd_end && overlaps(a, n, initrd_start, initrd_end - initrd_start)) return 0;
    if (info->fb_addr && overlaps(a, n, info->fb_addr, info->fb_size)) return 0;
    for (int i = 0; fdt_reserved(i, &r, &s); i++) if (overlaps(a, n, r, s)) return 0;
    return 1;
}

void memory_init(BootInfo *info) {
    u64 a, s, top = 0, bytes;
    int i;
    for (i = 0; fdt_memory(i, &a, &s); i++) if (a + s > top) top = a + s;
    bitmap_pages = top / PAGE_SIZE;
    bytes = (((bitmap_pages + 63) / 64) * 8 + PAGE_SIZE - 1) & ~(PAGE_SIZE - 1);

    /* Room for the bitmap: the first free place above 1 MB (behind the kernel, if that is free) */
    for (i = -1; !page_bitmap && (i < 0 || fdt_memory(i, &a, &s)); i++) {
        u64 c = i < 0 ? (((u64)_end + PAGE_SIZE - 1) & ~(PAGE_SIZE - 1)) : (a < 0x100000 ? 0x100000 : a);
        u64 lim = i < 0 ? c + bytes : a + s;
        for (; c + bytes <= lim; c += PAGE_SIZE)
            if (range_free(info, c, bytes)) { page_bitmap = (u64 *)c; break; }
    }
    if (!page_bitmap) panic("No room for the memory list");
    memset(page_bitmap, 0xFF, bytes);

    for (i = 0; fdt_memory(i, &a, &s); i++) {
        total_pages += s / PAGE_SIZE;
        range_release(a, s / PAGE_SIZE);
    }
    range_reserve((u64)_start, (u64)_end - (u64)_start);      /* the kernel (with its first page tables) */
    range_reserve(fdt_address, fdt_total);
    if (initrd_end) range_reserve(initrd_start, initrd_end - initrd_start);
    if (info->fb_addr) range_reserve(info->fb_addr, info->fb_size);
    for (i = 0; fdt_reserved(i, &a, &s); i++) range_reserve(a, s);
    range_reserve((u64)page_bitmap, bytes);
    search_start = 256;
}

void memory_release_boot_services(BootInfo *info) { (void)info; }   /* (UEFI only) */

/* --- Memory for devices (usb.c) -----------------------------------------------
   The Pi 5's RP1 (USB, Ethernet) sits behind PCIe and does not see the
   processor's caches: what it reads could still be in a cache, what it wrote
   could be hidden behind an old cache line. So devices get their own pool of
   8 MB that is mapped uncached (in 2 MB blocks, like the rest of RAM), and
   every page of it comes from here. Made at the first request. */
#define DMA_POOL_PAGES 2048
u64 dma_bus_offset;                                  /* set by rp1.c (Pi 5: +64 GB) */
static u64 dma_pool;
static u8 dma_used[DMA_POOL_PAGES];

static int dma_pool_make(void) {
    u64 raw = pages_alloc(DMA_POOL_PAGES + 512), a, end;
    if (!raw) { klog("Device memory: no room for the pool"); return 0; }
    a = (raw + 0x1FFFFF) & ~0x1FFFFFull;              /* on a 2 MB line: whole blocks change */
    end = a + DMA_POOL_PAGES * (u64)PAGE_SIZE;
    if (a > raw) pages_free(raw, (a - raw) / PAGE_SIZE);
    if (raw + (DMA_POOL_PAGES + 512) * (u64)PAGE_SIZE > end) pages_free(end, (raw + (DMA_POOL_PAGES + 512) * (u64)PAGE_SIZE - end) / PAGE_SIZE);
    map_range(a, DMA_POOL_PAGES * (u64)PAGE_SIZE, 1);   /* uncached from now on */
    __asm__ volatile("dsb ish; tlbi vmalle1; dsb ish; isb" ::: "memory");
    /* lines from the cached time: write back and forget (by address, also for uncached memory) */
    for (u64 l = a; l < end; l += 64) __asm__ volatile("dc civac, %0" ::"r"(l));
    __asm__ volatile("dsb sy" ::: "memory");
    dma_pool = a;
    klog("Device memory: %lu KB uncached at %p", (u64)DMA_POOL_PAGES * PAGE_SIZE >> 10, a);
    return 1;
}

void *dma_alloc(int pages) {
    int run = 0;
    if (pages <= 0 || (!dma_pool && !dma_pool_make())) return 0;
    for (int i = 0; i < DMA_POOL_PAGES; i++) {
        run = dma_used[i] ? 0 : run + 1;
        if (run == pages) {
            int first = i - pages + 1;
            u64 *w = (u64 *)(dma_pool + (u64)first * PAGE_SIZE);
            for (int k = first; k <= i; k++) dma_used[k] = 1;
            for (u64 k = 0; k < (u64)pages * PAGE_SIZE / 8; k++) w[k] = 0;
            return w;
        }
    }
    klog("Device memory: the pool is full (%d pages wanted)", pages);
    return 0;
}

void dma_free(void *p, int pages) {
    u64 first = ((u64)p - dma_pool) / PAGE_SIZE;
    if (!p || (u64)p < dma_pool || first + (u64)pages > DMA_POOL_PAGES) return;
    for (u64 k = first; k < first + (u64)pages; k++) dma_used[k] = 0;
}
