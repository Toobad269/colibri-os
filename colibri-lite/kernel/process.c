/* Colibri Lite -- programs (processes).
   Every program runs in "ring 3": it has its own memory and may touch
   neither the kernel nor other programs. If it crashes, only this
   program is ended.

   Memory of a program (everything above the kernel):
     0x4000_0000_0000  the program itself (ELF, loadable anywhere)
     0x5000_0000_0000  memory it asks for (mmap)
     0x6000_0000_0000  its window images (shared with the kernel)
     0x7FFF_FFF0_0000  stack (1 MB)

   Switching: the timer interrupts every 10 ms. schedule() saves the
   state of the running program and returns the state of the next
   one. */
#include "kernel.h"

#define MAX_PROCS     32
#define KSTACK_SIZE   (32 * 1024)
#define U_PROGRAM     0x0000400000000000ull
#define U_MMAP        0x0000500000000000ull
#define U_WINDOWS     0x0000600000000000ull
#define U_STACK_TOP   0x00007FFFFFF00000ull
#define U_STACK_SIZE  (1024 * 1024)
#define U_END         0x0000800000000000ull

/* PTE_PRESENT, PTE_WRITE, PTE_USER, PTE_OWNED, PTE_NX: arch/<processor>/arch.h */

enum { PS_FREE, PS_READY, PS_WAITING, PS_DEAD };

typedef struct { Node *node; u64 pos; int flags; int used; Node *list; Pipe *pipe; int wend; } OpenFile;   /* pipe: one end of a pipe (wend = the write end) */
#define O_NONBLOCK_ 0x800                   /* Linux O_NONBLOCK: a read/write that would wait returns -C_EAGAIN */

typedef struct Process {
    u8 fpu[512] __attribute__((aligned(16)));
    int pid, state, kernel;             /* kernel = 1: runs in the kernel (ring 0) */
    char name[32];
    char path[128];
    u64 *pml4;
    u64 kstack;                         /* lower end of the kernel stack */
    u64 krsp;                           /* saved state (pointer to Frame) */
    u64 mmap_next, window_next;
    u64 wake;                           /* sleeps until when (0 = not) */
    u64 pages;
    u64 cpu_time, start_tick;
    u64 sudo_until;                     /* may do sudo things until then */
    u64 sudo_ticket;                    /* (a session leader, e.g. the shell at the console) sudo said yes until then:
                                           the sudo command in this window asks no password until then */
    int parent;                         /* who started it (0 = the system) */
    int session;                        /* the window it belongs to: pid of the Terminal etc. (0 = itself) */
    int exit_code, exited;              /* exit(code) was called */
    char cwd[128];                      /* the folder it works in (relative paths start here) */
    int user;                           /* whose program it is (users.c): what its starter had; -1 = nobody yet */
    int remote;                         /* part of a sign-in from outside (SSH): never "under a service" */
    int spawn_as;                       /* sshd: the next program it starts is this user's (index + 1) */
    OpenFile files[32];
    u64 net_deadline;                   /* a network call waits until then (0 = not waiting) */
    int net_pending;
} Process;

/* may this program do sudo things right now? (sudo, or a service) */
static inline int has_sudo(const Process *p) { return p->sudo_until > ticks; }

static Process *procs;
static Process *current;
int current_pid;
static int next_pid = 1;
static u8 fpu_template[512] __attribute__((aligned(16)));
static u64 last_switch;
static volatile int kernel_work;


/* --- Page tables for programs -------------------------------------------- */
static u64 *pt_entry(u64 *pml4, u64 virt, int create) {
    u64 *t = pml4;
    int level;
    for (level = 3; level > 0; level--) {
        int i = (virt >> (12 + 9 * level)) & 511;
        if (!(t[i] & PTE_PRESENT)) {
            u64 fresh;
            if (!create) return 0;
            fresh = page_alloc();
            if (!fresh) return 0;
            memset((void *)fresh, 0, PAGE_SIZE);
            t[i] = fresh | PTE_PRESENT | PTE_WRITE | PTE_USER;
        }
        t = (u64 *)(t[i] & 0x000FFFFFFFFFF000ull);
    }
    return &t[(virt >> 12) & 511];
}

/* Physical address behind a program address (0 = not mapped) */
static u64 user_phys(u64 *pml4, u64 virt) {
    u64 *e = pt_entry(pml4, virt, 0);
    if (!e || !(*e & PTE_PRESENT)) return 0;
    return (*e & 0x000FFFFFFFFFF000ull) | (virt & 0xFFF);
}

u64 user_map(u64 *pml4, u64 virt, u64 pages, int executable) {
    u64 i;
    for (i = 0; i < pages; i++) {
        u64 *e = pt_entry(pml4, virt + i * PAGE_SIZE, 1), s;
        if (!e) return 0;
        if (*e & PTE_PRESENT) continue;
        s = page_alloc();
        if (!s) return 0;
        memset((void *)s, 0, PAGE_SIZE);
        *e = s | PTE_PRESENT | PTE_WRITE | PTE_USER | PTE_OWNED | (executable ? 0 : PTE_NX);
    }
    return virt;
}


u64 user_unmap(u64 *pml4, u64 virt, u64 pages) {      /* returns how many were really there */
    u64 i, freed = 0;
    for (i = 0; i < pages; i++) {
        u64 *e = pt_entry(pml4, virt + i * PAGE_SIZE, 0);
        if (!e || !(*e & PTE_PRESENT)) continue;
        if (*e & PTE_OWNED) pages_free(*e & 0x000FFFFFFFFFF000ull, 1);
        *e = 0;
        freed++;
        arch_tlb_flush_page(virt + i * PAGE_SIZE);
    }
    return freed;
}

/* Release the whole program memory (PML4 entries 128..255) */
static void free_address_space(u64 *pml4) {
    int a, b, c, d;
    for (a = 128; a < 256; a++) {
        u64 *pdpt;
        if (!(pml4[a] & PTE_PRESENT)) continue;
        pdpt = (u64 *)(pml4[a] & 0x000FFFFFFFFFF000ull);
        for (b = 0; b < 512; b++) {
            u64 *pd;
            if (!(pdpt[b] & PTE_PRESENT)) continue;
            pd = (u64 *)(pdpt[b] & 0x000FFFFFFFFFF000ull);
            for (c = 0; c < 512; c++) {
                u64 *pt;
                if (!(pd[c] & PTE_PRESENT)) continue;
                pt = (u64 *)(pd[c] & 0x000FFFFFFFFFF000ull);
                for (d = 0; d < 512; d++)
                    if ((pt[d] & PTE_PRESENT) && (pt[d] & PTE_OWNED))
                        pages_free(pt[d] & 0x000FFFFFFFFFF000ull, 1);
                pages_free((u64)pt, 1);
            }
            pages_free((u64)pd, 1);
        }
        pages_free((u64)pdpt, 1);
    }
    pages_free((u64)pml4, 1);
}

/* Write bytes into a program's memory (through the real addresses) */
static int copy_to_user(u64 *pml4, u64 dst, const u8 *src, u64 n) {
    while (n) {
        u64 p = user_phys(pml4, dst), chunk = PAGE_SIZE - (dst & 0xFFF);
        if (!p) return 0;
        if (chunk > n) chunk = n;
        memcpy((void *)p, src, chunk);
        arch_code_written((void *)p, chunk);
        dst += chunk; src += chunk; n -= chunk;
    }
    return 1;
}

static int copy_from_user(u64 *pml4, u64 src, u8 *dst, u64 n) {
    while (n) {
        u64 p = user_phys(pml4, src), chunk = PAGE_SIZE - (src & 0xFFF);
        if (!p) return 0;
        if (chunk > n) chunk = n;
        memcpy(dst, (void *)p, chunk);
        src += chunk; dst += chunk; n -= chunk;
    }
    return 1;
}

/* --- Management ----------------------------------------------------------- */
static Process *proc_find(int pid) {
    int i;
    for (i = 0; i < MAX_PROCS; i++)
        if (procs[i].state != PS_FREE && procs[i].pid == pid) return &procs[i];
    return 0;
}

/* Programs that ended: their exit code waits here until the starter asks (wait4) */
static struct { int pid, parent, code; } exits[32];
static int exits_next;

static void exit_record(Process *p, int code) {
    exits[exits_next].pid = p->pid;
    exits[exits_next].parent = p->parent;
    exits[exits_next].code = code;
    exits_next = (exits_next + 1) % 32;
}

static void file_close(OpenFile *o) {
    if (o->pipe) pipe_unref(o->pipe, o->wend);
    if (o->node && o->node->opens > 0) o->node->opens--;
    memset(o, 0, sizeof(*o));
}

static int session_of(Process *p) { return p->session ? p->session : p->pid; }

static Process *proc_alloc_slot(void) {
    int i;
    for (i = 0; i < MAX_PROCS; i++)
        if (procs[i].state == PS_FREE) {
            memset(&procs[i], 0, sizeof(Process));
            return &procs[i];
        }
    return 0;
}

static void proc_set_name(Process *p, const char *n) {
    int i = 0;
    while (n[i] && i < 31) { p->name[i] = n[i]; i++; }
    p->name[i] = 0;
}

/* Put the first "state" on the kernel stack: as if the program had just
   been interrupted. schedule() then simply jumps into it. */
static void first_frame(Process *p, u64 rip, u64 rsp, int ring3) {
    Frame *f = (Frame *)(p->kstack + KSTACK_SIZE - sizeof(Frame));
    memset(f, 0, sizeof(Frame));
    arch_first_frame(f, rip, rsp, ring3);
    p->krsp = (u64)f;
}

/* Kernel thread (runs in the kernel, but takes turns like a program) */
static void kthread_start(const char *name, void (*fn)(void)) {
    Process *p = proc_alloc_slot();
    if (!p) panic("No free process slots");
    p->pid = next_pid++;
    p->kernel = 1;
    proc_set_name(p, name);
    p->pml4 = kernel_pml4();
    p->kstack = pages_alloc(KSTACK_SIZE / PAGE_SIZE);
    memcpy(p->fpu, fpu_template, 512);
    first_frame(p, (u64)fn, p->kstack + KSTACK_SIZE - sizeof(Frame) - 8, 0);
    p->state = PS_READY;
}

static void idle_loop(void) {
    for (;;) arch_idle();
}

void processes_init(void) {
    arch_processes_init(fpu_template);  /* floating-point unit (programs may use it), system call entry */

    procs = kmalloc(sizeof(Process) * MAX_PROCS);

    /* Process 0 = the kernel itself (windows, mouse, keyboard) */
    current = &procs[0];
    current->pid = 0;
    current->kernel = 1;
    current->state = PS_READY;
    proc_set_name(current, "Colibri kernel");
    current->pml4 = kernel_pml4();
    memcpy(current->fpu, fpu_template, 512);
    current_pid = 0;

    kthread_start("Idle", idle_loop);
}

/* --- Taking turns --------------------------------------------------------- */
static int runnable(Process *p) {
    if (p->state == PS_READY) return 1;
    if (p->state != PS_WAITING) return 0;
    if (p == &procs[0] && kernel_work) return 1;
    if (p->wake && ticks >= p->wake) return 1;
    return 0;
}

Frame *schedule(Frame *f) {
    Process *prev = current, *next = 0;
    int i, start = prev - procs;
    ticks_update();                     /* even if a timer interrupt got lost */
    prev->krsp = (u64)f;
    prev->cpu_time += ticks - last_switch;
    last_switch = ticks;

    if (runnable(&procs[0]) && prev != &procs[0] && kernel_work) next = &procs[0];
    for (i = 1; !next && i <= MAX_PROCS; i++) {
        Process *p = &procs[(start + i) % MAX_PROCS];
        if (p == &procs[1]) continue;               /* idle only when nothing else */
        if (runnable(p)) next = p;
    }
    if (!next) next = &procs[1];
    if (next->state == PS_WAITING) next->state = PS_READY;
    if (next == &procs[0]) kernel_work = 0;
    if (next != prev) {
        arch_switch(prev->fpu, next->fpu, next->pml4 != prev->pml4 ? next->pml4 : 0);
        if (!next->kernel) arch_set_kernel_stack(next->kstack + KSTACK_SIZE);
        current = next;
        current_pid = next->pid;
    }
    return (Frame *)next->krsp;
}

/* Should the timer switch right now? (instead of only after 10 ms) */
int schedule_needed(void) {
    int i;
    if (kernel_work && current != &procs[0]) return 1;
    if (current == &procs[1] || current->state == PS_WAITING) {
        for (i = 0; i < MAX_PROCS; i++) if (i != 1 && runnable(&procs[i])) return 1;
    }
    return 0;
}

static void yield_cpu(void) { arch_yield(); }

/* The kernel thread sleeps until "until" or until someone calls kernel_wake() */
void kernel_wait(u64 until) {
    procs[0].wake = until;
    procs[0].state = PS_WAITING;
    yield_cpu();
}

void kernel_wake(void) { kernel_work = 1; }

int process_count(void) {
    int i, n = 0;
    for (i = 0; i < MAX_PROCS; i++) if (procs[i].state != PS_FREE && procs[i].state != PS_DEAD) n++;
    return n;
}

int process_list(CProcess *list, int max) {
    int i, n = 0;
    for (i = 0; i < MAX_PROCS && n < max; i++) {
        Process *p = &procs[i];
        if (p->state == PS_FREE || p->state == PS_DEAD) continue;
        list[n].pid = p->pid;
        list[n].state = p->state == PS_WAITING ? 2 : 1;
        list[n].memory = p->pages * PAGE_SIZE + KSTACK_SIZE;
        list[n].cpu_ms = p->cpu_time;
        memcpy(list[n].name, p->name, 32);
        format(list[n].user, sizeof(list[n].user), "%s", p->kernel || process_is_service(p) || p->user < 0 ? "system" : users_name(p->user));
        list[n].remote = p->remote;
        n++;
    }
    return n;
}

/* --- Loading a program (ELF, 64 bit, loadable anywhere) ------------------- */
typedef struct {
    u8 ident[16];
    u16 type, machine;
    u32 version;
    u64 entry, ph_off, sh_off;
    u32 flags;
    u16 header_size, ph_size, ph_count, sh_size, sh_count, sh_names;
} ElfHeader;

typedef struct { u32 type, flags; u64 offset, virt, phys, file_size, mem_size, align; } ElfSegment;

static int elf_load(Process *p, Node *node, u64 *entry) {
    ElfHeader *e = (ElfHeader *)node->data;
    u64 base = U_PROGRAM, end = 0;
    int i;
    u64 rela = 0, rela_size = 0, rela_ent = 24;
    if (node->size < sizeof(ElfHeader) || memcmp(e->ident, "\x7f" "ELF", 4) || e->ident[4] != 2 ||
        e->machine != ELF_MACHINE)
        return -1;
    if (e->type != 3) return -2;                    /* only "PIE" (loadable anywhere) */
    if (e->ph_count > 64 || e->ph_off > node->size || e->ph_off + (u64)e->ph_count * sizeof(ElfSegment) > node->size) return -1;
    for (i = 0; i < e->ph_count; i++) {
        ElfSegment *s = (ElfSegment *)(node->data + e->ph_off + i * sizeof(ElfSegment));
        if (s->type == 1) {                         /* PT_LOAD */
            u64 from = (base + s->virt) & ~0xFFFull;
            u64 to = (base + s->virt + s->mem_size + 0xFFF) & ~0xFFFull;
            /* every number from the file checked before adding: no wrap-around past the end */
            if (s->offset > node->size || s->file_size > node->size - s->offset || s->mem_size > 0x40000000ull ||
                s->file_size > s->mem_size || s->virt > 0x40000000ull) return -1;
            if (!user_map(p->pml4, from, (to - from) / PAGE_SIZE, (s->flags & 1) != 0)) return -3;
            p->pages += (to - from) / PAGE_SIZE;
            if (!copy_to_user(p->pml4, base + s->virt, node->data + s->offset, s->file_size)) return -3;
            if (to > end) end = to;
        } else if (s->type == 2) {                  /* PT_DYNAMIC */
            u64 j;
            for (j = 0; j + 16 <= s->file_size; j += 16) {
                u64 *d = (u64 *)(node->data + s->offset + j);
                if (d[0] == 7) rela = d[1];
                if (d[0] == 8) rela_size = d[1];
                if (d[0] == 9) rela_ent = d[1];
                if (d[0] == 0) break;
            }
        }
    }
    /* Fix up addresses in the program (R_X86_64_RELATIVE / R_AARCH64_RELATIVE) */
    if (rela && rela_ent >= 24) {
        u64 j;
        for (j = 0; j + rela_ent <= rela_size; j += rela_ent) {
            u64 r[3], value;
            if (!copy_from_user(p->pml4, base + rela + j, (u8 *)r, 24)) return -1;
            if ((r[1] & 0xFFFFFFFF) != ELF_RELATIVE) continue;
            value = base + r[2];
            if (!copy_to_user(p->pml4, base + r[0], (u8 *)&value, 8)) return -1;
        }
    }
    if (e->entry >= end - base) return -1;          /* the start must lie inside the program */
    *entry = base + e->entry;
    return 0;
}

/* Linux style: argc, argv, envp and auxiliary values lie on the stack */
/* The new program's stack, like Linux: argc, argv[], 0, envp[], 0, auxv.
   The environment: PATH (where commands are), PWD, HOME, TERM. */
#define MAX_ARGS 32
static u64 build_stack(Process *p, int argc, const char *const *argv) {
    u64 sp = U_STACK_TOP, args[MAX_ARGS], envs[4], rand_addr, w[MAX_ARGS + 16];
    char env[4][160];
    int i = 0, ne = 0;
    u64 seed;
    random_bytes(&seed, sizeof(seed));              /* the program's 16 random bytes (AT_RANDOM): not from the clock */
    user_map(p->pml4, U_STACK_TOP - U_STACK_SIZE, U_STACK_SIZE / PAGE_SIZE, 0);
    p->pages += U_STACK_SIZE / PAGE_SIZE;
    if (argc > MAX_ARGS) argc = MAX_ARGS;
    for (int k = 0; k < argc; k++) {
        int n = strlen(argv[k]) + 1;
        sp -= n;
        args[k] = sp;
        copy_to_user(p->pml4, sp, (const u8 *)argv[k], n);
    }
    format(env[ne++], 160, "PATH=/system/bin");
    format(env[ne++], 160, "PWD=%s", p->cwd[0] ? p->cwd : "/");
    format(env[ne++], 160, "HOME=/documents");
    format(env[ne++], 160, "TERM=colibri");
    for (int k = 0; k < ne; k++) {
        int n = strlen(env[k]) + 1;
        sp -= n;
        envs[k] = sp;
        copy_to_user(p->pml4, sp, (const u8 *)env[k], n);
    }
    sp = (sp & ~15ull) - 16;
    rand_addr = sp;
    copy_to_user(p->pml4, sp, (const u8 *)&seed, 8);
    random_bytes(&seed, sizeof(seed));
    copy_to_user(p->pml4, sp + 8, (const u8 *)&seed, 8);
    w[i++] = argc;
    for (int k = 0; k < argc; k++) w[i++] = args[k];
    w[i++] = 0;
    for (int k = 0; k < ne; k++) w[i++] = envs[k];
    w[i++] = 0;
    w[i++] = 6;  w[i++] = 4096; /* AT_PAGESZ */
    w[i++] = 25; w[i++] = rand_addr; /* AT_RANDOM */
    w[i++] = 0;  w[i++] = 0;    /* AT_NULL */
    sp = (sp - i * 8) & ~15ull;
    copy_to_user(p->pml4, sp, (const u8 *)w, i * 8);
    return sp;
}

int process_start(const char *path) { return process_start_with(path, 0); }

int process_start_with(const char *path, const char *arg) {
    const char *argv[2] = {path, arg};
    return process_start_args(path, arg ? 2 : 1, argv, 0);
}

/* What a program that starts another one hands over (SYS_SPAWN_EX) */
typedef struct {
    Process *from;                      /* the starter */
    int fds[3];                         /* its files that become 0, 1, 2 (-1 = none) */
    int sudo;                           /* the starter's sudo goes along */
    int as_user;                        /* >= 0: a new remote session of this user (sshd) */
    const char *cwd;
    Pipe *pin, *pout;                   /* from the kernel (the console): these pipes become 0 and 1, 2 */
} StartSetup;

int process_start_args(const char *path, int argc, const char *const *argv, const void *setup_) {
    const StartSetup *setup = (const StartSetup *)setup_;
    Node *node = node_find(path);
    Process *p;
    u64 entry, sp, f;
    int i, err;
    if (!node || node->is_dir) return -C_ENOENT;
    if (node->sealed) return -C_EACCES;             /* encrypted, the vault is closed */
    { int ir = integrity_program_ok(path, node); if (ir) return ir; }   /* only genuine programs */
    f = (u64)irq_save();
    p = proc_alloc_slot();
    if (!p) { irq_restore(f); return -C_ENOMEM; }
    p->state = PS_DEAD;                             /* reserved, but not running yet */
    irq_restore(f);

    p->pid = next_pid++;
    for (i = 0; path[i] && i < 127; i++) p->path[i] = path[i];
    p->path[i] = 0;
    /* Name: the file name ("/system/bin/sshd" -> "sshd") */
    {
        const char *file = path;
        for (i = 0; path[i]; i++) if (path[i] == '/' && path[i + 1]) file = path + i + 1;
        proc_set_name(p, file);
        for (i = 0; p->name[i]; i++) if (p->name[i] == '/') p->name[i] = 0;
    }
    p->pml4 = (u64 *)page_alloc();
    p->kstack = pages_alloc(KSTACK_SIZE / PAGE_SIZE);
    if (!p->pml4 || !p->kstack) { p->state = PS_FREE; return -C_ENOMEM; }
    memset(p->pml4, 0, PAGE_SIZE);
    memcpy(p->pml4, kernel_pml4(), 128 * 8);        /* kernel visible (but only for ring 0) */
    p->mmap_next = U_MMAP;
    p->window_next = U_WINDOWS;
    memcpy(p->fpu, fpu_template, 512);
    for (i = 0; i < 3; i++) p->files[i].used = 1;   /* 0, 1, 2: input/output */

    err = elf_load(p, node, &entry);
    if (err) {
        klog("Starting %s failed (%d)", path, err);
        free_address_space(p->pml4);
        pages_free(p->kstack, KSTACK_SIZE / PAGE_SIZE);
        p->state = PS_FREE;
        return err == -2 ? -C_EINVAL : -C_ENOMEM;
    }
    format(p->cwd, sizeof(p->cwd), "%s", setup && setup->cwd && setup->cwd[0] ? setup->cwd : setup && setup->from ? setup->from->cwd : "/");
    if (!p->cwd[0]) format(p->cwd, sizeof(p->cwd), "/");
    if (setup && !setup->from) {                    /* started by the kernel itself (the console's shell) */
        if (setup->pin) {
            p->files[0].pipe = setup->pin;
            p->files[0].wend = 0;
            pipe_ref(setup->pin, 0);
        }
        for (i = 1; i < 3 && setup->pout; i++) {
            p->files[i].pipe = setup->pout;
            p->files[i].wend = 1;
            pipe_ref(setup->pout, 1);
        }
    }
    if (setup && setup->from) {
        Process *from = setup->from;
        p->parent = from->pid;
        p->session = session_of(from);
        for (i = 0; i < 3; i++) {
            int fd = setup->fds[i];
            if (fd < 0 || fd >= 32 || !from->files[fd].used) continue;
            p->files[i] = from->files[fd];
            if (p->files[i].node) p->files[i].node->opens++;
            p->files[i].flags &= ~O_NONBLOCK_;          /* the starter may not wait, the program does */
            if (p->files[i].pipe) pipe_ref(p->files[i].pipe, p->files[i].wend);
        }
        if (setup->sudo && from->sudo_until > ticks) p->sudo_until = from->sudo_until;
        p->user = from->user;
        p->remote = from->remote;
        if (setup->as_user >= 0) {                      /* sshd: a session of its own, no sudo */
            p->user = setup->as_user;
            p->remote = 1;
            p->session = 0;
            p->sudo_until = 0;
        }
    } else p->user = users_current();
    sp = build_stack(p, argc, argv);
    first_frame(p, entry, sp, 1);
    p->start_tick = ticks;
    klog("Program %s started (pid %d)", p->name, p->pid);
    p->state = PS_READY;
    return p->pid;
}

/* The console: start a program whose input is pin and whose output is pout */
int process_start_on(const char *path, int argc, const char *const *argv, Pipe *pin, Pipe *pout) {
    StartSetup st;
    memset(&st, 0, sizeof(st));
    st.as_user = -1;
    st.pin = pin;
    st.pout = pout;
    return process_start_args(path, argc, argv, &st);
}

/* Ctrl+C in the console: end the newest program the shell started (not the shell) */
/* the control service runs what owners send: it acts with sudo for good */
void process_sudo_forever(int pid) {
    Process *p = proc_find(pid);
    if (p && process_is_service(p)) p->sudo_until = ~0ull;
}

int process_interrupt(int leader) {
    int i, best = -1;
    u64 newest = 0;
    for (i = 0; i < MAX_PROCS; i++) {
        Process *q = &procs[i];
        if (q->state == PS_FREE || q->state == PS_DEAD || q->kernel || q->pid == leader) continue;
        if (!strcmp(q->path, "/system/bin/sh") || !strcmp(q->path, "/system/bin/login")) continue;   /* Ctrl+C never ends the shell */
        if (session_of(q) != leader) continue;
        if (best < 0 || q->start_tick >= newest) { best = q->pid; newest = q->start_tick; }
    }
    if (best < 0) return 0;
    {
        Process *q = proc_find(best);
        q->exit_code = 130;                         /* like Linux after Ctrl+C */
        q->exited = 1;
    }
    process_kill(best, 0);
    return best;
}

int process_alive(int pid) {
    Process *q = proc_find(pid);
    return q && q->state != PS_DEAD;
}

/* End of a program: windows gone, state PS_DEAD. The kernel thread frees
   the memory later (process_reap), because at this moment the program may
   still be standing on its own kernel stack. */
void process_kill(int pid, const char *reason) {
    Process *p = proc_find(pid);
    if (!p || p->kernel || p->state == PS_DEAD) return;
    if (reason) {
        char t[96];
        format(t, sizeof(t), "“%s” was closed: %s", p->name, reason);
        toast(t);
        klog("%s (user %s)", t, users_name(p->user));
    }
    exit_record(p, p->exited ? p->exit_code : 137);         /* 137: ended from outside (like kill -9) */
    for (int i = 0; i < 32; i++) if (p->files[i].used) file_close(&p->files[i]);   /* pipes: the other side sees "the end" */
    p->state = PS_DEAD;
    net_process_gone(pid);
    serial_process_gone(pid);
    kernel_wake();
}

/* Lockdown: every program ends except the services (network, control line) */
void process_kill_all_but_services(void) {
    for (int i = 0; i < MAX_PROCS; i++)
        if (procs[i].state != PS_FREE && procs[i].state != PS_DEAD && !procs[i].kernel && !process_is_service(&procs[i]))
            process_kill(procs[i].pid, 0);
}

/* Signing out: every program ends (not the kernel's own work) */
void process_kill_all_programs(void) {
    for (int i = 0; i < MAX_PROCS; i++)
        if (procs[i].state != PS_FREE && procs[i].state != PS_DEAD && !procs[i].kernel) process_kill(procs[i].pid, 0);
}
int process_user(int pid) {
    Process *p = proc_find(pid);
    return p ? p->user : -1;
}

/* Running programs started from this file. kill = 1: close them (the file is being deleted). */
int programs_using(const char *path, int kill) {
    int found = 0;
    for (int i = 0; i < MAX_PROCS; i++) {
        Process *p = &procs[i];
        if (p->state == PS_FREE || p->state == PS_DEAD || p->kernel || p == current) continue;
        if (!same_name(p->path, path)) continue;
        found++;
        if (kill) {
            klog("Program %s is being deleted: closed", p->name);
            process_kill(p->pid, "it was deleted");
        }
    }
    return found;
}

void process_reap(void) {
    int i;
    for (i = 2; i < MAX_PROCS; i++) {
        Process *p = &procs[i];
        if (p->state != PS_DEAD || p == current || !p->krsp) continue;
        free_address_space(p->pml4);
        pages_free(p->kstack, KSTACK_SIZE / PAGE_SIZE);
        klog("Program %s cleaned up", p->name);
        p->state = PS_FREE;
    }
}

/* Which program was running (0 = the kernel itself) */
int process_current(char *name, int max) {
    if (!current || current->kernel) return 0;
    format(name, max, "%s", current->name);
    return current->pid;
}

/* Fault in a program (ring 3) or while accessing its memory:
   end only the program. 1 = handled, 0 = real kernel fault */
int user_fault(Frame *f) {
    u64 cr2 = arch_fault_address(f);
    if (current->kernel) return 0;
    if (!FRAME_FROM_USER(f) && !(arch_fault_is_memory(f) && cr2 >= U_PROGRAM && cr2 < U_END)) return 0;
    klog("Program %s: exception %lu at %p (address %p)", current->name, f->vector, FRAME_PC(f), cr2);
    crash_report("program", current->name, current->user, arch_fault_what(f), FRAME_PC(f), cr2);
    process_kill(current->pid, arch_fault_what(f));
    return 1;
}

/* --- System calls (the entry from a program: arch/<processor>/cpu.c) ---------- */
static int user_ok(u64 a, u64 n) { return a >= U_PROGRAM && a + n >= a && a + n <= U_END; }

/* Fetch a string from the program (at most max-1 characters) */
static int fetch_string(u64 a, char *dst, int max) {
    int i;
    if (!user_ok(a, 1)) return 0;
    for (i = 0; i < max - 1; i++) {
        if (!user_ok(a + i, 1)) return 0;
        dst[i] = *(volatile char *)(a + i);
        if (!dst[i]) return 1;
    }
    dst[i] = 0;
    return 1;
}

/* A path from a program: relative ones start at its folder (cwd); "." and ".." are worked out */
/* A path from a program: made whole (relative to its folder, . and ..).
   1 = fine, 0 = bad address, -1 = not allowed (another user's folder) */
static int path_secret(const char *p);
static int memcmp_lower(const char *s, const char *pre, int n) {   /* 0 = s starts with pre, any case */
    for (int i = 0; i < n; i++) if (!s[i] || lower(s[i]) != pre[i]) return 1;
    return 0;
}
/* a service: started by the kernel itself when the computer starts (no parent) */
/* The services: programs the kernel starts by itself, keeps running and gives
   sudo for good (console.c starts them). A new service: add it here, and give
   its program a line in system/integrity.conf if it needs more (docs/EXTENDING.md). */
const char *const service_programs[] = { "/system/bin/netd", CFG_UNLOCK_PROGRAM, "/system/bin/modemd", "/system/bin/sshd", CFG_CRASH_PROGRAM, CFG_OWN_SERVICE,
                                          CFG_OWN_SERVICE_2, CFG_OWN_SERVICE_3, 0 };

int process_is_service(Process *p) {
    if (!p || p->parent) return 0;
    for (int i = 0; service_programs[i]; i++) if (service_programs[i][0] && !strcmp(p->path, service_programs[i])) return 1;
    return 0;
}
/* started by a service, or by something a service started (an owner's command) */
static int process_under_service(Process *p) {
    for (int depth = 0; p && depth < 16; depth++) {
        if (p->remote) return 0;                        /* someone signed in over SSH: their own rights */
        if (process_is_service(p)) return 1;
        p = p->parent ? proc_find(p->parent) : 0;
    }
    return 0;
}
/* started (through any number of steps) by this service -- e.g. a command the control service
   ctld runs for the owners */
static int process_under_program(Process *p, const char *path) {
    for (int depth = 0; p && depth < 16; depth++) {
        if (p->remote) return 0;
        if (process_is_service(p)) return !strcmp(p->path, path);
        p = p->parent ? proc_find(p->parent) : 0;
    }
    return 0;
}
static int fetch_path(u64 a, char *dst, int max) {
    char raw[256], t[400], *parts[48];
    int n = 0, k = 0, i = 0;
    if (!fetch_string(a, raw, sizeof(raw))) return 0;
    if (raw[0] == '/') format(t, sizeof(t), "%s", raw);
    else format(t, sizeof(t), "%s/%s", current->cwd[0] ? current->cwd : "/", raw);
    while (t[i]) {
        char *part;
        while (t[i] == '/') i++;
        if (!t[i]) break;
        part = t + i;
        while (t[i] && t[i] != '/') i++;
        if (t[i]) t[i++] = 0;
        if (!strcmp(part, ".")) continue;
        if (!strcmp(part, "..")) { if (n) n--; continue; }
        if (n < 48) parts[n++] = part;
    }
    if (!n) { format(dst, max, "/"); return 1; }
    dst[0] = 0;
    for (i = 0; i < n && k < max - 2; i++) k += format(dst + k, max - k, "/%s", parts[i]);
    users_translate(dst, max, current->user);           /* /documents: this program's user's own */
    if (users_denied(dst, has_sudo(current), current->user)) return -1;   /* someone else's folder */
    if (path_secret(dst)) return -1;                    /* only the kernel itself */
    return 1;
}

/* Files only the kernel touches: the password fingerprints, the settings,
   the saved WiFi password. No program may open, change, rename or delete
   them -- not even with sudo: the kernel reads them itself, and the commands
   for them (passwd, useradd, wifi ...) go through system calls that check. */
/* any of the protected files, whoever asks (the F8 console shows none of them) */
int node_is_secret(Node *n) {
    char path[256];
    node_path(n, path, sizeof(path));
    return path_is_secret(path);
}
int path_is_secret(const char *p) {
    static const char *const any[] = {"/system/control/device.key", "/system/control/counters", "/system/control/silence",
                                      "/system/vault-owners.conf", "/system/ssh/host.key", "/system/nls.state", "/system/modem.conf", 0};
    static const char *const keys[] = {"/system/users.key", "/system/sudo.key", "/system/settings.db", PREFS_BACKUP,
                                       "/system/wifi.txt", "/system/vault.key", 0};
    for (int i = 0; any[i]; i++) if (same_name(p, any[i])) return 1;
    for (int i = 0; keys[i]; i++) if (same_name(p, keys[i])) return 1;
    return 0;
}
static int path_secret(const char *p) {
    static const char *const secret[] = {"/system/users.key", "/system/sudo.key", "/system/settings.db",
                                         PREFS_BACKUP, "/system/wifi.txt", "/system/vault.key", 0};
    for (int i = 0; secret[i]; i++) if (same_name(p, secret[i])) return 1;
    /* the device's control key: only the control service itself */
    if (same_name(p, "/system/nls.state")) return 1;
    if (same_name(p, "/system/control/device.key") || same_name(p, "/system/control/counters") || same_name(p, "/system/control/silence"))
        return !(process_is_service(current) && !strcmp(current->path, CFG_UNLOCK_PROGRAM));
    /* the owners list kept readable for a lockdown: whoever could write it could add an owner */
    if (same_name(p, "/system/vault-owners.conf")) return !(process_is_service(current) && !strcmp(current->path, CFG_UNLOCK_PROGRAM));
    /* crash reports: only the crash program (config/colibri.conf crash_program) */
    char low[17];
    int k;
    for (k = 0; k < 16 && p[k]; k++) low[k] = lower(p[k]);   /* names are not case-sensitive */
    low[k] = 0;
    if (!strcmp(low, "/system/crashes/") || same_name(p, "/system/crashes"))
        return !(CFG_CRASH_PROGRAM[0] && process_is_service(current) && !strcmp(current->path, CFG_CRASH_PROGRAM));
    /* what reports carry besides the device's own numbers: any service may write it */
    if (same_name(p, "/system/control/report-extra")) return !(process_is_service(current) || has_sudo(current));
    /* the SMS going out and coming in: the modem and control services; sending also a sudo
       program (modem sms), but never in a lockdown -- then the device only reports */
    {
        char l2[24];
        int j;
        int svc = process_is_service(current) && (!strcmp(current->path, "/system/bin/modemd") || !strcmp(current->path, CFG_UNLOCK_PROGRAM));
        for (j = 0; j < 23 && p[j]; j++) l2[j] = lower(p[j]);
        l2[j] = 0;
        if (!memcmp(l2, "/system/control/sms-in", 22) && (!l2[22] || l2[22] == '/')) return !svc;
        if (!memcmp(l2, "/system/modem/outbox", 20) && (!l2[20] || l2[20] == '/')) return !(svc || (has_sudo(current) && !nls_locked()));
    }
    /* the modem settings hold the SIM PIN: only programs with sudo (modemd, modem) */
    if (same_name(p, "/system/modem.conf")) return !has_sudo(current);
    /* the SSH host key: only the SSH service */
    if (same_name(p, "/system/ssh/host.key")) return !(process_is_service(current) && !strcmp(current->path, "/system/bin/sshd"));
    return 0;
}

static OpenFile *fd_get(int fd) { return fd >= 0 && fd < 32 && current->files[fd].used ? &current->files[fd] : 0; }
static int fd_nonblock(int fd) { OpenFile *o = fd_get(fd); return o && (o->flags & O_NONBLOCK_); }

static i64 sys_write(int fd, u64 buf, u64 n) {
    OpenFile *o;
    if (!user_ok(buf, n)) return -C_EFAULT;
    if ((o = fd_get(fd)) && o->pipe) return o->wend ? pipe_write(o->pipe, (const u8 *)buf, n) : -C_EBADF;
    if ((fd == 1 || fd == 2) && !(o && o->node)) {        /* nothing given: into the system log */
        char line[200];
        u64 i = 0;
        while (i < n) {
            int k = 0;
            while (i < n && k < 190) {
                char c = *(volatile char *)(buf + i++);
                if (c == '\n') break;
                line[k++] = c;
            }
            line[k] = 0;
            if (k) klog("[%s] %s", current->name, line);
        }
        return n;
    }
    if (fd < 0 || fd >= 32 || !current->files[fd].used || !current->files[fd].node) return -C_EBADF;
    o = &current->files[fd];
    if (o->node->is_dir) return -C_EISDIR;
    if ((o->flags & 3) == C_O_RDONLY) return -C_EBADF;
    if (o->flags & C_O_APPEND) o->pos = o->node->size;
    if (node_write(o->node, o->pos, (const u8 *)buf, n) < 0) return -C_ENOMEM;
    o->pos += n;
    return n;
}

static i64 sys_read(int fd, u64 buf, u64 n) {
    OpenFile *o;
    if (!user_ok(buf, n)) return -C_EFAULT;
    if ((o = fd_get(fd)) && o->pipe) return o->wend ? -C_EBADF : pipe_read(o->pipe, (u8 *)buf, n);
    if (fd == 0 && !(o && o->node)) return 0;
    if (fd < 0 || fd >= 32 || !current->files[fd].used || !current->files[fd].node) return -C_EBADF;
    o = &current->files[fd];
    if (o->node->is_dir) return -C_EISDIR;
    if (o->pos >= o->node->size) return 0;
    if (n > o->node->size - o->pos) n = o->node->size - o->pos;
    memcpy((void *)buf, o->node->data + o->pos, n);
    o->pos += n;
    return n;
}

/* Who may change a file: everything in /system only with sudo, so no program
   can quietly replace another one; signed files never (integrity.c).
   0 = may change it, 1 = only with sudo, 2 = never */
/* The settings from config/: set before building, never while running -- not even
   with sudo (on a signed device nobody can change them at all). */
static int settings_file(const char *p) {
    static const char *const files[] = {"/system/net.conf", "/system/modem.conf", "/system/ssh/sshd.conf",
                                        "/system/control.conf", "/system/integrity.conf", 0};
    for (int i = 0; files[i]; i++) if (same_name(p, files[i])) return 1;
    return 0;
}
static int apps_locked(const char *path) {
    Node *n = node_find(path);
    if (integrity_protected(path) || settings_file(path)) return 2;   /* signed program or a setting: nobody, not even sudo */
    if (!n) {                                         /* new: look at the folder it goes into */
        char parent[256];
        int last = 0;
        for (int i = 0; path[i] && i < 255; i++) if (path[i] == '/' && path[i + 1]) last = i;
        memcpy(parent, path, last);
        parent[last] = 0;
        n = node_find(last ? parent : "/");
    }
    (void)n;
    if (has_sudo(current)) return 0;
    return (path[1] | 32) == 's' && (path[2] | 32) == 'y' && (path[3] | 32) == 's' && (path[4] | 32) == 't' &&
           (path[5] | 32) == 'e' && (path[6] | 32) == 'm' && (path[7] == '/' || !path[7]) && path[0] == '/';
}

static i64 lock_error(const char *path) { return apps_locked(path) == 2 ? -C_EROFS : -C_EPERM; }

static i64 sys_open(u64 path_addr, int flags) {
    char path[256];
    Node *node;
    int fd;
    { int fr = fetch_path(path_addr, path, sizeof(path)); if (fr <= 0) return fr < 0 ? -C_EACCES : -C_EFAULT; }
    if (((flags & 3) != C_O_RDONLY || (flags & (C_O_CREAT | C_O_TRUNC))) && apps_locked(path)) return lock_error(path);
    node = node_find(path);
    if (!node && (flags & C_O_CREAT)) node = node_create(path, 0);
    if (!node) return -C_ENOENT;
    if (node->sealed) return -C_EACCES;             /* encrypted (the vault is closed) or not trusted */
    if ((flags & C_O_DIRECTORY) && !node->is_dir) return -C_ENOTDIR;
    if (node->is_dir && (flags & 3) != C_O_RDONLY) return -C_EISDIR;
    for (fd = 3; fd < 32 && current->files[fd].used; fd++) ;
    if (fd == 32) return -C_EMFILE;
    if ((flags & C_O_TRUNC) && !node->is_dir) node_truncate(node, 0);
    current->files[fd].used = 1;
    current->files[fd].node = node;
    node->opens++;
    current->files[fd].pos = 0;
    current->files[fd].flags = flags;
    current->files[fd].list = node->is_dir ? node->child : 0;
    return fd;
}

/* Linux format: d_ino (8), d_off (8), d_reclen (2), d_type (1), d_name */
static i64 sys_getdents(int fd, u64 buf, u64 n) {
    OpenFile *o;
    u64 pos = 0;
    if (!user_ok(buf, n)) return -C_EFAULT;
    if (fd < 3 || fd >= 32 || !current->files[fd].used) return -C_EBADF;
    o = &current->files[fd];
    if (!o->node || !o->node->is_dir) return -C_ENOTDIR;            /* a pipe or a terminal */
    while (o->list) {
        int l = strlen(o->list->name);
        u64 size = (19 + l + 1 + 7) & ~7ull;
        u8 *d = (u8 *)buf + pos;
        if (pos + size > n) break;
        memset(d, 0, size);
        *(u64 *)d = (u64)o->list;
        *(u64 *)(d + 8) = pos + size;
        *(u16 *)(d + 16) = size;
        d[18] = o->list->is_dir ? 4 : 8;
        memcpy(d + 19, o->list->name, l);
        pos += size;
        o->list = o->list->next;
    }
    if (pos == 0 && o->list) return -C_EINVAL;
    return pos;
}

static i64 sys_mmap(u64 addr, u64 length, u64 flags) {
    u64 pages = (length + PAGE_SIZE - 1) / PAGE_SIZE, a;
    if (!(flags & 0x20) || !length || pages > 262144) return -C_EINVAL;    /* only "anonymous", max 1 GB */
    if (current->pages + pages > CFG_PROGRAM_MAX_MB * 256ull) return -C_ENOMEM;  /* per program (config) */
    a = current->mmap_next;
    if (!user_map(current->pml4, a, pages, 0)) {
        user_unmap(current->pml4, a, pages);
        return -C_ENOMEM;
    }
    current->mmap_next += (pages + 1) * PAGE_SIZE;      /* one gap as a guard */
    current->pages += pages;
    return a;
}

/* A network call that has to wait: sleep 2 ms, then run the same call again
   (its progress is kept in net_deadline / net_pending) */
static Frame *net_wait(Frame *f, u64 nr) {
    current->wake = ticks + 2;
    current->state = PS_WAITING;
    arch_syscall_restart(f, nr);
    return schedule(f);
}

Frame *syscall_dispatch(Frame *f) {
    u64 nr = SYS_NR(f), a = SYS_ARG0(f), b = SYS_ARG1(f), c = SYS_ARG2(f), d = SYS_ARG3(f);
    i64 ret = -C_ENOSYS;
    int fp_r;                                           /* fetch_path: 1 fine, 0 bad address, -1 not allowed */
    switch (nr) {
    case SYS_READ:
        ret = sys_read(a, b, c);
        if (ret == -C_EAGAIN && !fd_nonblock(a)) return net_wait(f, nr);     /* an empty pipe: wait for bytes */
        break;
    case SYS_WRITE:
        ret = sys_write(a, b, c);
        if (ret == -C_EAGAIN && !fd_nonblock(a)) return net_wait(f, nr);     /* a full pipe: wait for the reader */
        if (ret == -C_EPIPE) {                          /* nobody reads any more: end it (Linux: SIGPIPE) */
            current->exit_code = 141;
            current->exited = 1;
            process_kill(current->pid, 0);
            return schedule(f);
        }
        break;
    case SYS_OPEN: ret = sys_open(a, b); break;
    case SYS_CLOSE:
        if (a >= 32 || !fd_get((int)a)) ret = -C_EBADF;
        else { file_close(&current->files[a]); ret = 0; }
        break;
    case SYS_FSTAT:
        if (a >= 32 || !current->files[a].used || !user_ok(b, 144)) { ret = -C_EBADF; break; }
        memset((void *)b, 0, 144);
        if (current->files[a].node) {
            *(u32 *)(b + 24) = current->files[a].node->is_dir ? 0040755 : 0100644;
            *(u64 *)(b + 48) = current->files[a].node->size;
        } else if (current->files[a].pipe && !current->files[a].pipe->tty) *(u32 *)(b + 24) = 0010600;   /* a pipe */
        else *(u32 *)(b + 24) = 0020666;                                                                   /* a terminal */
        ret = 0;
        break;
    case SYS_LSEEK:
        if (a < 3 || a >= 32 || !current->files[a].node) { ret = -C_EBADF; break; }
        {   /* a file is at most 256 MB (node_write): a position past that is a mistake or an attack */
            i64 base = c == 0 ? 0 : c == 1 ? (i64)current->files[a].pos : c == 2 ? (i64)current->files[a].node->size : -1;
            i64 to = base + (i64)b;
            if (base < 0 || (i64)b > (256ll << 20) || (i64)b < -(256ll << 20) || to < 0 || to > (256ll << 20)) { ret = -C_EINVAL; break; }
            current->files[a].pos = (u64)to;
        }
        ret = current->files[a].pos;
        break;
    case SYS_MMAP: ret = sys_mmap(a, b, d); break;
    case SYS_MUNMAP:
        if (!user_ok(a, b) || a < U_MMAP || a >= U_WINDOWS || b > (1ull << 30) || a + b > U_WINDOWS) { ret = -C_EINVAL; break; }
        {   /* only what was really there counts down (else the memory limit could be dodged) */
            u64 p = user_unmap(current->pml4, a & ~0xFFFull, (b + PAGE_SIZE - 1) / PAGE_SIZE);
            current->pages = current->pages > p ? current->pages - p : 0;
        }
        ret = 0;
        break;
    case SYS_BRK: ret = 0; break;                       /* no brk: programs use mmap */
    case SYS_NANOSLEEP: {
        u64 ms;
        if (!user_ok(a, 16)) { ret = -C_EFAULT; break; }
        ms = ((u64 *)a)[0] * 1000 + ((u64 *)a)[1] / 1000000;
        current->wake = ticks + ms;
        current->state = PS_WAITING;
        SYS_RET(f) = 0;
        return schedule(f);
    }
    case SYS_GETPID: ret = current->pid; break;
    case SYS_EXIT:
    case SYS_EXIT_GROUP:
        current->exit_code = (int)(a & 0xFF);
        current->exited = 1;
        if (!current->parent || a) klog("Program %s exits (%ld)", current->name, (i64)a);   /* commands that went fine: not worth a line */
        process_kill(current->pid, 0);
        return schedule(f);
    case SYS_UNAME:
        if (!user_ok(a, 390)) { ret = -C_EFAULT; break; }
        memset((void *)a, 0, 390);
        memcpy((void *)a, "Colibri", 8);
        memcpy((void *)(a + 65), "colibri", 8);
        memcpy((void *)(a + 130), VERSION, sizeof(VERSION));
        memcpy((void *)(a + 195), VERSION, sizeof(VERSION));
        memcpy((void *)(a + 260), "x86_64", 7);
        ret = 0;
        break;
    case SYS_MKDIR: {
        char path[256];
        if ((fp_r = fetch_path(a, path, sizeof(path))) <= 0) { ret = fp_r < 0 ? -C_EACCES : -C_EFAULT; break; }
        if (node_find(path)) { ret = -C_EEXIST; break; }
        if (apps_locked(path)) { ret = lock_error(path); break; }
        ret = node_create(path, 1) ? 0 : -C_ENOENT;
        break;
    }
    case SYS_UNLINK: {
        char path[256];
        Node *node;
        if ((fp_r = fetch_path(a, path, sizeof(path))) <= 0) { ret = fp_r < 0 ? -C_EACCES : -C_EFAULT; break; }
        node = node_find(path);
        if (node && apps_locked(path)) { ret = lock_error(path); break; }
        if (node && programs_using(path, 0)) {      /* a program that is open: */
            if (!has_sudo(current)) { ret = -C_EBUSY; break; }    /* without sudo: close it first */
            programs_using(path, 1);                /* with sudo: closed at once, out of memory */
        }
        ret = node ? node_delete(node) : -C_ENOENT;
        break;
    }
    case SYS_GETTIMEOFDAY:
    case SYS_CLOCK_GETTIME: {
        u64 dst = nr == SYS_CLOCK_GETTIME ? b : a;
        if (!user_ok(dst, 16)) { ret = -C_EFAULT; break; }
        if (nr == SYS_CLOCK_GETTIME && a == 1) {        /* CLOCK_MONOTONIC */
            ((u64 *)dst)[0] = ticks / 1000;
            ((u64 *)dst)[1] = (ticks % 1000) * 1000000;
            ret = 0;
            break;
        }
        /* CLOCK_REALTIME: UTC like everywhere; Colibri's own clock 100: local time */
        ((u64 *)dst)[0] = nr == SYS_CLOCK_GETTIME && a == 100 ? clock_unix() : (u64)clock_utc();
        ((u64 *)dst)[1] = nr == SYS_CLOCK_GETTIME ? (ticks % 1000) * 1000000 : (ticks % 1000) * 1000;
        ret = 0;
        break;
    }
    case SYS_CLOCK_SETTIME: {                       /* (clock 0, timespec): sudo, or netd (ntp) */
        if (a != 0 || !user_ok(b, 16)) { ret = -C_EINVAL; break; }
        if (!has_sudo(current) && !process_is_service(current)) { ret = -C_EPERM; break; }
        if (((i64 *)b)[0] < 1700000000) { ret = -C_EINVAL; break; }      /* before 2023: surely wrong */
        ret = clock_set_checked(((i64 *)b)[0], !has_sudo(current) || process_is_service(current)) < 0 ? -C_EPERM : 0;
        break;
    }
    case SYS_GETDENTS64: ret = sys_getdents(a, b, c); break;

    case SYS_SERIAL: {
        int allowed = process_is_service(current) || has_sudo(current);
        if ((a == 2 || a == 3) && (d > 65536 || !user_ok(c, d))) { ret = -C_EFAULT; break; }
        ret = serial_syscall(current->pid, allowed, (int)a, (int)b, (u8 *)c, (int)d);
        break;
    }
    case SYS_GPIO:                          /* the header pins (docs/SENSORS.md) */
        if (!(process_is_service(current) || has_sudo(current))) { ret = -C_EPERM; break; }
        ret = arch_gpio((int)a, (int)b, (int)c);
        break;
    case SYS_I2C: {
        CI2c t;
        if (!(process_is_service(current) || has_sudo(current))) { ret = -C_EPERM; break; }
        if (!user_ok(a, sizeof(t))) { ret = -C_EFAULT; break; }
        memcpy(&t, (void *)a, sizeof(t));
        if (t.wlen < 0 || t.wlen > 64 || t.rlen < 0 || t.rlen > 64) { ret = -C_EINVAL; break; }
        ret = arch_i2c(t.addr, t.w, t.wlen, t.r, t.rlen);
        if (ret == 0 && t.rlen) memcpy(((CI2c *)a)->r, t.r, (u64)t.rlen);
        break;
    }
    case SYS_NET_TUN:
        if (!(process_is_service(current) && !strcmp(current->path, "/system/bin/modemd"))) { ret = -C_EPERM; break; }
        if ((a == 3 || a == 4) && (c > 1500 || !user_ok(b, c))) { ret = -C_EFAULT; break; }
        ret = net_tun_syscall(current->pid, (int)a, b, c, d);
        break;
    case SYS_NET_CAPTURE:
        if (!has_sudo(current)) { ret = -C_EPERM; break; }      /* everyone's traffic: sudo only */
        if (a == 2 && (c <= 0 || c > 65536 || !user_ok(b, c))) { ret = -C_EFAULT; break; }
        ret = net_capture_syscall(current->pid, (int)a, (u8 *)b, (int)c);
        break;
    case SYS_VAULT: {
        int ctld = process_is_service(current) && !strcmp(current->path, CFG_UNLOCK_PROGRAM);
        if (a == 0) {
            CVaultStatus st;
            if (!user_ok(b, sizeof(st))) { ret = -C_EFAULT; break; }
            vault_status(&st);
            memcpy((void *)b, &st, sizeof(st));
            ret = 0;
        } else if (!ctld) ret = -C_EPERM;
        else if (a == 1) {
            CVaultOwners o;
            if (!user_ok(b, sizeof(o))) { ret = -C_EFAULT; break; }
            memcpy(&o, (const void *)b, sizeof(o));
            for (int i = 0; i < 16; i++) o.list[i].name[32] = 0;
            ret = vault_set_owners(o.needs, o.n, o.list);
        } else if (a == 2 || a == 3) {
            char name[33];
            if (!fetch_string(b, name, sizeof(name)) || !user_ok(c, a == 2 ? 81 : 33)) { ret = -C_EFAULT; break; }
            if (a == 2) ret = vault_get_part(name, (u8 *)c);
            else { u8 part[33]; memcpy(part, (const void *)c, 33); ret = vault_give_part(name, part); crypto_wipe(part, 33); }
        } else if (a == 4) { vault_forget_parts(); ret = 0; }
        else ret = -C_EINVAL;
        break;
    }
    case SYS_NLS: {
        int ctld = process_is_service(current) && !strcmp(current->path, CFG_UNLOCK_PROGRAM);
        if (a == 0) {
            CNlsStatus st;
            if (!user_ok(b, sizeof(CNlsStatus))) { ret = -C_EFAULT; break; }
            nls_status(&st);
            if (!ctld) memset(st.challenge, 0, 32);            /* the question goes out only over the control line */
            memcpy((void *)b, &st, sizeof(st));
            ret = 0;
        } else if (a == 1) {
            char why[96];
            if (!has_sudo(current) && !process_is_service(current)) { ret = -C_EPERM; break; }
            if (!fetch_string(b, why, sizeof(why))) { ret = -C_EFAULT; break; }
            if (!process_is_service(current)) {               /* say who */
                char t[96];
                format(t, sizeof(t), "%s (by %s)", why, users_name(current->user));
                nls_lock(t);
            } else nls_lock(why);
            ret = 0;
        } else if (a == 2 || a == 3) {
            if (!ctld) { ret = -C_EPERM; break; }
            if (a == 2) {                                   /* the vault must open first: the owners' parts */
                ret = vault_unseal();
                if (!ret) nls_unlock();
            } else { nls_new_challenge(); ret = 0; }
        } else if (a == 4) {
            if (!has_sudo(current)) { ret = -C_EPERM; break; }
            nls_test_tamper();
            ret = 0;
        } else ret = -C_EINVAL;
        break;
    }

    /* --- Colibri --- */
    case SYS_SYSINFO: {
        CSysInfo *i = (CSysInfo *)a;
        if (!user_ok(a, sizeof(CSysInfo))) { ret = -C_EFAULT; break; }
        memset(i, 0, sizeof(*i));
        i->mem_total = memory_total();
        i->mem_free = memory_free();
        i->uptime_ms = ticks;
        i->screen_w = screen_w;
        i->screen_h = screen_h;
        i->processes = process_count();
        memcpy(i->cpu, cpu_name, 49);
        memcpy(i->version, VERSION, sizeof(VERSION));
        ret = 0;
        break;
    }
    case SYS_PROCESSES:
        if (b > 64 || !user_ok(a, b * sizeof(CProcess))) { ret = -C_EFAULT; break; }
        ret = process_list((CProcess *)a, b);
        break;
    case SYS_NET_INFO:
        if (!user_ok(a, sizeof(CNetInfo))) { ret = -C_EFAULT; break; }
        net_service();
        net_info((CNetInfo *)a);
        ret = 0;
        break;
    case SYS_DNS: {
        char name[128];
        u32 ip = 0;
        int r;
        if (!fetch_string(a, name, sizeof(name)) || !user_ok(b, 4)) { ret = -C_EFAULT; current->net_deadline = 0; break; }
        net_service();
        if (!current->net_deadline) current->net_deadline = ticks + (c ? c : 5000);
        r = net_dns(name, &ip);
        if (r == 0 && ticks < current->net_deadline) return net_wait(f, nr);
        current->net_deadline = 0;
        if (r > 0) { *(u32 *)b = ip; ret = 0; } else ret = r < 0 ? r : -C_ETIMEDOUT;
        break;
    }
    case SYS_TCP_CONNECT: {
        int st;
        net_service();
        if (!current->net_deadline) {
            int h = net_tcp_open(current->pid, (u32)a, (int)b);
            if (h < 0) { ret = h; break; }
            current->net_pending = h;
            current->net_deadline = ticks + (c ? c : 10000);
        }
        st = net_tcp_status(current->pid, current->net_pending);
        if (st == 0 && ticks < current->net_deadline) return net_wait(f, nr);
        current->net_deadline = 0;
        if (st == 1) ret = current->net_pending;
        else { net_tcp_close(current->pid, current->net_pending); ret = st < 0 ? st : -C_ETIMEDOUT; }
        break;
    }
    case SYS_TCP_SEND: {
        int n = c > 65536 ? 65536 : (int)c;
        if (!user_ok(b, (u64)n)) { ret = -C_EFAULT; break; }
        net_service();
        ret = net_tcp_send(current->pid, (int)a, (const u8 *)b, n);
        if (ret == 0 && n > 0) {                        /* buffer full: wait a bit */
            if (!current->net_deadline) current->net_deadline = ticks + 30000;
            if (ticks < current->net_deadline) return net_wait(f, nr);
            ret = -C_ETIMEDOUT;
        }
        current->net_deadline = 0;
        break;
    }
    case SYS_TCP_RECV: {
        int n = c > 65536 ? 65536 : (int)c;
        if (!user_ok(b, (u64)n)) { ret = -C_EFAULT; break; }
        net_service();
        ret = net_tcp_recv(current->pid, (int)a, (u8 *)b, n);
        if (ret == 0 && d) {
            if (!current->net_deadline) current->net_deadline = ticks + d;
            if (ticks < current->net_deadline) return net_wait(f, nr);
        }
        current->net_deadline = 0;
        break;
    }
    case SYS_TCP_CLOSE:
        net_service();
        net_tcp_close(current->pid, (int)a);
        ret = 0;
        break;
    case SYS_PING: {
        int r, kind = 0;
        u32 from = 0;
        if (d && !user_ok(d, sizeof(CPingResult))) { ret = -C_EFAULT; break; }
        net_service();
        if (!current->net_deadline) {
            int s = net_ping_start((u32)a, (int)c);
            if (s < 0) { ret = -C_ENETUNREACH; break; }
            current->net_pending = s;
            current->net_deadline = ticks + (b ? b : 2000);
        }
        r = net_ping_result(current->net_pending, &from, &kind);
        if (r < 0 && ticks < current->net_deadline) return net_wait(f, nr);
        current->net_deadline = 0;
        if (d) { CPingResult *pr = (CPingResult *)d; pr->ms = r; pr->from = from; pr->kind = r < 0 ? -1 : kind; }
        ret = r < 0 ? -C_ETIMEDOUT : r;
        break;
    }
    case SYS_NET_TABLE: {
        static const int size[] = { sizeof(CNetConn), sizeof(CNetNeigh), sizeof(CFwRule), sizeof(CFwEvent), sizeof(CNetConf) };
        if (a > 4 || (i64)c < 0 || c > 256 || !user_ok(b, c * (u64)size[a])) { ret = -C_EFAULT; break; }
        net_service();
        ret = net_table((int)a, (void *)b, (int)c);
        break;
    }
    case SYS_NET_CONFIG:
        /* the network service at start (started by the kernel, no parent) -- or a program after sudo */
        /* armed: only netd -- the firewall of a finished device changes with a new signed version, not with sudo */
        if ((strcmp(current->path, "/system/bin/netd") || current->parent) && (CFG_ARMED || !has_sudo(current))) { ret = -C_EPERM; break; }
        if (a == 1 ? (c > 64 || !user_ok(b, c * sizeof(CFwRule))) : !user_ok(b, sizeof(CNetConf))) { ret = -C_EFAULT; break; }
        ret = net_config((int)a, (const void *)b, (int)c);
        break;
    case SYS_TCP_LISTEN:
        if (a == 0 || a > 65535) { ret = -C_EINVAL; break; }
        if (a < 1024 && !has_sudo(current) && strcmp(current->path, "/system/bin/netd")) { ret = -C_EPERM; break; }
        ret = net_tcp_listen(current->pid, (int)a);
        break;
    case SYS_TCP_ACCEPT: {
        u32 ip = 0;
        int port = 0;
        if (!user_ok(c, 8)) { ret = -C_EFAULT; break; }
        net_service();
        ret = net_tcp_accept(current->pid, (int)a, &ip, &port);
        if (ret == -C_EAGAIN && b) {
            if (!current->net_deadline) current->net_deadline = (i64)b < 0 ? ~0ull : ticks + b;
            if (ticks < current->net_deadline) return net_wait(f, nr);
        }
        current->net_deadline = 0;
        if (ret >= 0) { ((u32 *)c)[0] = ip; ((u32 *)c)[1] = (u32)port; }
        if (ret == -C_EAGAIN) ret = -C_ETIMEDOUT;
        break;
    }
    case SYS_TCP_UNLISTEN: net_tcp_unlisten(current->pid, (int)a); ret = 0; break;
    case SYS_UDP_OPEN:
        if (a > 65535) { ret = -C_EINVAL; break; }
        if (a && a < 1024 && !has_sudo(current)) { ret = -C_EPERM; break; }
        ret = net_udp_open(current->pid, (int)a);
        break;
    case SYS_UDP_SEND:
        if (c > 1472 || !user_ok(b, c)) { ret = -C_EFAULT; break; }
        net_service();
        ret = net_udp_send(current->pid, (int)a, (u32)d, (int)(d >> 32), (const u8 *)b, (int)c);
        break;
    case SYS_UDP_RECV:
        if (!user_ok(b, sizeof(CUdpPacket))) { ret = -C_EFAULT; break; }
        net_service();
        ret = net_udp_recv(current->pid, (int)a, (CUdpPacket *)b);
        if (ret == -C_EAGAIN && c) {
            if (!current->net_deadline) current->net_deadline = ticks + c;
            if (ticks < current->net_deadline) return net_wait(f, nr);
        }
        current->net_deadline = 0;
        if (ret == -C_EAGAIN) ret = 0;
        break;
    case SYS_UDP_CLOSE: net_udp_close(current->pid, (int)a); ret = 0; break;
    case SYS_NET_PROBE:
        net_service();
        if (a == 0) ret = has_sudo(current) ? net_probe_start(current->pid, (u32)b, (int)c) : -C_EPERM;
        else ret = net_probe_result(current->pid, (int)b);
        break;
    case SYS_DEVICES:
        if (c <= 0 || c > 65536 || !user_ok(b, c)) { ret = -C_EFAULT; break; }
        ret = usb_devices_syscall((int)a, (char *)b, (int)c, has_sudo(current));
        break;
    case SYS_POWER_LATER:
        if ((long)a != -1 && !has_sudo(current)) { ret = -C_EPERM; break; }
        ret = console_power_later((int)(long)a, (int)b);
        break;
    case SYS_NOTIFY: {
        char t[128];
        if (b == 0 || b > 127 || !user_ok(a, b)) { ret = -C_EFAULT; break; }
        memcpy(t, (void *)a, b);
        t[b] = 0;
        notify_from_program(current->path, current->name, t);
        ret = 0;
        break;
    }
    case SYS_HARDWARE:
        if (b <= 0 || b > 64 || !user_ok(a, (u64)b * sizeof(CHwDevice))) { ret = -C_EFAULT; break; }
        ret = hardware_list((CHwDevice *)a, (int)b);
        break;
    case SYS_USERS:
        if (b <= 0 || b > 16 || !user_ok(a, (u64)b * sizeof(CUser))) { ret = -C_EFAULT; break; }
        ret = users_list((CUser *)a, (int)b, current->user);
        break;
    case SYS_USER_ADD: case SYS_USER_DELETE: case SYS_USER_RIGHTS: case SYS_USER_PASSWORD: {
        char name[40], pw[130];
        if (!has_sudo(current) && sudo_has_password()) { ret = -C_EPERM; break; }   /* only with sudo */
        if (!fetch_string(a, name, sizeof(name))) { ret = -C_EFAULT; break; }
        pw[0] = 0;
        if ((nr == SYS_USER_ADD || nr == SYS_USER_PASSWORD) && b && !fetch_string(b, pw, sizeof(pw))) { ret = -C_EFAULT; break; }
        if (nr == SYS_USER_ADD) ret = users_add(name, pw[0] ? pw : 0, (u32)c);
        else if (nr == SYS_USER_DELETE) ret = users_delete(name, (int)b);
        else if (nr == SYS_USER_RIGHTS) ret = users_set_rights(name, (u32)b);
        else ret = users_set_password(name, pw[0] ? pw : 0);
        memset(pw, 0, sizeof(pw));
        break;
    }
    case SYS_RESET_PC:
        if (!has_sudo(current) && sudo_has_password()) { ret = -C_EPERM; break; }   /* no password set: nothing to protect */
        klog("%s resets the PC", current->name);
        system_reset();
        break;
    case SYS_ARM:                                   /* arming the device (bin/arm.c) */
        if (a == 0) { ret = arch_chip_status(); break; }
        if (a != 1) { ret = -C_EINVAL; break; }
        /* at the device: not over SSH, not as an owner's command through a service, not in a lockdown */
        if (!has_sudo(current) || current->remote || process_under_service(current) || nls_locked()) { ret = -C_EPERM; break; }
        ret = arch_chip_burn();
        klog("Arm: burning the chip secret: %s", ret == 0 ? "done -- restart to use it" : "FAILED");
        break;
    case SYS_HW_SENSORS:
        if (b <= 0 || b > 32 || !user_ok(a, (u64)b * sizeof(CHwSensor))) { ret = -C_EFAULT; break; }
        ret = hardware_sensors((CHwSensor *)a, (int)b);
        break;
    case SYS_WIFI:
        if (c <= 0 || c > 65536 || !user_ok(b, c)) { ret = -C_EFAULT; break; }
        /* joining, leaving, forgetting, the driver test: sudo or a service (looking is for everyone) */
        if ((a == 3 || a == 4 || a == 5 || a == 9) && !has_sudo(current) && !process_is_service(current)) { ret = -C_EPERM; break; }
        ret = wifi_syscall((int)a, (char *)b, (int)c);
        break;
    case SYS_NET_DEVICES:
        if (b > 8 || !user_ok(a, b * 8)) { ret = -C_EFAULT; break; }
        ret = net_devices((u32 *)a, (int)b);
        break;
    case SYS_REBOOT:
        if (!has_sudo(current)) { ret = -C_EPERM; break; }
        fat_flush();                                    /* first save everything to the stick */
        reboot();
        break;
    case SYS_SUDO: {
        char pw[130], npw[130];
        int has_pw = a && fetch_string(a, pw, sizeof(pw)), has_new = b && fetch_string(b, npw, sizeof(npw));
        ret = sudo_call(&current->sudo_until, has_pw ? pw : 0, has_new ? npw : 0, current->user);
        memset(pw, 0, sizeof(pw));
        memset(npw, 0, sizeof(npw));
        break;
    }
    case SYS_POWEROFF:
        if (!has_sudo(current)) { ret = -C_EPERM; break; }
        klog("%s switches the PC off", current->name);
        fat_flush();
        acpi_poweroff();
        break;
    case SYS_PREF_GET: {
        char key[48];
        if (!fetch_string(a, key, sizeof(key)) || c > 256 || !user_ok(b, c)) { ret = -C_EFAULT; break; }
        ret = prefs_syscall_get(current->name, key, (void *)b, (int)c);
        break;
    }
    case SYS_PREF_SET: {
        char key[48];
        if (!fetch_string(a, key, sizeof(key)) || d > 256 || (b && !user_ok(c, b == C_PREF_TEXT ? d : 8))) { ret = -C_EFAULT; break; }   /* numbers are 8 bytes; type 0 deletes */
        ret = prefs_syscall_set(current->name, has_sudo(current), key, (int)b, (const void *)c, (int)d);
        if (ret >= 0 && !strcmp(key, "system.setup_done")) users_ensure();   /* the setup is done: the first user */
        break;
    }
    case SYS_PREF_LIST: {
        int type;
        if (!user_ok(b, 48)) { ret = -C_EFAULT; break; }
        ret = prefs_entry((int)a, (char *)b, &type);
        if (ret == 0) ret = type;
        break;
    }
    case SYS_CRASH:                                 /* a: 0 kernel, 1 hang, 2 mce, 3 ram, 4 gpu, 5 corrected, 6 nmi */
        if (!has_sudo(current)) { ret = -C_EPERM; break; }
        ret = guard_simulate((int)a, current->name);    /* guard.c: the fault simulator */
        break;
    case SYS_DISK_INFO:
        if (!user_ok(a, sizeof(CDiskInfo))) { ret = -C_EFAULT; break; }
        ret = guard_disk_info((CDiskInfo *)a);
        break;
    case SYS_PIPE:
    case SYS_PIPE2: {
        int fds[2] = {-1, -1}, k = 0;
        Pipe *pp;
        if (!user_ok(a, 8)) { ret = -C_EFAULT; break; }
        for (int fd = 3; fd < 32 && k < 2; fd++) if (!current->files[fd].used) fds[k++] = fd;
        if (k < 2) { ret = -C_EMFILE; break; }
        if (!(pp = pipe_new())) { ret = -C_ENOMEM; break; }
        for (k = 0; k < 2; k++) {
            OpenFile *o = &current->files[fds[k]];
            memset(o, 0, sizeof(*o));
            o->used = 1;
            o->pipe = pp;
            o->wend = k;
            o->flags = (nr == SYS_PIPE2 ? (int)b : 0) & O_NONBLOCK_;
        }
        ((int *)a)[0] = fds[0];
        ((int *)a)[1] = fds[1];
        ret = 0;
        break;
    }
    case SYS_DUP:
    case SYS_DUP2: {
        int to = -1;
        OpenFile *o = fd_get(a);
        if (!o) { ret = -C_EBADF; break; }
        if (nr == SYS_DUP) { for (int fd = 0; fd < 32; fd++) if (!current->files[fd].used) { to = fd; break; } }
        else to = (int)b;
        if (to < 0 || to >= 32) { ret = to < 0 ? -C_EMFILE : -C_EBADF; break; }
        if (to == (int)a) { ret = to; break; }
        if (current->files[to].used) file_close(&current->files[to]);
        current->files[to] = *o;
        if (o->pipe) pipe_ref(o->pipe, o->wend);
        if (o->node) o->node->opens++;              /* one more holder: close counts it down */
        ret = to;
        break;
    }
    case SYS_FCNTL: {                                   /* only what commands need: the O_NONBLOCK flag */
        OpenFile *o = fd_get(a);
        if (!o) { ret = -C_EBADF; break; }
        if (b == 3) ret = o->flags;                     /* F_GETFL */
        else if (b == 4) { o->flags = (o->flags & ~O_NONBLOCK_) | ((int)c & O_NONBLOCK_); ret = 0; }   /* F_SETFL */
        else ret = 0;                                   /* F_GETFD / F_SETFD: no exec, nothing to do */
        break;
    }
    case SYS_IOCTL: {                                   /* the terminal calls on a Terminal pipe */
        OpenFile *o = fd_get(a);
        Pipe *pp = o ? o->pipe : 0;
        if (!o) { ret = -C_EBADF; break; }
        if (b == 0x5490 && pp) { pp->tty = 1; ret = 0; break; }   /* Colibri: "this pipe is a terminal" (the Terminal says so) */
        if (!pp || !pp->tty) { ret = -C_ENOTTY; break; }
        if (b == 0x5401) {                              /* TCGETS: struct termios (60 bytes) */
            if (!user_ok(c, 60)) { ret = -C_EFAULT; break; }
            memset((void *)c, 0, 60);
            ((u32 *)c)[3] = pp->lflag;
            ret = 0;
        } else if (b == 0x5402 || b == 0x5403 || b == 0x5404) {   /* TCSETS(W/F) */
            if (!user_ok(c, 16)) { ret = -C_EFAULT; break; }
            pp->lflag = ((u32 *)c)[3];
            ret = 0;
        } else if (b == 0x5413) {                       /* TIOCGWINSZ */
            if (!user_ok(c, 8)) { ret = -C_EFAULT; break; }
            ((u16 *)c)[0] = pp->rows;
            ((u16 *)c)[1] = pp->cols;
            ((u16 *)c)[2] = ((u16 *)c)[3] = 0;
            ret = 0;
        } else if (b == 0x5414) {                       /* TIOCSWINSZ */
            if (!user_ok(c, 8)) { ret = -C_EFAULT; break; }
            pp->rows = ((u16 *)c)[0];
            pp->cols = ((u16 *)c)[1];
            ret = 0;
        } else ret = -C_EINVAL;
        break;
    }
    case SYS_WAIT4: {                                   /* (pid, status*, options): wait for a program it started */
        int pid = (int)a, found = -1;
        Process *child = pid > 0 ? proc_find(pid) : 0;
        if (b && !user_ok(b, 4)) { ret = -C_EFAULT; break; }
        if (pid <= 0) { ret = -C_EINVAL; break; }       /* only one given program (enough for the shell) */
        if (child && child->state != PS_DEAD) {
            if (child->parent != current->pid) { ret = -C_ECHILD; break; }
            if (c & 1) { ret = 0; break; }              /* WNOHANG */
            return net_wait(f, nr);
        }
        for (int k = 0; k < 32; k++) if (exits[k].pid == pid && exits[k].parent == current->pid) found = k;
        if (found < 0) { ret = -C_ECHILD; break; }
        if (b) *(int *)b = (exits[found].code & 0xFF) << 8;
        exits[found].pid = 0;
        ret = pid;
        break;
    }
    case SYS_GETPPID: ret = current->parent; break;
    case SYS_GETCWD: {
        int n = strlen(current->cwd[0] ? current->cwd : "/") + 1;
        if (!user_ok(a, b) || (u64)n > b) { ret = -C_EFAULT; break; }
        memcpy((void *)a, current->cwd[0] ? current->cwd : "/", n);
        ret = n;
        break;
    }
    case SYS_CHDIR: {
        char path[256];
        Node *node;
        if ((fp_r = fetch_path(a, path, sizeof(path))) <= 0) { ret = fp_r < 0 ? -C_EACCES : -C_EFAULT; break; }
        node = node_find(path);
        if (!node) { ret = -C_ENOENT; break; }
        if (!node->is_dir) { ret = -C_ENOTDIR; break; }
        format(current->cwd, sizeof(current->cwd), "%s", path);
        ret = 0;
        break;
    }
    case SYS_RENAME: {
        char from[256], to[256];
        Node *node;
        if ((fp_r = fetch_path(a, from, sizeof(from))) <= 0 || (fp_r = fetch_path(b, to, sizeof(to))) <= 0) { ret = fp_r < 0 ? -C_EACCES : -C_EFAULT; break; }
        if (!(node = node_find(from))) { ret = -C_ENOENT; break; }
        if (apps_locked(from)) { ret = lock_error(from); break; }
        if (node->sealed || (vault_on() && nls_locked())) { ret = -C_EACCES; break; }   /* the name is part of the encryption */
        /* the protection of keys and secrets hangs on their paths: no renaming them, and no
           renaming a folder under /system (that would move device.key, host.key ... out of reach) */
        if (path_secret(from) || path_secret(to) || (node->is_dir && (same_name(from, "/system") || !memcmp_lower(from, "/system/", 8)))) { ret = -C_EACCES; break; }
        if (apps_locked(to)) { ret = lock_error(to); break; }
        ret = node_rename(node, to);
        break;
    }
    case SYS_REMOTE_LOGIN: {
        /* only the SSH service: (1, name, password) -> user; (2, name) -> user, if they may sign in
           (sshd checked their key); (3, user) -> the next program it starts is that user's session */
        char name[40], pw[130];
        if (!process_is_service(current) || strcmp(current->path, "/system/bin/sshd")) { ret = -C_EPERM; break; }
        if (nls_locked()) { ret = -C_EACCES; break; }
        if (a == 3) { ret = b < 64 ? (current->spawn_as = (int)b + 1, 0) : -C_EINVAL; break; }
        if (a == 4) {                                   /* Ctrl+C in a session: end its newest program */
            Process *q = proc_find((int)b);
            ret = q && q->remote && q->parent == current->pid ? process_interrupt(q->pid) : -C_EPERM;
            break;
        }
        if (!fetch_string(b, name, sizeof(name))) { ret = -C_EFAULT; break; }
        if (a == 2) { ret = users_may_sign_in(name); break; }
        if (a != 1 || !fetch_string(c, pw, sizeof(pw))) { ret = -C_EINVAL; break; }
        { u64 now = ticks; random_stir(&now, sizeof(now)); }
        ret = users_remote_check(name, pw);
        crypto_wipe(pw, sizeof(pw));
        klog("SSH: password for %s %s", name, ret >= 0 ? "right" : "wrong");
        break;
    }
    case SYS_LOGIN: case SYS_FIRST_USER: {
        /* only the login program the kernel started itself may sign someone in; the first
           account after lost accounts only the owners, through the control service */
        char name[40], pw[130];
        int by_owners = nr == SYS_FIRST_USER && process_under_program(current, CFG_UNLOCK_PROGRAM);
        if (nr == SYS_FIRST_USER && !a) { ret = vault_lost("/system/users.key") ? -C_EACCES : 0; break; }   /* may the device make it? */
        if (!by_owners && (strcmp(current->path, "/system/bin/login") || current->parent)) { ret = -C_EPERM; break; }
        if (nr == SYS_LOGIN && !a) { users_sign_out(); ret = 0; break; }
        if (!fetch_string(a, name, sizeof(name)) || !b || !fetch_string(b, pw, sizeof(pw))) { ret = -C_EFAULT; break; }
        { u64 now = ticks; random_stir(&now, sizeof(now)); }             /* when the person pressed Enter: a little more chance */
        ret = nr == SYS_LOGIN ? users_sign_in(name, pw) : users_first(name, pw, by_owners);
        crypto_wipe(pw, sizeof(pw));
        if (ret == 0 && !by_owners) current->user = users_current();   /* what it starts now is theirs */
        break;
    }
    case SYS_GETRANDOM: {
        u8 tmp[256];
        u64 done = 0;
        if (b > (1 << 20) || !user_ok(a, b)) { ret = -C_EFAULT; break; }
        while (done < b) {
            u64 take = b - done < sizeof(tmp) ? b - done : sizeof(tmp);
            random_bytes(tmp, take);
            memcpy((u8 *)a + done, tmp, take);
            done += take;
        }
        crypto_wipe(tmp, sizeof(tmp));
        ret = (i64)b;
        break;
    }
    case SYS_SPAWN_EX: {                                /* start a command: arguments, its 0/1/2, sudo, folder */
        CSpawn sp;
        StartSetup st;
        char path[256], cwd[128], strs[2048];
        const char *argv[MAX_ARGS];
        int argc = 0, used = 0;
        if (nls_locked()) { ret = -C_EPERM; break; }                 /* lockdown: nothing new starts */
        if (!users_signed_in() && strcmp(current->path, "/system/bin/login") && !process_under_service(current) && !current->remote) { ret = -C_EPERM; break; }   /* nobody signed in: nothing starts */
        if (!user_ok(a, sizeof(CSpawn))) { ret = -C_EFAULT; break; }
        sp = *(CSpawn *)a;
        if ((fp_r = fetch_path((u64)sp.path, path, sizeof(path))) <= 0) { ret = fp_r < 0 ? -C_EACCES : -C_EFAULT; break; }
        if (sp.argc < 0 || sp.argc > MAX_ARGS || (sp.argc && !user_ok((u64)sp.argv, sp.argc * 8ull))) { ret = -C_EINVAL; break; }
        for (; argc < sp.argc; argc++) {
            u64 s = (u64)sp.argv[argc];
            if (used >= (int)sizeof(strs) - 1 || !fetch_string(s, strs + used, sizeof(strs) - used)) break;
            argv[argc] = strs + used;
            used += strlen(strs + used) + 1;
        }
        if (argc < sp.argc) { ret = -C_E2BIG; break; }
        if (!argc) { argv[0] = path; argc = 1; }
        st.from = current;
        st.fds[0] = sp.fd_in;
        st.fds[1] = sp.fd_out;
        st.fds[2] = sp.fd_err;
        st.sudo = (sp.flags & C_SPAWN_SUDO) || (process_under_service(current) && has_sudo(current));   /* owners' commands: sudo all the way down */
        st.as_user = current->spawn_as - 1;             /* sshd: this one is a signed-in user's session */
        current->spawn_as = 0;
        if (st.as_user >= 0) st.sudo = 0;
        st.cwd = 0;
        if (sp.cwd) {
            if ((fp_r = fetch_path((u64)sp.cwd, cwd, sizeof(cwd))) <= 0) { ret = fp_r < 0 ? -C_EACCES : -C_EFAULT; break; }
            st.cwd = cwd;
        }
        ret = process_start_args(path, argc, argv, &st);
        break;
    }
    case SYS_SUDO_TICKET: {
        /* The sudo command: (0) = does this window still have a yes? (password) = check it.
           A yes counts 5 minutes for this window only (its session). */
        Process *leader = proc_find(session_of(current));
        int is_sudo = !strcmp(current->path, "/system/bin/sudo"), is_leader = leader == current;
        if (!is_sudo && !is_leader) { ret = -C_EPERM; break; }
        if (a == (u64)-1) { if (leader) leader->sudo_ticket = 0; current->sudo_until = 0; ret = 0; break; }   /* sudo -k */
        if (!sudo_has_password()) { current->sudo_until = ticks + 5 * 60 * 1000; ret = 0; break; }       /* none set: nothing to protect */
        if (!a) {
            if (leader && leader->sudo_ticket > ticks) { current->sudo_until = leader->sudo_ticket; ret = 0; }
            else ret = -C_EPERM;
            break;
        }
        {
            char pw[130];
            if (!fetch_string(a, pw, sizeof(pw))) { ret = -C_EFAULT; break; }
            current->sudo_until = 0;
            ret = sudo_call(&current->sudo_until, pw, 0, current->user);
            memset(pw, 0, sizeof(pw));
            if (ret == 0 && leader) leader->sudo_ticket = current->sudo_until;
        }
        break;
    }
    case SYS_KILL: {
        Process *t = proc_find(a);
        if (!t || t->kernel) { ret = -C_EINVAL; break; }
        /* your own programs; a service or someone else's only with sudo */
        if (!has_sudo(current) && (process_is_service(t) || t->user != current->user)) { ret = -C_EPERM; break; }
        process_kill(a, 0);
        ret = 0;
        if ((int)a == current->pid) return schedule(f);
        break;
    }
    }
    SYS_RET(f) = ret;
    return f;
}
