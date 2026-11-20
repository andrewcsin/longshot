/* The NVN layer's kernels (host/asm/nvn.h): the walk of a submitted recording that copies its deferred binds' arrays */
#include "../../gpu/asm/lsasm.h"

#if defined(__AVX2__)
#define MOVU vmovdqu   /* (VEX moves: the AVX2 build's other code leaves the uppers dirty) */
#else
#define MOVU movdqu
#endif

/* uint8_t *lsasm_nvn_resolve(uint8_t *p, const lsasm_nvn_walk *w)
   resolve_deferred's walk (host/nvn_native.c), every record up to the one it leaves to its caller. The C walk branched
   on each record's op being a bind, which the stream's mix of ops leaves to chance (a C select of the word to test came
   back from gcc 14 as that branch), and copied each deferred bind's array with gw and a memcpy call. Here each record's
   word at +24 (a bind's source) or a zero word is chosen by cmov, so a record that is no deferred bind costs no branch
   taken; a deferred bind's array is copied in place by 16-byte moves, the last one overlapping.
   rdi: the record; r8: the window's base; r9: its end; r10: the bind ops; ebx: the buffers' bind op; edx: count - 1;
   rsi: the zero word; eax: op, then the array's bytes; ecx: size; r11: the word at +24, the source; r12: scratch */
LSASM_FUNC lsasm_nvn_resolve
    LSASM_ARGS 2
    LSASM_PUSH rbx
    LSASM_PUSH r12
    LSASM_END_PROLOGUE
    mov r8, [rsi]
    mov r9, [rsi + 8]
    mov r10, [rsi + 16]
    mov ebx, [rsi + 24]
    mov edx, [rsi + 28]
    dec edx
    lea rsi, [rip + .Lnr_zero]
.Lnr_rec:
    mov eax, [rdi]
    mov ecx, [rdi + 4]
    lea r11d, [rcx - 8]
    ror r11d, 3                 /* ((size - 8) / 8, its low bits on top: above 0x1FFFFFFE with size % 8, or size under 8:
                                   0 to 7 wrap to 0x1FFFFFFF and up) */
    cmp r11d, 0x1FFFFFFE
    ja .Lnr_stop
    lea r11d, [rax - 1]         /* (op 0, END, wraps: at count - 1 or above with op count and up as well) */
    cmp r11d, edx
    jae .Lnr_stop
    lea r11, [rdi + 24]
    bt r10, rax                 /* (op is under count, at most 64) */
    cmovnc r11, rsi
    mov r11, [r11]
    test r11, r11
    jnz .Lnr_bind
.Lnr_next:
    add rdi, rcx
    jmp .Lnr_rec
.Lnr_bind:                      /* (n: 1 to 32 handles of 8 bytes, or 1 to 16 ranges of 16; another n copies nothing) */
    cmp eax, ebx
    je .Lnr_bufs
    mov eax, [rdi + 16]
    lea r12d, [rax - 1]
    cmp r12d, 32
    jae .Lnr_next
    shl eax, 3
    jmp .Lnr_have
.Lnr_bufs:
    mov eax, [rdi + 20]
    lea r12d, [rax - 1]
    cmp r12d, 16
    jae .Lnr_next
    shl eax, 4
.Lnr_have:                      /* (left to the caller: an array past its record, a source outside the window) */
    lea r12d, [rax + 32]
    cmp r12, rcx
    ja .Lnr_stop
    cmp r11, r9
    jae .Lnr_stop
    mov r12, r9
    sub r12, r11
    cmp rax, r12
    ja .Lnr_stop
    add r11, r8
    cmp eax, 16
    jb .Lnr_8
    lea r12, [rax - 16]         /* (the last 16 bytes' offset; the moves before it from 0) */
    xor eax, eax
.Lnr_16:
    MOVU xmm0, [r11 + rax]
    MOVU [rdi + rax + 32], xmm0
    add rax, 16
    cmp rax, r12
    jb .Lnr_16
    MOVU xmm0, [r11 + r12]
    MOVU [rdi + r12 + 32], xmm0
    jmp .Lnr_next
.Lnr_8:
    mov rax, [r11]
    mov [rdi + 32], rax
    jmp .Lnr_next
.Lnr_stop:
    mov rax, rdi
    LSASM_POP r12
    LSASM_POP rbx
    LSASM_RET
LSASM_ENDFUNC lsasm_nvn_resolve

    LSASM_RODATA
    .p2align 3
.Lnr_zero:
    .quad 0
