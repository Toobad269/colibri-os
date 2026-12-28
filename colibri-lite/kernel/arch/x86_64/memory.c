/* Colibri Lite -- memory on PCs: the firmware's (UEFI) memory map fills
   the page bitmap of kernel/memory.c, and the page tables are x86-64 ones
   (4 levels, 2 MB pages for the kernel, PAT for write-combining). */
#include "kernel.h"
#include "efi.h"

static int mem_usable(u32 type, int with_boot) {
    if (type == EfiConventionalMemory) return 1;
    if (with_boot && (type == EfiBootServicesCode || type == EfiBootServicesData)) return 1;
    return 0;
}

#define MMAP_ENTRY(info, i) ((EFI_MEMORY_DESCRIPTOR *)((info)->mmap + (i) * (info)->desc_size))

static u64 *page_table_new(void) {
    u64 a = page_alloc();
    if (!a) panic("No memory for page tables");
    memset((void *)a, 0, PAGE_SIZE);
    return (u64 *)a;
}

#define KP_PRESENT  1ull
#define KP_WRITE    2ull
#define KP_PWT      8ull        /* with the PAT change below: write-combining */
#define KP_HUGE     0x80ull     /* 2 MB page */

/* Map 2 MB pages from addr to addr+size so that virtual = physical */
void map_range(u64 addr, u64 size, int wc) {
    u64 a, end = (addr + size + 0x1FFFFF) & ~0x1FFFFFull;
    for (a = addr & ~0x1FFFFFull; a < end; a += 0x200000) {
        u64 *pdpt, *pd;
        int i4 = (a >> 39) & 511, i3 = (a >> 30) & 511, i2 = (a >> 21) & 511;
        if (!(kpml4[i4] & KP_PRESENT)) kpml4[i4] = (u64)page_table_new() | KP_PRESENT | KP_WRITE;
        pdpt = (u64 *)(kpml4[i4] & ~0xFFFull);
        if (!(pdpt[i3] & KP_PRESENT)) pdpt[i3] = (u64)page_table_new() | KP_PRESENT | KP_WRITE;
        pd = (u64 *)(pdpt[i3] & ~0xFFFull);
        /* wc 1 = write-combining (screen), 2 = no caching at all (device registers) */
        pd[i2] = a | KP_PRESENT | KP_WRITE | KP_HUGE | (wc == 1 ? KP_PWT : wc == 2 ? 0x18ull : 0);
    }
    __asm__ volatile("mov %%cr3, %%rax; mov %%rax, %%cr3" ::: "rax", "memory");
}

void memory_init(BootInfo *info) {
    u64 i, n = info->mmap_size / info->desc_size, top = 0, bytes, ram_top = 0;
    EFI_MEMORY_DESCRIPTOR *e;

    /* How far does memory reach? */
    for (i = 0; i < n; i++) {
        e = MMAP_ENTRY(info, i);
        u64 end = e->PhysicalStart + e->NumberOfPages * PAGE_SIZE;
        if (mem_usable(e->Type, 1) && end > top) top = end;
        if (e->Type != EfiMemoryMappedIO && e->Type != EfiMemoryMappedIOPortSpace &&
            e->Type != EfiReservedMemoryType && end > ram_top)
            ram_top = end;
    }
    bitmap_pages = top / PAGE_SIZE;
    bytes = ((bitmap_pages + 63) / 64) * 8;

    /* Room for the bitmap: a free range above 1 MB that is big enough */
    for (i = 0; i < n && !page_bitmap; i++) {
        e = MMAP_ENTRY(info, i);
        if (e->Type == EfiConventionalMemory && e->PhysicalStart >= 0x100000 && e->NumberOfPages * PAGE_SIZE >= bytes)
            page_bitmap = (u64 *)e->PhysicalStart;
    }
    if (!page_bitmap) halt_forever();
    memset(page_bitmap, 0xFF, bytes);

    /* Only release memory that is really free. What the firmware used for
       itself (including its page tables!) is added only once Colibri has
       its own tables. */
    for (i = 0; i < n; i++) {
        e = MMAP_ENTRY(info, i);
        if (mem_usable(e->Type, 1)) total_pages += e->NumberOfPages;
        if (mem_usable(e->Type, 0)) range_release(e->PhysicalStart, e->NumberOfPages);
    }
    for (i = (u64)page_bitmap / PAGE_SIZE; i < ((u64)page_bitmap + bytes + PAGE_SIZE - 1) / PAGE_SIZE; i++)
        if (!page_is_used(i)) { page_mark_used(i); free_pages--; }
    search_start = 256;

    /* Reprogram the PAT: entry 1 (PWT) = write-combining. That makes
       writing to the framebuffer fast. */
    wrmsr(0x277, (rdmsr(0x277) & ~0xFF00ull) | (0x01ull << 8));

    /* Our own page tables: the first 4 GB (devices live there too),
       all of RAM and the screen */
    kpml4 = page_table_new();
    map_range(0, 0x100000000ull, 0);
    if (ram_top > 0x100000000ull) map_range(0x100000000ull, ram_top - 0x100000000ull, 0);
    map_range(info->fb_addr, info->fb_size, 1);

    /* The very first page (address 0) stays unmapped: if the kernel
       accidentally goes through a null pointer, there is an immediate,
       clear error message instead of silent damage. */
    {
        u64 *pd = (u64 *)(((u64 *)(kpml4[0] & ~0xFFFull))[0] & ~0xFFFull);
        u64 *pt = page_table_new();
        for (i = 1; i < 512; i++) pt[i] = i * PAGE_SIZE | KP_PRESENT | KP_WRITE;
        pd[0] = (u64)pt | KP_PRESENT | KP_WRITE;
    }
    __asm__ volatile("mov %0, %%cr3" ::"r"(kpml4) : "memory");
}

void memory_release_boot_services(BootInfo *info) {
    u64 i, n = info->mmap_size / info->desc_size;
    for (i = 0; i < n; i++) {
        EFI_MEMORY_DESCRIPTOR *e = MMAP_ENTRY(info, i);
        if (e->Type == EfiBootServicesCode || e->Type == EfiBootServicesData)
            range_release(e->PhysicalStart, e->NumberOfPages);
    }
}

