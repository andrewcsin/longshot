/* The hand-written x86-64 kernels' common ground (gpu/vk/asm, host/asm): one header for both sides.

   In a .S file (preprocessed by clang or gcc: __ASSEMBLER__) it gives the symbol, unwind and calling-convention macros, so a
   kernel's body is written once, in Intel syntax, against the System V registers, and assembles for Windows (COFF, the Win64
   convention, SEH unwind data) and Linux (ELF, System V, DWARF CFI):

       #include "../../asm/lsasm.h"
       LSASM_FUNC lsasm_example        // the symbol, its unwind data begun
           LSASM_ARGS                  // first, always: Win64 saves rdi/rsi and moves its arguments into the System V ones
           LSASM_PUSH rbx              // each callee-saved register the body uses: rbx, rbp, r12-r15
           LSASM_SAVE_XMM              // the body uses xmm6-xmm15 (their low halves are callee-saved on Win64 only)
           LSASM_ALLOC 64              // stack scratch for the body at [rsp], rounded up to 16 bytes (Win64 has no red zone)
           LSASM_END_PROLOGUE
           ... body: arguments in rdi, rsi, rdx, rcx, r8, r9; result in rax (or xmm0) ...
           LSASM_FREE 64               // the epilogue, in the reverse order
           LSASM_RESTORE_XMM
           LSASM_POP rbx
           LSASM_RET                   // Win64: rsi/rdi back; ret
       LSASM_ENDFUNC lsasm_example

   The rules a kernel keeps:
   - a leaf: it calls nothing, so the stack needs no alignment and nothing above it needs to know its frame;
   - scratch, free in the body: rax, rcx, rdx, rsi, rdi, r8-r11, xmm0-xmm5 and every ymm's upper half; anything else is
    pushed (LSASM_PUSH) or saved (LSASM_SAVE_XMM) in the prologue; stack scratch is LSASM_ALLOC'd, after LSASM_SAVE_XMM so
    that it is at [rsp] in both conventions;
   - one epilogue (LSASM_RET) at the end: the DWARF CFI describes one exit. Early exits jump to it;
   - the stack arguments 7 and up (System V's) are not supported: six arguments at most;
   - AVX2/BMI2 only under #if defined(__AVX2__) / __BMI2__: the .S is preprocessed with the build's -march (x86-64-v3 or
     native on most PCs, x86-64-v2 or x86-64 on the CPUs without AVX2, nx2/build.py CPU), so each kernel has an SSE2 body too;
   - data (tables) in LSASM_RODATA, reached RIP-relative ([rip + table]): the Linux module is position-independent.

   A fault inside a kernel (guarded_copy's __try, gpu/vk/vk_memory.cpp) is unwound through the SEH data these macros write.
   On Windows the epilogue is laid out as Windows' unwinder recognises one, so that a thread stopped in it (a sampler's,
   a debugger's) unwinds to its caller too: the xmm restores and the vzeroupper first, then one add to rsp, the pops and
   the ret (LSASM_EPILOGUE).

   In C and C++ it gives LSASM_ABI for the kernels' declarations. The checks build every kernel twice: as Windows calls it, and
   with LSASM_TEST_SYSV, the System V body (what Linux runs) assembled for Windows and called through sysv_abi, so both
   conventions run on one PC (tests/asm_kit.py). */
#ifndef LSASM_H
#define LSASM_H

#if defined(_WIN32) && !defined(LSASM_TEST_SYSV)
#define LSASM_WIN64 1
#endif

#ifdef __ASSEMBLER__

.intel_syntax noprefix

#if defined(__AVX__)
#define LSASM_VZEROUPPER vzeroupper   /* (an AVX body's upper halves cleared before it returns) */
#else
#define LSASM_VZEROUPPER
#endif

#ifdef _WIN32   /* ---- COFF: SEH unwind data ---- */

.macro LSASM_FUNC name
    .text
    .p2align 5
    .globl \name
    .def \name
    .scl 2
    .type 32
    .endef
\name:
    .seh_proc \name
    .set lsasm_xmm_saved, 0
    .set lsasm_scratch, 0
    .set lsasm_free, 0
    .set lsasm_epilogue, 0
.endm
.macro LSASM_ENDFUNC name
    .seh_endproc
.endm
.macro LSASM_PUSH reg
    push \reg
    .seh_pushreg \reg
.endm
.macro LSASM_POP reg
    LSASM_EPILOGUE
    pop \reg
.endm
.macro LSASM_ALLOC n
    sub rsp, (\n + 15) / 16 * 16   /* (16s: Windows' xmm save offsets above it must stay multiples of 16) */
    .seh_stackalloc (\n + 15) / 16 * 16
    .set lsasm_scratch, lsasm_scratch + (\n + 15) / 16 * 16
.endm
.macro LSASM_FREE n
    .set lsasm_free, lsasm_free + (\n + 15) / 16 * 16   /* (the add: LSASM_EPILOGUE's) */
.endm
/* (the epilogue's start, at its first pop or its ret: Windows' unwinder takes an epilogue only as one add or lea to rsp,
   pops and a ret. Anything between, as the vzeroupper before the ret was, or the xmm restores after a first add, makes it
   undo the whole prologue on a stack pointer the epilogue has already moved up: a walk of a thread stopped there, the
   game's samplers' (host/mkw_glue.c unwind_step), went off the frame. So the vzeroupper comes first, and LSASM_FREE's
   and LSASM_RESTORE_XMM's frees are one add here) */
.macro LSASM_EPILOGUE
    .if lsasm_epilogue == 0
    LSASM_VZEROUPPER
    .if lsasm_free
    add rsp, lsasm_free
    .endif
    .set lsasm_epilogue, 1
    .endif
.endm
/* (the xmm saves' unwind codes here, not where LSASM_SAVE_XMM stored them: Windows reads their offsets from rsp as the
   prologue leaves it, so they count the scratch LSASM_ALLOC took below them) */
.macro LSASM_END_PROLOGUE
    .if lsasm_xmm_saved
    .irp i, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15
    .seh_savexmm xmm\i, lsasm_scratch + (\i - 6) * 16
    .endr
    .endif
    .seh_endprologue
.endm
#define LSASM_RODATA .section .rdata,"dr"

#else   /* ---- ELF: DWARF CFI ---- */

.macro LSASM_FUNC name
    .text
    .p2align 5
    .globl \name
    .hidden \name
    .type \name, @function
\name:
    .cfi_startproc
.endm
.macro LSASM_ENDFUNC name
    .cfi_endproc
    .size \name, . - \name
.endm
.macro LSASM_PUSH reg
    push \reg
    .cfi_adjust_cfa_offset 8
    .cfi_rel_offset \reg, 0
.endm
.macro LSASM_POP reg
    pop \reg
    .cfi_adjust_cfa_offset -8
    .cfi_restore \reg
.endm
.macro LSASM_ALLOC n
    sub rsp, (\n + 15) / 16 * 16
    .cfi_adjust_cfa_offset (\n + 15) / 16 * 16
.endm
.macro LSASM_FREE n
    add rsp, (\n + 15) / 16 * 16
    .cfi_adjust_cfa_offset -((\n + 15) / 16 * 16)
.endm
.macro LSASM_END_PROLOGUE
.endm
.macro LSASM_EPILOGUE   /* (the CFI describes every instruction: the vzeroupper stays before the ret) */
    LSASM_VZEROUPPER
.endm
#define LSASM_RODATA .section .rodata, "a", @progbits
    .section .note.GNU-stack, "", @progbits

#endif

#ifdef LSASM_WIN64   /* ---- Win64: the System V registers made from it ---- */

.macro LSASM_ARGS
    LSASM_PUSH rdi
    LSASM_PUSH rsi
    mov rdi, rcx
    mov rsi, rdx
    mov rdx, r8
    mov rcx, r9
    mov r8, [rsp + 56]   /* (the fifth and sixth: above the two pushes, the return address and the 32-byte home area) */
    mov r9, [rsp + 64]
.endm
/* xmm6-xmm15 in 160 bytes below the pushes (unaligned stores: the pushes before it leave rsp either way) */
.macro LSASM_SAVE_XMM
    sub rsp, 160
    .seh_stackalloc 160
    .irp i, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15
    movups [rsp + (\i - 6) * 16], xmm\i
    .endr
    .set lsasm_xmm_saved, 1   /* (their unwind codes: LSASM_END_PROLOGUE) */
.endm
/* (above LSASM_FREE's scratch, whose add is put off to the one of LSASM_EPILOGUE, with these 160 bytes) */
.macro LSASM_RESTORE_XMM
    .irp i, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15
    movups xmm\i, [rsp + lsasm_free + (\i - 6) * 16]
    .endr
    .set lsasm_free, lsasm_free + 160
.endm
.macro LSASM_RET
    LSASM_POP rsi
    LSASM_POP rdi
    ret
.endm

#else   /* ---- System V ---- */

.macro LSASM_ARGS
.endm
.macro LSASM_SAVE_XMM
.endm
.macro LSASM_RESTORE_XMM
.endm
.macro LSASM_RET
    LSASM_EPILOGUE
    ret
.endm

#endif

#else   /* ---- C and C++ ---- */

#if defined(LSASM_TEST_SYSV)
#define LSASM_ABI __attribute__((sysv_abi))
#else
#define LSASM_ABI
#endif

#endif
#endif
