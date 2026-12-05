// VFP short-vector emulation: the portable part (decoder, interpreter, scanner).
//
// ARMv7 VFP has a "short vector" mode: with FPSCR.LEN (bits 18:16) and
// FPSCR.STRIDE (bits 21:20) set, one VFP data-processing instruction whose
// destination is outside s0-s7 works on LEN+1 registers. Matrix code of the
// iPhone era (vfpmath) relies on it; Gameloft's PDK titles carry it. Cortex-A8
// runs it in hardware and ARMv7 kernels emulate it on later ARMv7 cores, but an
// AArch32 process on an ARMv8 core gets no short vectors and no trap: FPSCR.LEN
// reads back as 0 and every vector instruction quietly works on one register.
// The matrices come out wrong and the title draws nothing.
//
// This file knows the instructions; vfpvec_preload.c finds the routines in a
// title and runs them through vfpvec_step() from a SIGILL handler.

#ifndef VFPVEC_H
#define VFPVEC_H

#include <stddef.h>
#include <stdint.h>

#define VFPVEC_FPSCR_LEN     0x00070000u
#define VFPVEC_FPSCR_STRIDE  0x00300000u
#define VFPVEC_FPSCR_VECTOR  (VFPVEC_FPSCR_LEN | VFPVEC_FPSCR_STRIDE)

// Longest straight run, in instructions, from the vmsr that sets LEN to the one
// that clears it, outside the VFP instructions themselves.
#define VFPVEC_TAIL_MAX 8

struct vfpvec_cpu {
    uint32_t r[16];     // core registers; r[15] is not used, see vfpvec_step()
    uint32_t s[64];     // extension registers as words: d[k] is s[2k] (low), s[2k+1]
    uint32_t fpscr;     // as the program set it, LEN and STRIDE included
    uintptr_t membase;  // added to every address the program uses (0 on the device)
};

// Executes insn, found at address addr, if it is one this emulates; returns 1.
// Returns 0, with *cpu unchanged, for any other instruction.
int vfpvec_step(struct vfpvec_cpu *cpu, uint32_t insn, uint32_t addr);

// 1 if vfpvec_step() executes insn (for some register state).
int vfpvec_supported(uint32_t insn);

// 1 if insn is a VFP data-processing instruction that LEN turns into a vector one.
int vfpvec_vector_op(uint32_t insn);

// 1 if insn is "vmsr fpscr, rt" (unconditional, rt not pc); stores rt.
int vfpvec_is_vmsr_fpscr(uint32_t insn, unsigned *rt);

// code[0] is a "vmsr fpscr, rt". Returns 1 if what follows is a routine the
// handler can run whole: vfpvec_supported() instructions, at least one of them a
// vector op, then at most VFPVEC_TAIL_MAX plain integer data-processing
// instructions (no branch, no pc write, no memory access, no VFP), then another
// "vmsr fpscr". Anything else - a branch, a loop, a vector op after an integer
// one - is left alone. n is the number of words readable from code.
int vfpvec_region(const uint32_t *code, size_t n);

#endif
