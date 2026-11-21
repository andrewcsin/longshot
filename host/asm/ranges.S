/* The GPU-visible ranges' sort (host/asm/ranges.h): host/nvdrv.c hos_gpu_guest_ranges' sort by start */
#include "../../gpu/asm/lsasm.h"

/* void lsasm_sort_ranges(uint64_t (*ranges)[2], uint64_t (*tmp)[2], size_t n)
   A merge sort: runs of 16 pairs by insertion, then merges of runs twice as long a pass, from ranges to tmp and back. Two
   runs already in order (the mappings come mostly in address order) are copied, not merged. The merge takes the right
   pair only when its lo is below the left one's (stable) with no branch on it (cmov). One body for both levels: the pairs
   move in xmm registers, nothing wider pays at ~4000 of them.
   rdi: ranges; r12: n's bytes; rbx: a run's bytes; r13: the pass's source, r14: its destination; r15: the next pair's
   offset; r8, rbp: the left and the right run's next pair; r9, r10: their ends; r11: the destination's next pair */
LSASM_FUNC lsasm_sort_ranges
    LSASM_ARGS 3
    LSASM_PUSH rbx
    LSASM_PUSH rbp
    LSASM_PUSH r12
    LSASM_PUSH r13
    LSASM_PUSH r14
    LSASM_PUSH r15
    LSASM_END_PROLOGUE
    cmp rdx, 1
    jbe .Lsr_done
    mov r12, rdx
    shl r12, 4
    lea r9, [rdi + r12]         /* (the end) */
    mov r8, rdi
.Lsr_run:                       /* (r8: the run's first pair, r10: its end; r11: the pair put in) */
    lea r10, [r8 + 256]
    cmp r10, r9
    cmova r10, r9
    lea r11, [r8 + 16]
.Lsr_insert:
    cmp r11, r10
    jae .Lsr_run_done
    movdqu xmm0, [r11]
    mov rax, [r11]
    mov rcx, r11
.Lsr_shift:
    cmp rcx, r8
    jbe .Lsr_put
    cmp [rcx - 16], rax
    jbe .Lsr_put                /* (not above it: stays before it) */
    movdqu xmm1, [rcx - 16]
    movdqu [rcx], xmm1
    sub rcx, 16
    jmp .Lsr_shift
.Lsr_put:
    movdqu [rcx], xmm0
    add r11, 16
    jmp .Lsr_insert
.Lsr_run_done:
    mov r8, r10
    cmp r8, r9
    jb .Lsr_run
    mov ebx, 256
    mov r13, rdi
    mov r14, rsi
.Lsr_pass:
    cmp rbx, r12
    jae .Lsr_passes_done
    xor r15d, r15d
.Lsr_pair:
    cmp r15, r12
    jae .Lsr_pass_done
    lea rax, [r15 + rbx]        /* (the left run's end and the right one's, within n) */
    cmp rax, r12
    cmova rax, r12
    lea rcx, [rax + rbx]
    cmp rcx, r12
    cmova rcx, r12
    lea r8, [r13 + r15]
    lea r9, [r13 + rax]
    lea r10, [r13 + rcx]
    lea r11, [r14 + r15]
    mov r15, rcx
    mov rbp, r9
    cmp r9, r10
    jae .Lsr_copy_all           /* (no right run) */
    mov rax, [r9 - 16]
    cmp rax, [r9]
    jbe .Lsr_copy_all           /* (in order already) */
.Lsr_merge:
    xor ecx, ecx
    mov rax, [r8]
    mov rdx, r8
    cmp [rbp], rax
    setb cl
    cmovb rdx, rbp
    movdqu xmm0, [rdx]
    movdqu [r11], xmm0
    add r11, 16
    shl ecx, 4
    add rbp, rcx
    add r8, 16
    sub r8, rcx
    cmp r8, r9
    jae .Lsr_rest_right
    cmp rbp, r10
    jb .Lsr_merge
    mov rdx, r8                 /* (the right run done: the left one's rest) */
    mov rax, r9
    jmp .Lsr_copy
.Lsr_rest_right:
    mov rdx, rbp
    mov rax, r10
    jmp .Lsr_copy
.Lsr_copy_all:
    mov rdx, r8
    mov rax, r10
.Lsr_copy:                      /* ([rdx, rax) to r11) */
    cmp rdx, rax
    jae .Lsr_pair
    movdqu xmm0, [rdx]
    movdqu [r11], xmm0
    add rdx, 16
    add r11, 16
    jmp .Lsr_copy
.Lsr_pass_done:
    xchg r13, r14
    shl rbx, 1
    jmp .Lsr_pass
.Lsr_passes_done:
    cmp r13, rdi
    je .Lsr_done
    xor eax, eax                /* (an odd number of passes: the result is in tmp) */
.Lsr_back:
    movdqu xmm0, [r13 + rax]
    movdqu [rdi + rax], xmm0
    add rax, 16
    cmp rax, r12
    jb .Lsr_back
.Lsr_done:
    LSASM_POP r15
    LSASM_POP r14
    LSASM_POP r13
    LSASM_POP r12
    LSASM_POP rbp
    LSASM_POP rbx
    LSASM_RET
LSASM_ENDFUNC lsasm_sort_ranges
