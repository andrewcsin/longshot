/* The hand-written x86-64 kernels' common ground (gpu/vk/asm, host/asm): one header for both sides.

   In a .S file (preprocessed by clang or gcc: __ASSEMBLER__) it gives the symbol, unwind and calling-convention macros, so a
   kernel's body is written once, in Intel syntax, against the System V registers, and assembles for Windows (COFF, the Win64
   convention, SEH unwind data) and Linux (ELF, System V, DWARF CFI):

       #include "../../asm/lsasm.h"
       LSASM_FUNC lsasm_example        // the symbol, its unwind data begun
           LSASM_ARGS 3                // first, always, with the kernel's count of arguments (0-6): Win64 saves rdi/rsi and
                                       // moves the arguments it was passed into the System V registers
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
   - a leaf: it calls nothing, so nothing above it needs to know its frame. Its body runs with rsp 16-byte aligned, as Win64
    asks of a function with a frame: the macros count the pushes and, where their count leaves rsp at 8 modulo 16, take 8
    bytes more below them (in the unwind data, and given back by the epilogue), so LSASM_ALLOC's scratch at [rsp] is
    16-byte aligned in both conventions;
   - the frame (the pushes, that padding, the xmm saves and the scratch) is one page at most, 4096 bytes: no store of it can
    skip the guard page below a Windows stack, which a larger frame would have to probe page by page. A larger one stops
    the assembly;
   - scratch, free in the body: rax, rcx, rdx, rsi, rdi, r8-r11, xmm0-xmm5 and every ymm's upper half; anything else is
    pushed (LSASM_PUSH) or saved (LSASM_SAVE_XMM) in the prologue; stack scratch is LSASM_ALLOC'd, after LSASM_SAVE_XMM so
    that it is at [rsp] in both conventions;
   - one epilogue (LSASM_RET) at the end: the DWARF CFI describes one exit. Early exits jump to it;
   - six arguments at most, each an integer or a pointer, and LSASM_ARGS given their count: it maps Win64's integer argument
    registers onto System V's, and a float or vector argument is in another register in each convention (Win64 numbers
    xmm0-xmm3 by the argument's position, System V counts the float ones alone). The stack arguments 7 and up (System V's)
    are not supported. On Win64 the fifth and sixth are read from the caller's stack only when the count says they were
    passed: a call of fewer owes its callee the 32-byte home area alone, and the slots above it may be past the stack's top;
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
    LSASM_FRAME_BEGIN
.endm
.macro LSASM_ENDFUNC name
    .seh_endproc
.endm
.macro LSASM_PUSH_ONE reg
    push \reg
    .seh_pushreg \reg
.endm
.macro LSASM_PAD   /* (LSASM_ALIGN's 8 bytes) */
    sub rsp, 8
    .seh_stackalloc 8
.endm
.macro LSASM_POP reg
    LSASM_EPILOGUE
    pop \reg
.endm
.macro LSASM_ALLOC n
    LSASM_ALIGN 1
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
   game's samplers' (host/mkw_glue.c unwind_step), went off the frame. So the vzeroupper comes first, and LSASM_FREE's,
   LSASM_RESTORE_XMM's and the padding's frees are one add here) */
.macro LSASM_EPILOGUE
    .if lsasm_epilogue == 0
    LSASM_VZEROUPPER
    .if lsasm_free + lsasm_pad
    add rsp, lsasm_free + lsasm_pad
    .endif
    .set lsasm_epilogue, 1
    .endif
.endm
/* (the xmm saves' unwind codes here, not where LSASM_SAVE_XMM stored them: Windows reads their offsets from rsp as the
   prologue leaves it, so they count the scratch LSASM_ALLOC took below them) */
.macro LSASM_UNWIND_END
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
    LSASM_FRAME_BEGIN
.endm
.macro LSASM_ENDFUNC name
    .cfi_endproc
    .size \name, . - \name
.endm
.macro LSASM_PUSH_ONE reg
    push \reg
    .cfi_adjust_cfa_offset 8
    .cfi_rel_offset \reg, 0
.endm
.macro LSASM_PAD
    sub rsp, 8
    .cfi_adjust_cfa_offset 8
.endm
.macro LSASM_POP reg
    LSASM_EPILOGUE
    pop \reg
    .cfi_adjust_cfa_offset -8
    .cfi_restore \reg
.endm
.macro LSASM_ALLOC n
    LSASM_ALIGN 1
    sub rsp, (\n + 15) / 16 * 16
    .cfi_adjust_cfa_offset (\n + 15) / 16 * 16
    .set lsasm_scratch, lsasm_scratch + (\n + 15) / 16 * 16
.endm
.macro LSASM_FREE n
    add rsp, (\n + 15) / 16 * 16
    .cfi_adjust_cfa_offset -((\n + 15) / 16 * 16)
.endm
.macro LSASM_UNWIND_END
.endm
/* (at the first pop or the ret: the padding given back. The CFI describes every instruction, so the vzeroupper may stay
   anywhere before the ret) */
.macro LSASM_EPILOGUE
    .if lsasm_epilogue == 0
    LSASM_VZEROUPPER
    .if lsasm_pad
    add rsp, 8
    .cfi_adjust_cfa_offset -8
    .endif
    .set lsasm_epilogue, 1
    .endif
.endm
#define LSASM_RODATA .section .rodata, "a", @progbits
    .section .note.GNU-stack, "", @progbits

#endif

/* ---- the frame's count, both object formats: its padding and its bound ---- */

.macro LSASM_FRAME_BEGIN
    .set lsasm_pushes, 0
    .set lsasm_aligned, 0
    .set lsasm_pad, 0
    .set lsasm_xmm_saved, 0
    .set lsasm_scratch, 0
    .set lsasm_free, 0
    .set lsasm_epilogue, 0
.endm
.macro LSASM_PUSH reg
    .if lsasm_aligned
    .error "lsasm.h: LSASM_PUSH after LSASM_SAVE_XMM or LSASM_ALLOC: the pushes come first"
    .endif
    LSASM_PUSH_ONE \reg
    .set lsasm_pushes, lsasm_pushes + 1
.endm
/* (rsp 16-byte aligned below the pushes, once, before the first xmm save or scratch, or at the prologue's end: at the
   entry it is 8 modulo 16 (the return address), so an even count of pushes leaves it there and 8 bytes more are taken.
   frame: whether there is a frame to align; a function that pushes nothing and takes nothing has none) */
.macro LSASM_ALIGN frame
    .if lsasm_aligned == 0
    .set lsasm_aligned, 1
    .if \frame
    .if (lsasm_pushes & 1) == 0
    .set lsasm_pad, 8
    LSASM_PAD
    .endif
    .endif
    .endif
.endm
.macro LSASM_END_PROLOGUE
    LSASM_ALIGN lsasm_pushes
    .if (lsasm_pushes * 8 + lsasm_pad + lsasm_xmm_saved * 160 + lsasm_scratch) > 4096
    .error "lsasm.h: a kernel frame is 4096 bytes at most (its pushes, padding, xmm saves and LSASM_ALLOC): no stack probe"
    .endif
    LSASM_UNWIND_END
.endm
.macro LSASM_ARGS_COUNT count
    .if (\count < 0) || (\count > 6)
    .error "lsasm.h: LSASM_ARGS takes the kernel's count of arguments, 0 to 6"
    .endif
.endm

#ifdef LSASM_WIN64   /* ---- Win64: the System V registers made from it ---- */

.macro LSASM_ARGS count:req
    LSASM_ARGS_COUNT \count
    LSASM_PUSH rdi
    LSASM_PUSH rsi
    .if \count >= 1
    mov rdi, rcx
    .endif
    .if \count >= 2
    mov rsi, rdx
    .endif
    .if \count >= 3
    mov rdx, r8
    .endif
    .if \count >= 4
    mov rcx, r9
    .endif
    .if \count >= 5
    mov r8, [rsp + 56]   /* (the fifth and sixth: above the two pushes, the return address and the 32-byte home area) */
    .endif
    .if \count >= 6
    mov r9, [rsp + 64]
    .endif
.endm
/* xmm6-xmm15 in 160 bytes below the pushes and their padding (movups: no fault, should a caller have left the stack
   misaligned) */
.macro LSASM_SAVE_XMM
    LSASM_ALIGN 1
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

.macro LSASM_ARGS count:req
    LSASM_ARGS_COUNT \count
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
