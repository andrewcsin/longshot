/* The write marks' walk (host/asm/collect.h): host/rx_backend.c collect_in's asm walk (HOS_COLLECT_ASM) */
#include "../../gpu/asm/lsasm.h"

/* ZF set if the 256 marks from page \at are all clear (xmm1: zero) */
.macro LCM_CLEAR_256 at
#if defined(__AVX2__)
    vmovdqu ymm0, [rdi + \at]
    vmovdqu ymm2, [rdi + \at + 64]
    vmovdqu ymm3, [rdi + \at + 128]
    vmovdqu ymm4, [rdi + \at + 192]
    vpor ymm0, ymm0, [rdi + \at + 32]
    vpor ymm2, ymm2, [rdi + \at + 96]
    vpor ymm3, ymm3, [rdi + \at + 160]
    vpor ymm4, ymm4, [rdi + \at + 224]
    vpor ymm0, ymm0, ymm2
    vpor ymm3, ymm3, ymm4
    vpor ymm0, ymm0, ymm3
    vptest ymm0, ymm0
#else
    movdqu xmm0, [rdi + \at]
    movdqu xmm2, [rdi + \at + 16]
    movdqu xmm3, [rdi + \at + 32]
    movdqu xmm4, [rdi + \at + 48]
    .irp off, 64, 128, 192      /* (por's memory operand must be aligned: loads first) */
    movdqu xmm5, [rdi + \at + \off]
    por xmm0, xmm5
    movdqu xmm5, [rdi + \at + \off + 16]
    por xmm2, xmm5
    movdqu xmm5, [rdi + \at + \off + 32]
    por xmm3, xmm5
    movdqu xmm5, [rdi + \at + \off + 48]
    por xmm4, xmm5
    .endr
    por xmm0, xmm2
    por xmm3, xmm4
    por xmm0, xmm3
    pcmpeqb xmm0, xmm1
    pmovmskb ecx, xmm0
    cmp ecx, 0xFFFF
#endif
.endm

/* size_t lsasm_collect_marks(uint8_t *marks, uint64_t *p, uint64_t p1, uint32_t *out, size_t room)
   Most ranges hold no mark at a submit: 256 marks are tested at once (from any page: unaligned loads) while none is set,
   then a 32-mark window gives a mask of the set ones, walked low bit first. A range's last marks are read in one test of
   the 256 ending at p1 (32 or more left), then in windows, the last ending at p1: both reach back below p, read only (a
   mark there, walked already or outside the range, only fails the test), and the window's bits below p are dropped.
   The ends were most of the steps of the C word walk's 8- and 32-mark tests, with ~1,465 ranges a scan. Only marks read
   as set are written, each with xchg.
   The reads that decide the pages after one taken come after its xchg, as in collect_in's C walks: the window's mask is
   used on only while its next set mark is the next page; otherwise (a gap, or no mark left in it) the marks are read
   again from the page after the one taken, so a mark another thread publishes there meanwhile is taken in this pass.
   rax: the pages written; rbx: the window's first page; rdx: p1; r8: room; r9: out; r10: p; r11: where the windows
   stop (the marked block's end, or p1); r12: the window's marks; r13: a mark taken, the next set mark's page */
LSASM_FUNC lsasm_collect_marks
    LSASM_ARGS 5
    LSASM_PUSH rbx
    LSASM_PUSH r12
    LSASM_PUSH r13
    LSASM_END_PROLOGUE
    mov r9, rcx                 /* (rcx: the shifts' count) */
    mov r10, [rsi]
    xor eax, eax
#if defined(__AVX2__)
    vpxor xmm1, xmm1, xmm1
#else
    pxor xmm1, xmm1
#endif
    cmp r10, rdx
    jae .Lcm_done
.Lcm_block:                     /* (p < p1) */
    mov r11, rdx
    sub r11, r10
    cmp r11, 256
    jb .Lcm_tail
    LCM_CLEAR_256 r10
    jnz .Lcm_marked
    add r10, 256
    cmp r10, rdx
    jb .Lcm_block
    jmp .Lcm_done
.Lcm_marked:                    /* (the block's windows, then blocks again) */
    lea r11, [r10 + 256]
    jmp .Lcm_window
.Lcm_tail:                      /* (under 256 left: the last 256 tested, then windows to the end) */
    cmp r11, 32
    mov r11, rdx
    jb .Lcm_window
    cmp rdx, 256
    jb .Lcm_window
    lea rbx, [rdx - 256]
    LCM_CLEAR_256 rbx
    jnz .Lcm_window
    mov r10, rdx
    jmp .Lcm_done
.Lcm_window:                    /* (p < r11 <= p1) */
    mov rbx, r10
    mov rcx, rdx
    sub rcx, r10
    cmp rcx, 32
    jae .Lcm_load
    lea rbx, [rdx - 32]         /* (fewer than 32 left: the window ending at p1, or marks' first 32 below page 32) */
    xor ecx, ecx
    cmp rdx, 32
    cmovb rbx, rcx
.Lcm_load:
#if defined(__AVX2__)
    vpcmpeqb ymm0, ymm1, [rdi + rbx]
    vpmovmskb r12d, ymm0
#else
    movdqu xmm0, [rdi + rbx]
    movdqu xmm2, [rdi + rbx + 16]
    pcmpeqb xmm0, xmm1
    pcmpeqb xmm2, xmm1
    pmovmskb r12d, xmm0
    pmovmskb ecx, xmm2
    shl ecx, 16
    or r12d, ecx
#endif
    not r12d                    /* (a bit a set mark) */
    mov rcx, r10
    sub rcx, rbx
    shr r12d, cl                /* (those below p dropped: read, not ours) */
    shl r12d, cl
    lea rcx, [rbx + 32]
    sub rcx, rdx
    jbe .Lcm_kept
    shl r12d, cl                /* (and those at p1 and past it: a window from marks' start) */
    shr r12d, cl
.Lcm_kept:
    lea r10, [rbx + 32]         /* (p after the window, where none is set) */
    cmp r10, rdx
    cmova r10, rdx
    test r12d, r12d
    jz .Lcm_next
    bsf ecx, r12d
.Lcm_take:                      /* (ecx: the bit of the next set mark) */
    add rcx, rbx                /* (the page) */
    cmp rax, r8
    jae .Lcm_full
    xor r13d, r13d
    xchg [rdi + rcx], r13b
    test r13b, r13b
    jz .Lcm_taken               /* (cleared meanwhile by another collection: not this one's) */
    mov [r9 + rax * 4], ecx
    inc rax
.Lcm_taken:
    lea r10, [rcx + 1]          /* (p after the page) */
    lea r13d, [r12 - 1]
    and r12d, r13d
    jz .Lcm_next                /* (no mark left in the window: read again from p) */
    bsf ecx, r12d
    lea r13, [rbx + rcx]
    cmp r13, r10
    je .Lcm_take                /* (the next page: taken from this read) */
.Lcm_next:                      /* (a gap: read again from p) */
    cmp r10, r11
    jb .Lcm_window
    cmp r10, rdx
    jb .Lcm_block
    jmp .Lcm_done
.Lcm_full:                      /* (out is full: p at the page found, still marked) */
    mov r10, rcx
.Lcm_done:
    mov [rsi], r10
    LSASM_POP r13
    LSASM_POP r12
    LSASM_POP rbx
    LSASM_RET
LSASM_ENDFUNC lsasm_collect_marks
