/* Colibri Lite -- memory.
   1. Physical memory: a list (bitmap) with one bit per 4 KB page.
      0 = free, 1 = used.
   2. Page tables: Colibri builds its own. For now the kernel sees memory
      exactly as it really is (address = real address). Building them and
      finding out where memory is belongs to the processor and the firmware:
      kernel/arch/<processor>/memory.c (memory_init, map_range).
   3. kmalloc: small pieces for the kernel. */
#include "kernel.h"

static u64 *page_bitmap;
static u64 bitmap_pages;        /* the bitmap covers this many pages */
static u64 total_pages, free_pages;
static u64 search_start;

static void page_mark_used(u64 p) { page_bitmap[p >> 6] |= 1ull << (p & 63); }
static void page_mark_free(u64 p) { page_bitmap[p >> 6] &= ~(1ull << (p & 63)); }
static int page_is_used(u64 p) { return (page_bitmap[p >> 6] >> (p & 63)) & 1; }

/* Release the pages of a range; everything below 1 MB stays reserved
   (that space is needed later for waking up further cores). */
static void range_release(u64 start, u64 pages) {
    u64 p;
    for (p = start / PAGE_SIZE; p < start / PAGE_SIZE + pages && p < bitmap_pages; p++) {
        if (p < 256 || !page_is_used(p)) continue;
        page_mark_free(p);
        free_pages++;
    }
}

static u64 *kpml4;                     /* the kernel's page tables (made by arch/<processor>/memory.c) */

u64 page_alloc(void) { return pages_alloc(1); }

/* n contiguous pages */
u64 pages_alloc(u64 count) {
    u64 p, run = 0, start = 0;
    for (p = search_start; p < bitmap_pages; p++) {
        if (count == 1 && page_bitmap[p >> 6] == ~0ull) { p |= 63; run = 0; continue; }
        if (page_is_used(p)) { run = 0; continue; }
        if (run == 0) start = p;
        if (++run == count) {
            u64 k;
            for (k = start; k < start + count; k++) page_mark_used(k);
            free_pages -= count;
            if (count == 1) search_start = start;
            return start * PAGE_SIZE;
        }
    }
    return 0;
}

void pages_free(u64 addr, u64 count) {
    u64 p;
    for (p = addr / PAGE_SIZE; p < addr / PAGE_SIZE + count; p++) {
        if (!page_is_used(p)) panic("Page freed twice");
        page_mark_free(p);
        free_pages++;
        if (p < search_start) search_start = p;
    }
}

u64 memory_total(void) { return total_pages * PAGE_SIZE; }
u64 memory_free(void) { return free_pages * PAGE_SIZE; }

/* --- kmalloc: simple and safe --------------------------------------------
   Small pieces come from a 64 KB block, big ones get their own pages.
   (Giving memory back comes with the programs.) */
static u8 *kmalloc_block;
static u64 kmalloc_left;

void *kmalloc(u64 size) {
    void *p;
    size = (size + 15) & ~15ull;
    if (size >= 16384) {
        u64 a = pages_alloc((size + PAGE_SIZE - 1) / PAGE_SIZE);
        if (!a) panic("Out of memory");
        return memset((void *)a, 0, size);
    }
    if (size > kmalloc_left) {
        u64 a = pages_alloc(16);
        if (!a) panic("Out of memory");
        kmalloc_block = (u8 *)a;
        kmalloc_left = 16 * PAGE_SIZE;
    }
    p = kmalloc_block;
    kmalloc_block += size;
    kmalloc_left -= size;
    return memset(p, 0, size);
}

u64 *kernel_pml4(void) { return kpml4; }
