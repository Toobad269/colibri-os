/* Colibri Lite -- what is special about PCs (x86-64): the processor's own
   instructions, the register frame, the bits of a page table entry.
   The rest of the kernel only uses the names below; the Raspberry Pi has
   the same names in arch/aarch64/arch.h. */
#pragma once
#define ARCH_BOOT_FILES_SIGNED 0   /* the start files come from the stick as they are */
#define ARCH_CHIP_COUNT_MAX 256             /* lockdown bits in the chip (Pi 5: 8 OTP rows of 32) */

#define ARCH_NAME "x86-64"

/* --- I/O ports (how old PC hardware is talked to) ----------------------- */
static inline void outb(u16 port, u8 value) { __asm__ volatile("outb %0, %1" ::"a"(value), "Nd"(port)); }
static inline u8 inb(u16 port) { u8 v; __asm__ volatile("inb %1, %0" : "=a"(v) : "Nd"(port)); return v; }
static inline void outw(u16 port, u16 v) { __asm__ volatile("outw %0, %1" ::"a"(v), "Nd"(port)); }
static inline u16 inw(u16 port) { u16 v; __asm__ volatile("inw %1, %0" : "=a"(v) : "Nd"(port)); return v; }
static inline void outl(u16 port, u32 v) { __asm__ volatile("outl %0, %1" ::"a"(v), "Nd"(port)); }
static inline u32 inl(u16 port) { u32 v; __asm__ volatile("inl %1, %0" : "=a"(v) : "Nd"(port)); return v; }
static inline void io_wait(void) { outb(0x80, 0); }           /* about 1 microsecond */

static inline void cli(void) { __asm__ volatile("cli" ::: "memory"); }
static inline void sti(void) { __asm__ volatile("sti" ::: "memory"); }
/* Disable interrupts and return the old flags (for irq_restore) */
static inline u64 irq_save(void) { u64 f; __asm__ volatile("pushfq; pop %0; cli" : "=r"(f) :: "memory"); return f; }
static inline void irq_restore(u64 f) { if (f & 0x200) __asm__ volatile("sti" ::: "memory"); }
static inline void halt_forever(void) { for (;;) __asm__ volatile("cli; hlt"); }

static inline u64 rdmsr(u32 nr) {
    u32 lo, hi;
    __asm__ volatile("rdmsr" : "=a"(lo), "=d"(hi) : "c"(nr));
    return ((u64)hi << 32) | lo;
}
static inline void wrmsr(u32 nr, u64 v) {
    __asm__ volatile("wrmsr" ::"c"(nr), "a"((u32)v), "d"((u32)(v >> 32)));
}
static inline void cpuid(u32 leaf, u32 *a, u32 *b, u32 *c, u32 *d) {
    __asm__ volatile("cpuid" : "=a"(*a), "=b"(*b), "=c"(*c), "=d"(*d) : "a"(leaf), "c"(0));
}

/* --- Small things every architecture has ------------------------------- */
static inline void arch_idle(void) { __asm__ volatile("sti; hlt" ::: "memory"); }   /* wait for the next interrupt */
static inline void arch_relax(void) { __asm__ volatile("pause"); }                  /* inside a busy wait */
static inline void arch_wmb(void) { __asm__ volatile("sfence" ::: "memory"); }      /* writes to memory before a device reads it */
static inline void arch_mb(void) { __asm__ volatile("mfence" ::: "memory"); }                      /* all reads and writes done before a device is told */
static inline void arch_yield(void) { __asm__ volatile("int $0x80" ::: "memory"); }  /* let the scheduler switch */
static inline u64 arch_cycles(void) {                                               /* a fast running counter */
    u32 lo, hi;
    __asm__ volatile("rdtsc" : "=a"(lo), "=d"(hi));
    return ((u64)hi << 32) | lo;
}
/* the processor's own random generator (RDRAND); 0 = there is none */
static inline int arch_hw_random(u64 *v) {
    static int has = -1;
    u8 ok;
    if (has < 0) { u32 a, b, c, d; cpuid(1, &a, &b, &c, &d); has = (c >> 30) & 1; }
    if (!has) return 0;
    for (int i = 0; i < 10; i++) {
        __asm__ volatile("rdrand %0; setc %1" : "=r"(*v), "=qm"(ok));
        if (ok) return 1;
    }
    return 0;
}
static inline void arch_copy(void *d, const void *s, u64 n) {                       /* memcpy */
    __asm__ volatile("rep movsb" : "+D"(d), "+S"(s), "+c"(n) :: "memory");
}

/* --- Register frame pushed by the interrupt / syscall entry ------------- */
typedef struct Frame {
    u64 r15, r14, r13, r12, r11, r10, r9, r8;
    u64 rbp, rdi, rsi, rdx, rcx, rbx, rax;
    u64 vector, error;
    u64 rip, cs, rflags, rsp, ss;
} Frame;

#define FRAME_PC(f)        ((f)->rip)
#define FRAME_FROM_USER(f) (((f)->cs & 3) == 3)
/* system calls: rax = number, rdi rsi rdx r10 r8 = arguments, result in rax */
#define SYS_NR(f)    ((f)->rax)
#define SYS_ARG0(f)  ((f)->rdi)
#define SYS_ARG1(f)  ((f)->rsi)
#define SYS_ARG2(f)  ((f)->rdx)
#define SYS_ARG3(f)  ((f)->r10)
#define SYS_ARG4(f)  ((f)->r8)
#define SYS_RET(f)   ((f)->rax)
/* run the same system call again when the program continues ("syscall" is 2 bytes) */
static inline void arch_syscall_restart(Frame *f, u64 nr) { f->rip -= 2; f->rax = nr; }

/* A processor exception: was it about memory (a page fault), at which address, and what in words */
static inline int arch_fault_is_memory(Frame *f) { return f->vector == 14; }
static inline u64 arch_fault_address(Frame *f) { u64 a; (void)f; __asm__ volatile("mov %%cr2, %0" : "=r"(a)); return a; }
static inline const char *arch_fault_what(Frame *f) {
    if (f->vector == 14) return "accessed memory it does not own";
    if (f->vector == 0) return "division by zero";
    if (f->vector == 6) return "unknown instruction";
    if (f->vector == 13) return "forbidden instruction";
    return "error";
}

/* --- Page tables of programs (4 levels, 4 KB pages) ---------------------- */
#define PTE_PRESENT 1ull
#define PTE_WRITE   2ull
#define PTE_USER    4ull
#define PTE_OWNED   0x200ull            /* page belongs to the program (free it at the end) */
#define PTE_NX      (1ull << 63)
static inline void arch_tlb_flush_page(u64 va) { __asm__ volatile("invlpg (%0)" ::"r"(va) : "memory"); }
static inline void arch_code_written(void *p, u64 n) { (void)p; (void)n; }  /* x86 keeps code and data caches in step */

/* Programs (ELF) for this processor */
#define ELF_MACHINE  62                 /* EM_X86_64 */
#define ELF_RELATIVE 8                  /* R_X86_64_RELATIVE */
