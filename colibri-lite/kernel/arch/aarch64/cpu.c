/* Colibri Lite -- the ARM64 processor: exceptions, the interrupt controller,
   the timer, and its part of running programs.
   - Vector table (VBAR_EL1): 16 entries. Each saves all registers as a Frame
     (arch.h) on the current kernel stack and calls arch_exception(). That
     returns the Frame to continue with -- another one = another program.
   - GIC-400 (GICv2): the interrupt controller of the Pi 5 and of QEMU virt.
     Its addresses come from the device tree.
   - Generic timer: the processor's own clock. The virtual timer (interrupt
     27) ticks 1000 times a second; the counter (CNTVCT) gives the time. */
#include "kernel.h"

int fdt_find_compatible(const char *what, int from);
int fdt_reg(int node, int nr, u64 *addr, u64 *size);

#define FRAME_SIZE 320
_Static_assert(sizeof(Frame) == FRAME_SIZE, "the assembly below counts on 320 bytes");

/* --- The vector table ------------------------------------------------- */
__asm__(
    ".text\n"
    ".arch_extension fp\n"
    ".arch_extension simd\n"
    ".macro VENTRY nr\n"
    "    .p2align 7\n"
    "    sub     sp, sp, #320\n"
    "    stp     x0, x1, [sp, #0]\n"
    "    mov     x1, #\\nr\n"
    "    b       vector_common\n"
    ".endm\n"
    ".p2align 11\n"
    ".globl el1_vectors\n"
    "el1_vectors:\n"
    "    VENTRY 0\n VENTRY 1\n VENTRY 2\n VENTRY 3\n"        /* current EL, SP_EL0 (not used) */
    "    VENTRY 4\n VENTRY 5\n VENTRY 6\n VENTRY 7\n"        /* current EL (kernel): sync, irq, fiq, serror */
    "    VENTRY 8\n VENTRY 9\n VENTRY 10\n VENTRY 11\n"      /* a program (EL0, 64 bit) */
    "    VENTRY 12\n VENTRY 13\n VENTRY 14\n VENTRY 15\n"    /* a program (32 bit): not supported */
    "vector_common:\n"
    "    stp     x2, x3, [sp, #16]\n"
    "    stp     x4, x5, [sp, #32]\n"
    "    stp     x6, x7, [sp, #48]\n"
    "    stp     x8, x9, [sp, #64]\n"
    "    stp     x10, x11, [sp, #80]\n"
    "    stp     x12, x13, [sp, #96]\n"
    "    stp     x14, x15, [sp, #112]\n"
    "    stp     x16, x17, [sp, #128]\n"
    "    stp     x18, x19, [sp, #144]\n"
    "    stp     x20, x21, [sp, #160]\n"
    "    stp     x22, x23, [sp, #176]\n"
    "    stp     x24, x25, [sp, #192]\n"
    "    stp     x26, x27, [sp, #208]\n"
    "    stp     x28, x29, [sp, #224]\n"
    "    mrs     x2, sp_el0\n"
    "    stp     x30, x2, [sp, #240]\n"     /* x30, sp */
    "    mrs     x2, elr_el1\n"
    "    mrs     x3, spsr_el1\n"
    "    stp     x2, x3, [sp, #256]\n"      /* pc, pstate */
    "    mrs     x2, esr_el1\n"
    "    stp     x1, x2, [sp, #272]\n"      /* vector, error */
    "    mrs     x2, far_el1\n"
    "    mrs     x3, fpcr\n"
    "    stp     x2, x3, [sp, #288]\n"      /* far, fpcr */
    "    mrs     x2, fpsr\n"
    "    str     x2, [sp, #304]\n"
    "    mov     x29, #0\n"
    "    mov     x0, sp\n"
    "    bl      arch_exception\n"
    "    mov     sp, x0\n"                  /* a different frame = a different program */
    "    ldp     x2, x3, [sp, #256]\n"
    "    msr     elr_el1, x2\n"
    "    msr     spsr_el1, x3\n"
    "    ldr     x2, [sp, #248]\n"
    "    msr     sp_el0, x2\n"
    "    ldp     x2, x3, [sp, #296]\n"      /* fpcr, fpsr */
    "    msr     fpcr, x2\n"
    "    msr     fpsr, x3\n"
    "    ldp     x0, x1, [sp, #0]\n"
    "    ldp     x2, x3, [sp, #16]\n"
    "    ldp     x4, x5, [sp, #32]\n"
    "    ldp     x6, x7, [sp, #48]\n"
    "    ldp     x8, x9, [sp, #64]\n"
    "    ldp     x10, x11, [sp, #80]\n"
    "    ldp     x12, x13, [sp, #96]\n"
    "    ldp     x14, x15, [sp, #112]\n"
    "    ldp     x16, x17, [sp, #128]\n"
    "    ldp     x18, x19, [sp, #144]\n"
    "    ldp     x20, x21, [sp, #160]\n"
    "    ldp     x22, x23, [sp, #176]\n"
    "    ldp     x24, x25, [sp, #192]\n"
    "    ldp     x26, x27, [sp, #208]\n"
    "    ldp     x28, x29, [sp, #224]\n"
    "    ldr     x30, [sp, #240]\n"
    "    add     sp, sp, #320\n"
    "    eret\n"

    /* the floating-point registers of a program: 32 x 16 bytes */
    ".globl fpu_save\n"
    "fpu_save:\n"
    "    stp     q0, q1, [x0, #0]\n     stp q2, q3, [x0, #32]\n   stp q4, q5, [x0, #64]\n   stp q6, q7, [x0, #96]\n"
    "    stp     q8, q9, [x0, #128]\n   stp q10, q11, [x0, #160]\n stp q12, q13, [x0, #192]\n stp q14, q15, [x0, #224]\n"
    "    stp     q16, q17, [x0, #256]\n stp q18, q19, [x0, #288]\n stp q20, q21, [x0, #320]\n stp q22, q23, [x0, #352]\n"
    "    stp     q24, q25, [x0, #384]\n stp q26, q27, [x0, #416]\n stp q28, q29, [x0, #448]\n stp q30, q31, [x0, #480]\n"
    "    ret\n"
    ".globl fpu_load\n"
    "fpu_load:\n"
    "    ldp     q0, q1, [x0, #0]\n     ldp q2, q3, [x0, #32]\n   ldp q4, q5, [x0, #64]\n   ldp q6, q7, [x0, #96]\n"
    "    ldp     q8, q9, [x0, #128]\n   ldp q10, q11, [x0, #160]\n ldp q12, q13, [x0, #192]\n ldp q14, q15, [x0, #224]\n"
    "    ldp     q16, q17, [x0, #256]\n ldp q18, q19, [x0, #288]\n ldp q20, q21, [x0, #320]\n ldp q22, q23, [x0, #352]\n"
    "    ldp     q24, q25, [x0, #384]\n ldp q26, q27, [x0, #416]\n ldp q28, q29, [x0, #448]\n ldp q30, q31, [x0, #480]\n"
    "    ret\n");

void fpu_save(u8 *to);
void fpu_load(const u8 *from);

/* --- Interrupt controller (GIC-400 / GICv2) ----------------------------- */
static u64 gicd, gicc;                    /* distributor, CPU interface */
#define GICD_CTLR       0x000
#define GICD_ISENABLER  0x100
#define GICD_ICENABLER  0x180
#define GICD_IPRIORITYR 0x400
#define GICD_ITARGETSR  0x800
#define GICD_ICFGR      0xC00
#define GICC_CTLR       0x000
#define GICC_PMR        0x004
#define GICC_BPR        0x008
#define GICC_IAR        0x00C
#define GICC_EOIR       0x010
#define TIMER_IRQ       27                /* the virtual timer (a "private" interrupt of each core) */
#define MAX_IRQ         256

static IrqHandler irq_table[MAX_IRQ];

static void gic_init(void) {
    int n = fdt_find_compatible("arm,gic-400", -1), lines, i;
    u64 size;
    if (n < 0) n = fdt_find_compatible("arm,cortex-a15-gic", -1);
    if (n < 0 || !fdt_reg(n, 0, &gicd, &size) || !fdt_reg(n, 1, &gicc, &size)) {
        klog("Interrupts: no GIC-400 in the device tree -- no timer, no switching between programs");
        gicd = gicc = 0;
        return;
    }
    map_range(gicd, 0x1000, 2);
    map_range(gicc, 0x2000, 2);
    lines = ((mmio_read32(gicd + 0x004) & 31) + 1) * 32;          /* GICD_TYPER */
    mmio_write32(gicd + GICD_CTLR, 0);
    for (i = 32; i < lines; i += 32) mmio_write32(gicd + GICD_ICENABLER + i / 8, 0xFFFFFFFF);
    for (i = 0; i < lines; i += 4) mmio_write32(gicd + GICD_IPRIORITYR + i, 0xA0A0A0A0);
    for (i = 32; i < lines; i += 4) mmio_write32(gicd + GICD_ITARGETSR + i, 0x01010101);   /* to core 0 */
    /* The groups stay as they are: on the Pi 5 the firmware (the secure
       side) has put every interrupt into the group we may use, and bit 0
       switches on exactly that group; QEMU without a secure side: group 0,
       bit 0 again. (Moving them to group 1 ourselves makes QEMU's GIC answer
       "spurious" forever.) */
    mmio_write32(gicd + GICD_CTLR, 1);
    mmio_write32(gicc + GICC_PMR, 0xF0);
    mmio_write32(gicc + GICC_BPR, 0);
    mmio_write32(gicc + GICC_CTLR, 1);
    klog("Interrupts: GIC-400 at %p / %p, %d lines", gicd, gicc, lines);
}

void irq_set(int irq, IrqHandler h) { if (irq >= 0 && irq < MAX_IRQ) irq_table[irq] = h; }

void irq_unmask(int irq) {
    if (!gicd || irq < 0 || irq >= MAX_IRQ) return;
    mmio_write32(gicd + GICD_ISENABLER + (irq / 32) * 4, 1u << (irq % 32));
}

/* --- Timer ------------------------------------------------------------- */
volatile u64 ticks;
static u64 timer_freq, timer_period;
static u64 tick_irqs;
extern u64 boot_counter_start;                   /* boot.c: the counter when the kernel started */

static void timer_freq_read(void) {
    timer_freq = sysreg_read(cntfrq_el0);
    if (!timer_freq) timer_freq = 54000000;      /* the Pi 5's crystal, should the firmware not say */
}

void timer_init(int hz) {
    timer_period = timer_freq / hz;
    sysreg_write(cntv_cval_el0, sysreg_read(cntvct_el0) + timer_period);
    sysreg_write(cntv_ctl_el0, 1);
    isb();
    irq_unmask(TIMER_IRQ);
    klog("Clock: processor counter, %lu kHz; timer %d times a second", timer_freq / 1000, hz);
}

/* Milliseconds since start -- also works with interrupts off */
u64 time_ms(void) {
    if (!timer_freq) timer_freq_read();
    return (arch_cycles() - boot_counter_start) / (timer_freq / 1000);
}

void ticks_update(void) {
    u64 now = time_ms();
    if (now > ticks) ticks = now;
}

void delay_ms(u64 ms) {
    u64 end = time_ms() + ms;
    while (time_ms() < end) arch_relax();
}

void sleep_ms(u64 ms) {
    u64 end = ticks + ms;
    while (ticks < end) arch_idle();
}

void led_set(int on);                             /* earlycon.c */

static void timer_tick(void) {
    static int told, led_was = -1;
    int led;
    u64 c = sysreg_read(cntv_cval_el0) + timer_period, now = sysreg_read(cntvct_el0);
    if (c <= now) c = now + timer_period;          /* we were away for a long time: no catching up */
    sysreg_write(cntv_cval_el0, c);
    tick_irqs++;
    ticks_update();
    led = ticks % 2000 >= 100;                     /* heartbeat: the ACT LED goes dark briefly every 2 s */
    if (led != led_was) { led_was = led; led_set(led); }
    if (!told && ticks > 10000) {
        told = 1;
        klog("Timer: %lu interrupts in %lu ms", tick_irqs, ticks);
    }
}

/* --- Processor ----------------------------------------------------------- */
char cpu_name[49];

static void cpu_read_name(void) {
    u64 midr = sysreg_read(midr_el1);
    u32 impl = midr >> 24, part = (midr >> 4) & 0xFFF;
    const char *n = 0;
    if (impl == 0x41) {
        switch (part) {
        case 0xD03: n = "ARM Cortex-A53"; break;
        case 0xD08: n = "ARM Cortex-A72"; break;
        case 0xD0B: n = "ARM Cortex-A76"; break;
        case 0xD0C: n = "ARM Neoverse N1"; break;
        }
    }
    if (n) format(cpu_name, sizeof(cpu_name), "%s", n);
    else format(cpu_name, sizeof(cpu_name), "ARM64 processor %x:%x", impl, part);
}

void cpu_init(void) {
    extern char el1_vectors[];
    sysreg_write(vbar_el1, (u64)el1_vectors);
    sysreg_write(cpacr_el1, 3ull << 20);         /* floating point and SIMD: no traps */
    isb();
    cpu_read_name();
    timer_freq_read();
}

void interrupts_init(void) { gic_init(); }

/* --- Exceptions ---------------------------------------------------------- */
static int scheduler_on;
void scheduler_start(void) { scheduler_on = 1; }
void tss_set_rsp0(u64 rsp) { (void)rsp; }

void uart_poll_input(void);                      /* platform.c */

static Frame *irq_handle(Frame *f) {
    u32 iar = gicc ? mmio_read32(gicc + GICC_IAR) : 1023, id = iar & 0x3FF;
    if (id >= 1020) return f;                    /* spurious: nothing to acknowledge */
    if (id == TIMER_IRQ) timer_tick();
    else if (id < MAX_IRQ && irq_table[id]) irq_table[id]();
    mmio_write32(gicc + GICC_EOIR, iar);
    if (id != TIMER_IRQ) {
        if (scheduler_on) kernel_wake();
        return f;
    }
    uart_poll_input();                           /* keys from the serial port */
    if (scheduler_on) {
        if (usb_poll()) kernel_wake();           /* USB keyboard: polled, like on the PC */
        serial_poll();                           /* serial ports for programs (serialports.c) */
        if (input_pending()) kernel_wake();
        if (ticks % 10 == 0 || schedule_needed()) return schedule(f);
    }
    return f;
}

static const char *ec_name(u64 esr) {
    switch ((esr >> 26) & 63) {
    case 0x00: return "Unknown instruction";
    case 0x07: return "Floating-point unit not enabled";
    case 0x0E: return "Illegal execution state";
    case 0x15: return "System call (svc)";
    case 0x18: return "Forbidden system register access";
    case 0x20: return "Program jumped into memory that is not there (instruction abort)";
    case 0x21: return "Jump into memory that is not there (instruction abort)";
    case 0x22: return "Misaligned program counter";
    case 0x24: return "Program accessed memory that is not there (data abort)";
    case 0x25: return "Access to memory that is not there (data abort)";
    case 0x26: return "Misaligned stack pointer";
    case 0x2F: return "SError (an asynchronous hardware error)";
    case 0x3C: return "Breakpoint (brk)";
    }
    return "Unknown exception";
}
const char *arch_exception_name(Frame *f) {
    if (f->vector == 7 || f->vector == 11) return "SError (an asynchronous hardware error)";
    if (f->vector == 6 || f->vector == 10) return "FIQ (an unexpected fast interrupt)";
    if (f->vector >= 12) return "A 32-bit program (not supported)";
    return ec_name(f->error);
}

Frame *arch_exception(Frame *f) {
    u64 ec = (f->error >> 26) & 63;
    switch (f->vector) {
    case 5: case 9: return irq_handle(f);        /* interrupt (kernel / program) */
    case 8:                                      /* synchronous, from a program */
        if (ec == 0x15) return syscall_dispatch(f);
        if (scheduler_on && user_fault(f)) return schedule(f);
        break;
    case 4:                                      /* synchronous, in the kernel */
        if (ec == 0x15 && (f->error & 0xFFFF) == 0x80) return schedule(f);   /* arch_yield */
        if (scheduler_on && user_fault(f)) return schedule(f);   /* while working with a program's memory */
        break;
    }
    if (panic_frame(f)) return schedule(f);
    return f;
}

/* --- Programs ------------------------------------------------------------- */
void arch_processes_init(u8 *fpu_template) { memset(fpu_template, 0, 512); }

/* A kernel thread runs at EL1 on its own kernel stack (the frame lies at its
   top, so SP_EL1 is right after the return); a program runs at EL0 with its
   own stack (SP_EL0). Interrupts on in both. */
void arch_first_frame(Frame *f, u64 pc, u64 sp, int user) {
    f->pc = pc;
    f->sp = user ? sp : 0;
    f->pstate = user ? 0x0 : 0x5;                /* EL0t / EL1h */
}

/* Nothing to do: returning to a program leaves SP_EL1 at the top of its
   kernel stack, where its next exception lands */
void arch_set_kernel_stack(u64 top) { (void)top; }

void arch_switch(u8 *prev_fpu, u8 *next_fpu, u64 *next_tables) {
    fpu_save(prev_fpu);
    fpu_load(next_fpu);
    if (next_tables) {
        sysreg_write(ttbr0_el1, (u64)next_tables);
        __asm__ volatile("isb; tlbi vmalle1is; dsb ish; isb" ::: "memory");
    }
}
