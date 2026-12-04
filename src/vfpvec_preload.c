// libvfpvec.so - runs a PDK title's VFP short-vector routines where the CPU
// no longer can. pdk-run preloads it into every title it runs natively.
//
// See vfpvec.h for the problem. At load this checks whether FPSCR.LEN sticks;
// where it does (Cortex-A8, an ARMv7 kernel's VFP support code, qemu's
// Cortex-A8) nothing is done. Where it reads back 0 (an AArch32 process on an
// ARMv8 core), the title's own code is scanned for routines that vfpvec_region()
// accepts: a "vmsr fpscr" followed by VFP instructions the interpreter knows and
// a second "vmsr fpscr". The first vmsr becomes a permanently undefined
// instruction. Its SIGILL lands in on_sigill(), which applies the FPSCR value,
// runs the VFP instructions after it with vfpvec_step() on the saved register
// state, and resumes at the first instruction that is not one of them, so the
// title continues natively at the integer tail and the closing vmsr.
//
// Only the title's own objects are scanned (its executable and libraries loaded
// from outside the system and PDK directories). A SIGILL elsewhere goes to the
// handler that was installed before, or kills the process as it would have.
//
//   PDK_VFPVEC=0        do nothing
//   PDK_VFPVEC=1        patch even where FPSCR.LEN sticks (for testing on CPUs
//                       that keep short vectors, or that trap them, as qemu's
//                       Cortex-A15 does)
//   PDK_VFPVEC_DEBUG=1  list every routine patched

#define _GNU_SOURCE
#include <elf.h>
#include <link.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <ucontext.h>
#include <unistd.h>

#include "vfpvec.h"

#ifndef __arm__
#error "libvfpvec is for 32-bit ARM titles"
#endif

// udf #0x5646 ("VF"): permanently undefined in ARM state. Not one of the
// encodings Linux claims for breakpoints (0xe7f001f0-0xe7f001f2, 0xe7fddef1).
#define VFPVEC_UDF 0xe7f564f6u

// Upper bound on instructions run per routine: the scanner's limit is the
// length of straight-line code, this only guards against running away.
#define STEP_LIMIT 4096

// The kernel's VFP signal frame in uc_regspace (struct vfp_sigframe; arm64's
// compat_vfp_sigframe has the same layout).
#define VFP_MAGIC 0x56465001u
struct user_vfp {
    unsigned long long fpregs[32];
    unsigned long fpscr;
};
struct vfp_sigframe {
    unsigned long magic;
    unsigned long size;
    struct user_vfp ufp;
    unsigned long fpexc, fpinst, fpinst2;
};

struct patch {
    uint32_t addr;
    uint32_t insn;      // the original vmsr
};

static struct patch *s_patch;
static size_t s_npatch;
static struct sigaction s_prev;
static int s_debug;

static uint32_t get_fpscr(void)
{
    uint32_t v;
    __asm__ volatile("vmrs %0, fpscr" : "=r"(v));
    return v;
}

static void set_fpscr(uint32_t v)
{
    __asm__ volatile("vmsr fpscr, %0" : : "r"(v));
}

// 1 if the CPU drops FPSCR.LEN, so short vectors run as scalars.
static int short_vectors_lost(void)
{
    uint32_t old = get_fpscr();
    set_fpscr((old & ~VFPVEC_FPSCR_VECTOR) | 0x00030000u);
    uint32_t got = get_fpscr();
    set_fpscr(old);
    return (got & VFPVEC_FPSCR_LEN) == 0;
}

static const struct patch *find_patch(uint32_t addr)
{
    size_t lo = 0, hi = s_npatch;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        if (s_patch[mid].addr == addr)
            return &s_patch[mid];
        if (s_patch[mid].addr < addr)
            lo = mid + 1;
        else
            hi = mid;
    }
    return NULL;
}

static struct vfp_sigframe *find_vfp(ucontext_t *uc)
{
    char *p = (char *)uc->uc_regspace;
    const char *end = p + sizeof uc->uc_regspace;
    while (p + 2 * sizeof(unsigned long) <= end) {
        struct vfp_sigframe *f = (struct vfp_sigframe *)p;
        if (f->magic == VFP_MAGIC)
            return p + sizeof *f <= end ? f : NULL;
        if (f->magic == 0 || f->size == 0 || f->size > (size_t)(end - p))
            return NULL;
        p += f->size;
    }
    return NULL;
}

static void say(const char *msg)
{
    ssize_t r = write(2, msg, strlen(msg));
    (void)r;
}

static void pass_on(int sig, siginfo_t *si, void *ctx)
{
    if (s_prev.sa_flags & SA_SIGINFO) {
        s_prev.sa_sigaction(sig, si, ctx);
        return;
    }
    if (s_prev.sa_handler != SIG_DFL && s_prev.sa_handler != SIG_IGN) {
        s_prev.sa_handler(sig);
        return;
    }
    // Default action: returning re-runs the instruction, which now kills us.
    struct sigaction dfl;
    memset(&dfl, 0, sizeof dfl);
    dfl.sa_handler = SIG_DFL;
    (void)sigaction(sig, &dfl, NULL);      // cannot fail for SIGILL and SIG_DFL
}

static void on_sigill(int sig, siginfo_t *si, void *ctx)
{
    ucontext_t *uc = ctx;
    mcontext_t *mc = &uc->uc_mcontext;
    const struct patch *p = (mc->arm_cpsr & 0x20) ? NULL : find_patch((uint32_t)mc->arm_pc);
    if (!p) {
        pass_on(sig, si, ctx);
        return;
    }
    struct vfp_sigframe *vf = find_vfp(uc);
    if (!vf) {
        say("[vfpvec] no VFP state in the signal frame\n");
        abort();
    }

    unsigned long *const core[16] = {
        &mc->arm_r0, &mc->arm_r1, &mc->arm_r2, &mc->arm_r3, &mc->arm_r4, &mc->arm_r5,
        &mc->arm_r6, &mc->arm_r7, &mc->arm_r8, &mc->arm_r9, &mc->arm_r10, &mc->arm_fp,
        &mc->arm_ip, &mc->arm_sp, &mc->arm_lr, &mc->arm_pc,
    };
    uint32_t value = (uint32_t)*core[(p->insn >> 12) & 0xF];
    uint32_t pc = (uint32_t)mc->arm_pc + 4;

    if (value & VFPVEC_FPSCR_VECTOR) {
        struct vfpvec_cpu cpu;
        for (int i = 0; i < 16; i++)
            cpu.r[i] = (uint32_t)*core[i];
        memcpy(cpu.s, vf->ufp.fpregs, sizeof cpu.s);
        cpu.fpscr = value;
        cpu.membase = 0;

        // Run with the title's rounding mode and flags; collect what it raises.
        uint32_t mine = get_fpscr();
        set_fpscr(value & ~VFPVEC_FPSCR_VECTOR);
        for (int n = 0; n < STEP_LIMIT; n++) {
            uint32_t insn = *(const uint32_t *)(uintptr_t)pc;
            if (!vfpvec_step(&cpu, insn, pc))
                break;
            pc += 4;
        }
        value = get_fpscr();
        set_fpscr(mine);

        for (int i = 0; i < 15; i++)
            *core[i] = cpu.r[i];
        memcpy(vf->ufp.fpregs, cpu.s, sizeof cpu.s);
    }
    // The CPU keeps no LEN; store what it would have kept.
    vf->ufp.fpscr = value & ~VFPVEC_FPSCR_VECTOR;
    mc->arm_pc = pc;
}

// --- finding the routines ---------------------------------------------------

struct scan {
    int index;          // of the object in dl_iterate_phdr's order
    int counting;       // first pass counts, second fills s_patch
    size_t n;
    size_t cap;         // entries in s_patch
};

static int title_object(const struct dl_phdr_info *info, int index)
{
    const char *name = info->dlpi_name;
    if (index == 0)
        return 1;                           // the executable
    if (!name || name[0] != '/')
        return 0;                           // the vdso
    static const char *const system_dirs[] = { "/opt/", "/usr/", "/lib/", "/lib64/", "/system/",
                                          "/vendor/" };
    for (size_t i = 0; i < sizeof system_dirs / sizeof system_dirs[0]; i++)
        if (strncmp(name, system_dirs[i], strlen(system_dirs[i])) == 0)
            return 0;
    return 1;
}

static int scan_object(struct dl_phdr_info *info, size_t size, void *data)
{
    struct scan *s = data;
    int index = s->index++;
    (void)size;
    if (!title_object(info, index))
        return 0;
    size_t found = 0;
    for (int i = 0; i < info->dlpi_phnum; i++) {
        const ElfW(Phdr) *ph = &info->dlpi_phdr[i];
        if (ph->p_type != PT_LOAD || !(ph->p_flags & PF_X))
            continue;
        uintptr_t start = (info->dlpi_addr + ph->p_vaddr + 3) & ~(uintptr_t)3;
        uintptr_t end = (info->dlpi_addr + ph->p_vaddr + ph->p_filesz) & ~(uintptr_t)3;
        const uint32_t *code = (const uint32_t *)start;
        size_t words = (end - start) / 4;
        for (size_t w = 0; w < words; w++) {
            if (!vfpvec_is_vmsr_fpscr(code[w], NULL) || !vfpvec_region(code + w, words - w))
                continue;
            if (!s->counting) {
                if (s->n >= s->cap)
                    return 1;
                s_patch[s->n].addr = (uint32_t)(uintptr_t)&code[w];
                s_patch[s->n].insn = code[w];
            }
            s->n++;
            found++;
        }
    }
    if (!s->counting && found)
        fprintf(stderr, "[vfpvec] %s: running %zu short-vector routine(s) in software\n",
                index == 0 ? "executable" : info->dlpi_name, found);
    return 0;
}

static int cmp_patch(const void *a, const void *b)
{
    uint32_t x = ((const struct patch *)a)->addr, y = ((const struct patch *)b)->addr;
    return x < y ? -1 : x > y;
}

// The page stays executable while the word changes: a thread running there
// meanwhile does not fault, and if making it read-only again fails it still runs.
static int write_word(uint32_t addr, uint32_t value)
{
    long pagesz = sysconf(_SC_PAGESIZE);
    uintptr_t page = addr & ~(uintptr_t)(pagesz - 1);
    if (mprotect((void *)page, (size_t)pagesz, PROT_READ | PROT_WRITE | PROT_EXEC) != 0)
        return -1;
    *(volatile uint32_t *)(uintptr_t)addr = value;
    if (mprotect((void *)page, (size_t)pagesz, PROT_READ | PROT_EXEC) != 0)
        perror("[vfpvec] mprotect (page left writable)");
    __builtin___clear_cache((char *)(uintptr_t)addr, (char *)(uintptr_t)addr + 4);
    return 0;
}

__attribute__((constructor))
static void vfpvec_init(void)
{
    const char *env = getenv("PDK_VFPVEC");
    if (env && strcmp(env, "0") == 0)
        return;
    s_debug = getenv("PDK_VFPVEC_DEBUG") != NULL;
    int force = env && strcmp(env, "1") == 0;
    if (!force && !short_vectors_lost())
        return;

    struct scan s = { 0, 1, 0, 0 };
    dl_iterate_phdr(scan_object, &s);
    if (s.n == 0)
        return;
    s_patch = calloc(s.n, sizeof *s_patch);
    if (!s_patch)
        return;
    size_t counted = s.n;
    s = (struct scan){ 0, 0, 0, counted };
    dl_iterate_phdr(scan_object, &s);
    s_npatch = s.n;
    qsort(s_patch, s_npatch, sizeof *s_patch, cmp_patch);

    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_sigaction = on_sigill;
    sa.sa_flags = SA_SIGINFO | SA_RESTART;
    sigemptyset(&sa.sa_mask);
    if (sigaction(SIGILL, &sa, &s_prev) != 0) {
        perror("[vfpvec] sigaction");
        s_npatch = 0;
        return;
    }
    for (size_t i = 0; i < s_npatch; i++) {
        if (write_word(s_patch[i].addr, VFPVEC_UDF) != 0) {
            perror("[vfpvec] mprotect");
            continue;
        }
        if (s_debug)
            fprintf(stderr, "[vfpvec] %#x: vmsr fpscr, r%u\n", s_patch[i].addr,
                    (s_patch[i].insn >> 12) & 0xF);
    }
}
