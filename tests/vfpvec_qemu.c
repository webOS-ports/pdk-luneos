// ARM tests for libvfpvec, run under qemu-arm (make qemu-test).
//
//   vfpvec_qemu diff     with -cpu cortex-a8, which has VFP short vectors:
//                        runs each instruction vfpvec_step() emulates, natively
//                        in short-vector mode, and compares every register with
//                        what vfpvec_step() makes of the same state.
//   vfpvec_qemu matmul   a vfpmath-style 4x4 multiply in this program's own
//                        text, checked against a scalar one; a vector add
//                        whose results leave the routine in registers; and a
//                        scale with core-register moves mixed in. Passes on a CPU
//                        with short vectors, fails on one without (-cpu max, an
//                        ARMv8), and passes there again with libvfpvec preloaded.

#define _GNU_SOURCE
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>

#include "../src/vfpvec.h"

#ifndef __arm__
#error "an ARM test"
#endif

// --- matmul -----------------------------------------------------------------

// A = B * A, column-major; r0 = A, r1 = B. As Gameloft's routines do it.
void matmul_vec(float *a, const float *b);
__asm__(
    ".text\n.arm\n.fpu vfpv3\n.global matmul_vec\n.type matmul_vec, %function\n"
    "matmul_vec:\n"
    "  vpush {d8-d15}\n"
    "  mov r3, #0x82000000\n"
    "  orr r3, r3, #0x10\n"
    "  orr r3, r3, #0x30000\n"
    "  vmsr fpscr, r3\n"
    "  vldmia r1, {s16-s31}\n"
    "  vldmia r0, {s0-s7}\n"
    "  vmul.f32 s8, s16, s0\n"
    "  vmla.f32 s8, s20, s1\n"
    "  vmla.f32 s8, s24, s2\n"
    "  vmla.f32 s8, s28, s3\n"
    "  vmul.f32 s12, s16, s4\n"
    "  vmla.f32 s12, s20, s5\n"
    "  vmla.f32 s12, s24, s6\n"
    "  vmla.f32 s12, s28, s7\n"
    "  vstmia r0!, {s8-s15}\n"
    "  vldmia r0, {s0-s7}\n"
    "  vmul.f32 s8, s16, s0\n"
    "  vmla.f32 s8, s20, s1\n"
    "  vmla.f32 s8, s24, s2\n"
    "  vmla.f32 s8, s28, s3\n"
    "  vmul.f32 s12, s16, s4\n"
    "  vmla.f32 s12, s20, s5\n"
    "  vmla.f32 s12, s24, s6\n"
    "  vmla.f32 s12, s28, s7\n"
    "  vstmia r0, {s8-s15}\n"
    "  bic r3, r3, #0x370000\n"
    "  vmsr fpscr, r3\n"
    "  vpop {d8-d15}\n"
    "  bx lr\n"
    ".size matmul_vec, .-matmul_vec\n");

// out[0..3] = in[0..3] + in[4..7], stored after the vector part from the
// registers it left; returns in + 8, from the writeback of vldmia r1!. So the
// handler must hand back both the VFP registers and the core ones.
const float *vecadd_regs(float *out, const float *in);
__asm__(
    ".text\n.arm\n.fpu vfpv3\n.global vecadd_regs\n.type vecadd_regs, %function\n"
    "vecadd_regs:\n"
    "  vpush {d8-d15}\n"
    "  mov r3, #0x30000\n"
    "  vmsr fpscr, r3\n"
    "  vldmia r1!, {s16-s23}\n"
    "  vadd.f32 s8, s16, s20\n"
    "  mov r3, #0\n"
    "  vmsr fpscr, r3\n"
    "  vstmia r0, {s8-s11}\n"
    "  mov r0, r1\n"
    "  vpop {d8-d15}\n"
    "  bx lr\n"
    ".size vecadd_regs, .-vecadd_regs\n");

// m[i] *= k for a 4x4 matrix, then m[15] = 1.0 - as Brothers in Arms 2's
// matrix code does: the factor comes in through "vmov s0, r1" and the 1.0
// through a mov between vector instructions.
void scale_w1(float *m, float k);
__asm__(
    ".text\n.arm\n.fpu vfpv3\n.global scale_w1\n.type scale_w1, %function\n"
    "scale_w1:\n"
    "  vpush {d8-d15}\n"
    "  mov r3, #0x30000\n"
    "  vmsr fpscr, r3\n"
    "  vldmia r0, {s16-s31}\n"
    "  vmov s0, r1\n"
    "  vmul.f32 s16, s16, s0\n"
    "  vmul.f32 s20, s20, s0\n"
    "  mov r2, #0x3f800000\n"
    "  vmul.f32 s24, s24, s0\n"
    "  vmul.f32 s28, s28, s0\n"
    "  vmov s31, r2\n"
    "  vstmia r0, {s16-s31}\n"
    "  bic r3, r3, #0x370000\n"
    "  vmsr fpscr, r3\n"
    "  vpop {d8-d15}\n"
    "  bx lr\n"
    ".size scale_w1, .-scale_w1\n");

static int test_scale(void)
{
    float m[16];
    for (int i = 0; i < 16; i++)
        m[i] = (float)i * 0.75f - 4.0f;
    float want[16];
    for (int i = 0; i < 16; i++)
        want[i] = i == 15 ? 1.0f : m[i] * -1.5f;
    scale_w1(m, -1.5f);
    int bad = memcmp(m, want, sizeof m) != 0;
    if (bad)
        for (int i = 0; i < 16; i++)
            printf("  m[%d] = %g, want %g\n", i, m[i], want[i]);
    printf("scale: %s\n", bad ? "FAIL" : "ok");
    return bad;
}

static int test_regs(void)
{
    const float in[8] = { 1.5f, -2.0f, 3.25f, 100.0f, 0.5f, 4.0f, -3.25f, 0.125f };
    float out[4] = { 0 };
    const float *end = vecadd_regs(out, in);
    int bad = end != in + 8;
    for (int i = 0; i < 4; i++)
        if (out[i] != in[i] + in[4 + i]) {
            printf("  out[%d] = %g, want %g\n", i, out[i], in[i] + in[4 + i]);
            bad = 1;
        }
    if (end != in + 8)
        printf("  returned in + %d, want in + 8\n", (int)(end - in));
    printf("regs: %s\n", bad ? "FAIL" : "ok");
    return bad;
}

static int test_matmul(void)
{
    float a[16], b[16], want[16];
    for (int i = 0; i < 16; i++) {
        a[i] = (float)(i + 1) * 0.37f - 2.0f;
        b[i] = (float)((i * 7) % 16) * 0.61f + 0.25f;
    }
    for (int j = 0; j < 4; j++)
        for (int i = 0; i < 4; i++) {
            float acc = b[i] * a[j * 4];
            acc = acc + b[4 + i] * a[j * 4 + 1];
            acc = acc + b[8 + i] * a[j * 4 + 2];
            acc = acc + b[12 + i] * a[j * 4 + 3];
            want[j * 4 + i] = acc;
        }
    // Twice: the second call goes through the handler again.
    for (int round = 0; round < 2; round++) {
        float m[16];
        memcpy(m, a, sizeof m);
        matmul_vec(m, b);
        if (memcmp(m, want, sizeof m) != 0) {
            for (int i = 0; i < 16; i++)
                printf("  a[%d] = %g, want %g\n", i, m[i], want[i]);
            printf("matmul: FAIL\n");
            return 1;
        }
    }
    printf("matmul: ok\n");
    return 0;
}

// --- diff -----------------------------------------------------------------

// Runs one instruction with FPSCR = st->fpscr on registers st->s[0..31].
struct state {
    uint32_t s[32];
    uint32_t fpscr;
};

extern const uint32_t stub_start[], stub_slot[], stub_end[];
__asm__(
    ".text\n.arm\n.fpu vfpv3\n.global stub_start, stub_slot, stub_end\n"
    "stub_start:\n"
    "  push {r4, lr}\n"
    "  vpush {d8-d15}\n"
    "  vldmia r0, {d0-d15}\n"
    "  ldr r4, [r0, #128]\n"
    "  vmrs r1, fpscr\n"
    "  vmsr fpscr, r4\n"
    "stub_slot:\n"
    "  nop\n"
    "  vmsr fpscr, r1\n"
    "  vstmia r0, {d0-d15}\n"
    "  vpop {d8-d15}\n"
    "  pop {r4, pc}\n"
    "stub_end:\n");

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

static uint32_t rng = 12345;
static uint32_t next_rand(void)
{
    rng = rng * 1103515245u + 12345u;
    return rng >> 8;
}

static uint32_t random_float(void)
{
    uint32_t r = next_rand();
    float f;
    switch (r % 8) {
    case 0: f = 0.0f; break;
    case 1: f = -1.5f; break;
    default: f = ((float)(int)(r % 20001) - 10000.0f) / 97.0f; break;
    }
    uint32_t u;
    memcpy(&u, &f, 4);
    return u;
}

static unsigned elem(unsigned r, unsigned i, unsigned stride)
{
    return (r & ~7u) | ((r + i * stride) & 7u);
}

// A destination vector may only overlap a source vector it is identical to.
static int overlap(unsigned d, unsigned s, unsigned len, unsigned stride)
{
    if (s < 8 || d == s)
        return 0;                       // scalar source, or identical vectors
    for (unsigned i = 0; i < len; i++)
        for (unsigned j = 0; j < len; j++)
            if (elem(d, i, stride) == elem(s, j, stride))
                return 1;
    return 0;
}

static uint32_t put_d(uint32_t insn, unsigned d)
{
    return (insn & ~((0xFu << 12) | (1u << 22))) | ((d >> 1) << 12) | ((d & 1) << 22);
}
static uint32_t put_n(uint32_t insn, unsigned n)
{
    return (insn & ~((0xFu << 16) | (1u << 7))) | ((n >> 1) << 16) | ((n & 1) << 7);
}
static uint32_t put_m(uint32_t insn, unsigned m)
{
    return (insn & ~(0xFu | (1u << 5))) | (m >> 1) | ((m & 1) << 5);
}

static int test_diff(void)
{
    // Encodings from llvm-mc; register fields are replaced below.
    static const struct { uint32_t insn; int regs; const char *name; } ops[] = {
        { 0xee0c4a01, 3, "vmla" },  { 0xee084a4c, 3, "vmls" },  { 0xee184a4c, 3, "vnmla" },
        { 0xee184a0c, 3, "vnmls" }, { 0xee284a00, 3, "vmul" },  { 0xee284a4c, 3, "vnmul" },
        { 0xee384a0c, 3, "vadd" },  { 0xee384a4c, 3, "vsub" },  { 0xee884a0c, 3, "vdiv" },
        { 0xeeb04a48, 2, "vmov" },  { 0xeeb04ac8, 2, "vabs" },  { 0xeeb14a48, 2, "vneg" },
        { 0xeeb14ac8, 2, "vsqrt" }, { 0xeeb84a04, 1, "vmov#" },
    };
    static const unsigned regs[] = { 0, 3, 7, 8, 11, 14, 16, 21, 24, 31 };
    // LEN: scalar, 2, 4, 8; DN and FZ off and on. Stride 1 only: for STRIDE=0b11
    // QEMU 7.2 steps single-precision vectors by 4 registers where the ARM ARM
    // and the kernel's VFP support code (arch/arm/vfp/vfpsingle.c: vecstride =
    // 1 + (STRIDE == 0b11)) step by 2, so it is no reference there. test_vfpvec
    // covers stride 2.
    static const uint32_t fpscrs[] = { 0x00000000, 0x00010000, 0x00030000, 0x00070000,
                                       0x03030000, 0x02070000 };

    size_t pagesz = 4096, len = (size_t)((const char *)stub_end - (const char *)stub_start);
    uint32_t *buf = mmap(NULL, pagesz, PROT_READ | PROT_WRITE | PROT_EXEC,
                         MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (buf == MAP_FAILED) {
        perror("mmap");
        return 1;
    }
    memcpy(buf, stub_start, len);
    size_t slot = (size_t)(stub_slot - stub_start);
    void (*run)(struct state *) = (void (*)(struct state *))(void *)buf;

    unsigned cases = 0, bad = 0, skipped = 0;
    for (size_t o = 0; o < sizeof ops / sizeof ops[0]; o++)
    for (size_t f = 0; f < sizeof fpscrs / sizeof fpscrs[0]; f++)
    for (size_t di = 0; di < sizeof regs / sizeof regs[0]; di++)
    for (size_t ni = 0; ni < (ops[o].regs == 3 ? sizeof regs / sizeof regs[0] : 1); ni++)
    for (size_t mi = 0; mi < (ops[o].regs >= 2 ? sizeof regs / sizeof regs[0] : 1); mi++) {
        unsigned d = regs[di], n = regs[ni], m = regs[mi];
        uint32_t insn = put_d(ops[o].insn, d);
        if (ops[o].regs == 3)
            insn = put_n(insn, n);
        if (ops[o].regs >= 2)
            insn = put_m(insn, m);

        uint32_t fpscr = fpscrs[f];
        unsigned vlen = d < 8 ? 1 : ((fpscr >> 16) & 7) + 1;
        unsigned stride = ((fpscr >> 20) & 3) == 3 ? 2 : 1;
        if ((ops[o].regs == 3 && overlap(d, n, vlen, stride)) ||
            (ops[o].regs >= 2 && overlap(d, m, vlen, stride))) {
            skipped++;                  // UNPREDICTABLE
            continue;
        }

        struct state hw;
        for (int i = 0; i < 32; i++)
            hw.s[i] = random_float();
        hw.fpscr = fpscr;

        struct vfpvec_cpu emu;
        memset(&emu, 0, sizeof emu);
        memcpy(emu.s, hw.s, sizeof hw.s);
        emu.fpscr = fpscr;

        buf[slot] = insn;
        __builtin___clear_cache((char *)buf, (char *)buf + len);
        run(&hw);

        uint32_t mine = get_fpscr();
        set_fpscr(fpscr & ~VFPVEC_FPSCR_VECTOR);
        int done = vfpvec_step(&emu, insn, 0);
        set_fpscr(mine);

        cases++;
        if (!done || memcmp(emu.s, hw.s, sizeof hw.s) != 0) {
            if (bad++ < 10) {
                printf("  %s %#010x fpscr %#x d%u n%u m%u: %s\n", ops[o].name, insn, fpscr,
                       d, n, m, done ? "registers differ" : "not executed");
                for (int i = 0; i < 32; i++)
                    if (emu.s[i] != hw.s[i])
                        printf("    s%d: %#010x, hardware %#010x\n", i, emu.s[i], hw.s[i]);
            }
        }
    }
    printf("diff: %u cases, %u differ, %u UNPREDICTABLE skipped: %s\n", cases, bad, skipped,
           bad ? "FAIL" : "ok");
    return bad != 0;
}

int main(int argc, char **argv)
{
    if (argc == 2 && strcmp(argv[1], "diff") == 0)
        return test_diff();
    if (argc == 2 && strcmp(argv[1], "matmul") == 0)
        return test_matmul() | test_regs() | test_scale();
    fprintf(stderr, "usage: vfpvec_qemu diff|matmul\n");
    return 2;
}
