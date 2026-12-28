/* Colibri Lite -- what is special about ARM64 (Raspberry Pi 5, Compute
   Module 5, QEMU "virt"): interrupts on/off, the register frame, the bits
   of a page table entry. Same names as arch/x86_64/arch.h.

   Exception levels: the firmware starts us at EL2 (hypervisor level).
   boot.c keeps a small EL2 part and runs the kernel at EL1, programs at
   EL0. Later the guard lives in EL2, one level above the main system. */
#pragma once
#define ARCH_BOOT_FILES_SIGNED 1   /* the start files are in boot.img (secure boot signs it) */
#define ARCH_CHIP_COUNT_MAX 256             /* lockdown bits in the chip (Pi 5: 8 OTP rows of 32) */

#define ARCH_NAME "ARM64"

#define sysreg_read(name) ({ u64 _v; __asm__ volatile("mrs %0, " #name : "=r"(_v)); _v; })
#define sysreg_write(name, v) __asm__ volatile("msr " #name ", %0" ::"r"((u64)(v)) : "memory")
#define isb() __asm__ volatile("isb" ::: "memory")
#define dsb() __asm__ volatile("dsb sy" ::: "memory")
#define dmb() __asm__ volatile("dmb sy" ::: "memory")

/* Device registers (always through volatile, never cached: see memory.c) */
static inline u32 mmio_read32(u64 a) { u32 v = *(volatile u32 *)a; __asm__ volatile("" ::: "memory"); return v; }
static inline void mmio_write32(u64 a, u32 v) { __asm__ volatile("" ::: "memory"); *(volatile u32 *)a = v; }
static inline u8 mmio_read8(u64 a) { return *(volatile u8 *)a; }
static inline void mmio_write8(u64 a, u8 v) { *(volatile u8 *)a = v; }

/* Interrupts: the I bit of DAIF (bit 7 when read) */
static inline void cli(void) { __asm__ volatile("msr daifset, #2" ::: "memory"); }
static inline void sti(void) { __asm__ volatile("msr daifclr, #2" ::: "memory"); }
static inline u64 irq_save(void) { u64 f = sysreg_read(daif); cli(); return f; }
static inline void irq_restore(u64 f) { if (!(f & (1 << 7))) sti(); }
static inline void halt_forever(void) { for (;;) __asm__ volatile("msr daifset, #15; wfi"); }

/* --- Small things every architecture has ------------------------------- */
static inline void arch_idle(void) { __asm__ volatile("msr daifclr, #2; wfi" ::: "memory"); }
static inline void arch_relax(void) { __asm__ volatile("yield"); }
static inline void io_wait(void) { for (int i = 0; i < 100; i++) arch_relax(); }   /* a moment (as on the PC) */
static inline void arch_wmb(void) { __asm__ volatile("dsb st" ::: "memory"); }      /* writes to memory before a device reads it */
static inline void arch_mb(void) { __asm__ volatile("dsb sy" ::: "memory"); }                     /* all reads and writes done before a device is told */
static inline void arch_yield(void) { __asm__ volatile("svc #0x80" ::: "memory"); }   /* to the scheduler (cpu.c) */
static inline u64 arch_cycles(void) { isb(); return sysreg_read(cntvct_el0); }
/* the processor's own random generator (RNDR, ARMv8.5); 0 = there is none.
   The Pi 5's Cortex-A76 has none: crypto.c mixes timing and more instead. */
static inline int arch_hw_random(u64 *v) {
    static int has = -1;
    u64 ok;
    if (has < 0) has = ((sysreg_read(id_aa64isar0_el1) >> 60) & 15) != 0;
    if (!has) return 0;
    for (int i = 0; i < 10; i++) {
        __asm__ volatile("mrs %0, s3_3_c2_c4_0; cset %1, ne" : "=r"(*v), "=r"(ok) :: "cc");
        if (ok) return 1;
    }
    return 0;
}
static inline void arch_copy(void *d, const void *s, u64 n) {
    u8 *dd = d;
    const u8 *ss = s;
    if (!(((u64)dd | (u64)ss) & 7)) {
        while (n >= 8) { *(u64 *)dd = *(const u64 *)ss; dd += 8; ss += 8; n -= 8; }
    }
    while (n--) *dd++ = *ss++;
}

/* --- Register frame, saved by the exception entry (cpu.c) ---------------
   x0..x30, the program's stack pointer (SP_EL0), where it was (ELR) and its
   state (SPSR), then what happened (ESR, FAR) and the floating-point
   control. 320 bytes: the assembly in cpu.c counts on this layout. */
typedef struct Frame {
    u64 x[31];
    u64 sp, pc, pstate;
    u64 vector;                 /* 0..15: which entry of the vector table (cpu.c) */
    u64 error;                  /* ESR_EL1: what kind of exception */
    u64 far;                    /* FAR_EL1: the address a memory fault was about */
    u64 fpcr, fpsr, pad;
} Frame;

#define FRAME_PC(f)        ((f)->pc)
#define FRAME_FROM_USER(f) (((f)->pstate & 15) == 0)          /* EL0t */
/* system calls: "svc #0", x8 = number, x0..x5 = arguments, result in x0
   (Colibri's own numbers, the same as on PCs: sdk/abi.h) */
#define SYS_NR(f)    ((f)->x[8])
#define SYS_ARG0(f)  ((f)->x[0])
#define SYS_ARG1(f)  ((f)->x[1])
#define SYS_ARG2(f)  ((f)->x[2])
#define SYS_ARG3(f)  ((f)->x[3])
#define SYS_ARG4(f)  ((f)->x[4])
#define SYS_RET(f)   ((f)->x[0])
/* run the same system call again ("svc" is 4 bytes; ELR points behind it) */
static inline void arch_syscall_restart(Frame *f, u64 nr) { f->pc -= 4; f->x[8] = nr; }

/* Exception class (ESR bits 26..31): data abort 0x24/0x25, instruction abort 0x20/0x21 */
static inline int arch_fault_is_memory(Frame *f) {
    u64 ec = (f->error >> 26) & 63;
    return ec == 0x24 || ec == 0x25 || ec == 0x20 || ec == 0x21;
}
static inline u64 arch_fault_address(Frame *f) { return f->far; }
static inline const char *arch_fault_what(Frame *f) {
    switch ((f->error >> 26) & 63) {
    case 0x24: case 0x25: case 0x20: case 0x21: return "accessed memory it does not own";
    case 0x00: return "unknown instruction";
    case 0x22: case 0x26: return "misaligned access";
    case 0x2C: return "floating-point error";
    case 0x3C: return "stopped at a breakpoint";
    }
    return "forbidden instruction";
}

/* --- Page tables (4 levels, 4 KB pages, 48-bit addresses) ----------------
   Built like the PC's: level 0 has 512 entries of 512 GB each; programs
   live in entries 128..255 (from 0x4000_0000_0000). The bits differ:
     bits 0-1  3 = valid page / table      bits 2-4  memory type (MAIR index 0 = normal)
     bit 6     AP[1]: the program may use it   bit 7  AP[2]: read only
     bits 8-9  shareable (3 = inner)        bit 10 AF: accessed (must be 1)
     bit 53    PXN: kernel may not run it   bit 54 UXN: program may not run it
     bit 55    (free for software)          */
#define PTE_PRESENT (3ull | (3ull << 8) | (1ull << 10))
#define PTE_WRITE   0ull                /* writable unless AP[2] (bit 7) is set */
#define PTE_USER    (1ull << 6)
#define PTE_OWNED   (1ull << 55)        /* page belongs to the program (free it at the end) */
#define PTE_NX      ((1ull << 54) | (1ull << 53))
static inline void arch_tlb_flush_page(u64 va) {
    __asm__ volatile("dsb ishst; tlbi vaae1is, %0; dsb ish; isb" ::"r"(va >> 12) : "memory");
}
/* The kernel wrote program code through its own (identity) addresses: the
   instruction cache must see it. Clean the data cache, drop old instructions. */
static inline void arch_code_written(void *p, u64 n) {
    u64 a = (u64)p & ~63ull, end = (u64)p + n;
    for (; a < end; a += 64) __asm__ volatile("dc cvau, %0; ic ivau, %0" ::"r"(a) : "memory");
    __asm__ volatile("dsb ish; isb" ::: "memory");
}

/* Programs (ELF) for this processor */
#define ELF_MACHINE  183                /* EM_AARCH64 */
#define ELF_RELATIVE 1027               /* R_AARCH64_RELATIVE */

/* There are no I/O ports on ARM: code that still uses them (PC drivers) is
   not built for the Pi (see arch/aarch64/all.c). */
