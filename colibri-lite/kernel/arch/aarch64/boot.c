/* Colibri Lite -- starting on ARM64 (Raspberry Pi 5 / Compute Module 5, QEMU virt).

   The Pi 5's firmware (in its EEPROM) reads config.txt from the SD card,
   loads our kernel file (kernel_2712.img or the name in config.txt) and the
   initramfs, puts the device tree into memory and jumps to the first byte
   of the kernel: x0 = address of the device tree, processor at EL2, MMU
   off. QEMU's "-kernel" does the same. Both expect the header Linux uses
   for ARM64 kernels ("Image"): it is only a description, no Linux code.

   What happens here, in this order:
   1. EL2 -> EL1. A small EL2 part stays behind (el2_vectors): later the
      guard lives there, one level above the main system.
   2. Fix our own addresses: the kernel is linked for address 0 and may be
      loaded anywhere; the linker left a list of places that hold an
      address (.rela.dyn).
   3. A stack, then C: device tree, serial port, the ACT LED, the screen,
      the MMU, the log on the screen, the files from the initramfs.
   4. kernel_main (main.c) -- the same start as on a PC from there on. */
#include "kernel.h"

__asm__(
    ".section .head.text, \"ax\"\n"
    ".globl _start\n"
    "_start:\n"
    "    b       primary_entry\n"           /* code0: jump over the header */
    "    .long   0\n"                       /* code1 */
    "    .quad   0\n"                       /* text_offset: anywhere (2 MB aligned is best) */
    "    .quad   _image_size\n"             /* how much memory the kernel needs from its start */
    "    .quad   0xA\n"                     /* little endian, 4 KB pages, may be placed anywhere */
    "    .quad   0, 0, 0\n"
    "    .ascii  \"ARM\\x64\"\n"            /* magic */
    "    .long   0\n"
    "    .ascii  \"Colibri Lite ARM64 kernel\\0\"\n"
    ".p2align 3\n"
    "primary_entry:\n"
    "    msr     daifset, #15\n"            /* no interrupts of any kind yet */
    "    mov     x19, x0\n"                 /* the device tree */
    "    mrs     x0, CurrentEL\n"
    "    ubfx    x0, x0, #2, #2\n"
    "    adrp    x1, boot_el\n"
    "    add     x1, x1, :lo12:boot_el\n"
    "    str     x0, [x1]\n"
    "    cmp     x0, #2\n"
    "    b.ne    1f\n"
    "    bl      el2_to_el1\n"
    "1:\n"
    /* fix the addresses: R_AARCH64_RELATIVE entries say "add where we are" */
    "    adrp    x0, _start\n"
    "    add     x0, x0, :lo12:_start\n"
    "    adrp    x1, __rela_start\n"
    "    add     x1, x1, :lo12:__rela_start\n"
    "    adrp    x2, __rela_end\n"
    "    add     x2, x2, :lo12:__rela_end\n"
    "2:  cmp     x1, x2\n"
    "    b.hs    3f\n"
    "    ldp     x3, x4, [x1], #16\n"       /* where, which kind */
    "    ldr     x5, [x1], #8\n"            /* the value (relative to 0) */
    "    cmp     w4, #1027\n"
    "    b.ne    2b\n"
    "    add     x5, x5, x0\n"
    "    str     x5, [x0, x3]\n"
    "    b       2b\n"
    "3:  adrp    x0, boot_stack_top\n"
    "    add     x0, x0, :lo12:boot_stack_top\n"
    "    mov     sp, x0\n"
    "    mov     x29, #0\n"
    "    mov     x30, #0\n"
    "    mov     x0, x19\n"
    "    bl      arch_boot\n"
    "4:  wfe\n"
    "    b       4b\n"

    /* EL2 -> EL1: EL1 runs 64-bit, may use the timers and the floating-point
       unit, and sees the real processor id. EL2 keeps its own vectors. */
    ".globl el2_to_el1\n"
    "el2_to_el1:\n"
    "    mov     x0, #(1 << 31)\n"          /* HCR_EL2.RW: EL1 is AArch64; nothing trapped */
    "    msr     hcr_el2, x0\n"
    "    mrs     x0, cnthctl_el2\n"
    "    orr     x0, x0, #3\n"              /* EL1PCTEN, EL1PCEN */
    "    msr     cnthctl_el2, x0\n"
    "    msr     cntvoff_el2, xzr\n"
    "    mov     x0, #0x33ff\n"             /* CPTR_EL2: no traps (floating point) */
    "    msr     cptr_el2, x0\n"
    "    msr     hstr_el2, xzr\n"
    "    mrs     x0, midr_el1\n"
    "    msr     vpidr_el2, x0\n"
    "    mrs     x0, mpidr_el1\n"
    "    msr     vmpidr_el2, x0\n"
    "    mov     x0, #0x0800\n"             /* SCTLR_EL1: the bits that must be 1, MMU off */
    "    movk    x0, #0x30d0, lsl #16\n"
    "    msr     sctlr_el1, x0\n"
    "    adrp    x0, el2_vectors\n"
    "    add     x0, x0, :lo12:el2_vectors\n"
    "    msr     vbar_el2, x0\n"
    "    mov     x0, #0x3c5\n"              /* EL1h, interrupts masked */
    "    msr     spsr_el2, x0\n"
    "    msr     elr_el2, x30\n"
    "    isb\n"
    "    eret\n"

    /* EL2's vector table: for now only "hvc" from EL1 is answered (with
       -1, "not supported"); everything else stops the processor. This is
       where the guard will live. */
    ".p2align 11\n"
    "el2_vectors:\n"
    ".rept 8\n"
    "    .p2align 7\n"
    "    b       .\n"
    ".endr\n"
    "    .p2align 7\n"                      /* lower EL, AArch64, synchronous: hvc */
    "    mov     x0, #-1\n"
    "    eret\n"
    ".rept 7\n"
    "    .p2align 7\n"
    "    b       .\n"
    ".endr\n"
    ".text\n");

u64 boot_el;                                    /* 2 = the firmware started us at EL2 */
u8 boot_stack[64 * 1024] __attribute__((aligned(16)));
__asm__(".data\n.globl boot_stack_top\n.set boot_stack_top, boot_stack + 65536\n.text\n");

extern char _start[], _end[];
static BootInfo boot_info;
u64 boot_counter_start;                         /* the counter when we started (time_ms counts from here) */

/* --- Files from the initramfs ------------------------------------------
   The SD card driver comes later. Until then the firmware loads one file
   with everything from \COLIBRI ("initramfs colibri.cpio followkernel" in
   config.txt; QEMU: -initrd). Format: "newc" cpio, as Linux uses it --
   per file a 110-byte header of hex numbers, the name, the data. */
#define MAX_BOOT_FILES 1024
static StickFile boot_files[MAX_BOOT_FILES];

static u32 hex8(const u8 *p) {
    u32 v = 0;
    for (int i = 0; i < 8; i++) {
        u8 c = p[i];
        v = v << 4 | (c >= 'a' ? c - 'a' + 10 : c >= 'A' ? c - 'A' + 10 : c - '0');
    }
    return v;
}

static void initramfs_read(u64 start, u64 end) {
    u64 off = 0, size = end - start;
    const u8 *base = (const u8 *)start;
    int count = 0;
    while (off + 110 <= size && count < MAX_BOOT_FILES) {
        const u8 *h = base + off;
        u32 mode, fsize, nsize;
        const char *name;
        if (memcmp(h, "070701", 6) && memcmp(h, "070702", 6)) { klog("initramfs: broken at byte %lu", off); break; }
        mode = hex8(h + 14);
        fsize = hex8(h + 54);
        nsize = hex8(h + 94);
        name = (const char *)h + 110;
        off = (off + 110 + nsize + 3) & ~3ull;
        if (nsize >= 11 && !memcmp(name, "TRAILER!!!", 11)) break;
        if (off + fsize > size) { klog("initramfs: %s is cut off", name); break; }
        /* names like "system/bin/ls" or "./system/bin/ls": we want "/system/bin/ls" */
        while (*name == '.' && name[1] == '/') name += 2;
        if (*name && !(name[0] == '.' && !name[1]) && nsize < 158) {
            StickFile *s = &boot_files[count++];
            int n = 0;
            if (*name != '/') s->path[n++] = '/';
            while (*name && n < 159) s->path[n++] = *name++;
            s->path[n] = 0;
            s->is_dir = (mode & 0170000) == 0040000;
            s->data = s->is_dir ? 0 : (u8 *)(start + off);
            s->size = s->is_dir ? 0 : fsize;
        }
        off = (off + fsize + 3) & ~3ull;
    }
    boot_info.files = boot_files;
    boot_info.file_count = count;
}

/* the files of fdt.c, screen.c, earlycon.c, memory.c that start needs */
int fdt_init(u64 addr);
int fdt_path(const char *path);
const u8 *fdt_prop(int node, const char *name, int *len);
int fdt_initrd(u64 *start, u64 *end);
void serial_early(void);
void led_init(void);
void led_signal(int n);
int screen_find(BootInfo *info);
void mmu_on(BootInfo *info);
void earlycon_start(BootInfo *info);
const char *screen_how;
extern u64 initrd_start, initrd_end;

void arch_boot(u64 dtb) {
    boot_counter_start = sysreg_read(cntvct_el0);
    {   /* exceptions from the first moment on: a crash now still reaches the
           crash screen (or at least the LED and the serial port) */
        extern char el1_vectors[];
        sysreg_write(cpacr_el1, 3ull << 20);     /* the entry saves FPCR: floating point must not trap */
        sysreg_write(vbar_el1, (u64)el1_vectors);
        isb();
    }
    if (!fdt_init(dtb)) {                       /* without a device tree we know nothing: stop */
        for (;;) __asm__ volatile("wfe");
    }
    serial_early();                             /* the serial port, if the firmware names one */
    led_init();                                 /* the green ACT LED: a sign of life before the screen */
    led_signal(1);
    klog("Colibri Lite %s for ARM64 -- kernel at %p, device tree at %p, started at EL%lu",
         VERSION, (u64)_start, dtb, boot_el);
    screen_find(&boot_info);                    /* before the MMU: the mailbox needs uncached memory */
    mmu_on(&boot_info);
    earlycon_start(&boot_info);                 /* from here on every log line is on the screen too */
    led_signal(2);
    klog("Colibri Lite %s for ARM64 (Raspberry Pi 5 / Compute Module 5)", VERSION);
    klog("Kernel at %p..%p, device tree at %p, firmware started us at EL%lu", (u64)_start, (u64)_end, dtb, boot_el);
    if (boot_info.fb_addr) klog("Screen: %d x %d, %s, at %p", boot_info.width, boot_info.height, screen_how, boot_info.fb_addr);
    else klog("Screen: none found (log only on the serial port)");
    if (fdt_initrd(&initrd_start, &initrd_end)) {
        klog("initramfs at %p, %lu KB", initrd_start, (initrd_end - initrd_start) >> 10);
        initramfs_read(initrd_start, initrd_end);
    } else klog("No initramfs: no programs (config.txt: initramfs colibri.cpio followkernel)");
    {   /* "crashtest" in the command line (cmdline.txt on the SD card): crash on
           purpose here, to see that the crash screen works on this machine */
        int len;
        const u8 *args = fdt_prop(fdt_path("/chosen"), "bootargs", &len);
        if (args && len > 0) klog("Command line: %s", args);
        if (args && strstr((const char *)args, "crashtest")) {
            klog("crashtest: reading from an address that does not exist ...");
            (void)*(volatile u64 *)0xFFFF000000000000ull;
        }
    }
    kernel_main(&boot_info);
}
