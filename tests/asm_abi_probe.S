/* Probes of gpu/asm/lsasm.h's macros, for tests/test_asm_abi.py: kernels that use every part of the frame and clobber
   every register they may, and a harness that calls one with the callee-saved registers set to known values and says
   which came back changed. */
#include "../gpu/asm/lsasm.h"

/* uint64_t lsasm_probe_args(a, b, c, d, e, f): a + 2b + 3c + 4d + 5e + 6f, every saved register clobbered */
LSASM_FUNC lsasm_probe_args
    LSASM_ARGS 6
    LSASM_PUSH rbx
    LSASM_PUSH rbp
    LSASM_PUSH r12
    LSASM_PUSH r13
    LSASM_PUSH r14
    LSASM_PUSH r15
    LSASM_SAVE_XMM
    LSASM_END_PROLOGUE
    mov rax, rdi
    lea rax, [rax + rsi * 2]
    imul r10, rdx, 3
    add rax, r10
    lea rax, [rax + rcx * 4]
    imul r10, r8, 5
    add rax, r10
    imul r10, r9, 6
    add rax, r10
    mov rbx, -1
    mov rbp, -1
    mov r12, -1
    mov r13, -1
    mov r14, -1
    mov r15, -1
    mov rdi, -1
    mov rsi, -1
    .irp i, 0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15
    pcmpeqd xmm\i, xmm\i
    .endr
    LSASM_RESTORE_XMM
    LSASM_POP r15
    LSASM_POP r14
    LSASM_POP r13
    LSASM_POP r12
    LSASM_POP rbp
    LSASM_POP rbx
    LSASM_RET
LSASM_ENDFUNC lsasm_probe_args

/* uint64_t lsasm_probe_clobber(x): x + 1, the same registers clobbered */
LSASM_FUNC lsasm_probe_clobber
    LSASM_ARGS 1
    LSASM_PUSH rbx
    LSASM_PUSH r12
    LSASM_PUSH r15
    LSASM_SAVE_XMM
    LSASM_END_PROLOGUE
    lea rax, [rdi + 1]
    mov rbx, -1
    mov r12, -1
    mov r15, -1
    mov rdi, -1
    mov rsi, -1
    .irp i, 0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15
    pcmpeqd xmm\i, xmm\i
    .endr
    LSASM_RESTORE_XMM
    LSASM_POP r15
    LSASM_POP r12
    LSASM_POP rbx
    LSASM_RET
LSASM_ENDFUNC lsasm_probe_clobber

/* uint64_t lsasm_probe_fault(const uint64_t* p): the same frame with 40 bytes of scratch, the registers clobbered, then *p
   read (a fault, for the unwind check) */
LSASM_FUNC lsasm_probe_fault
    LSASM_ARGS 1
    LSASM_PUSH rbx
    LSASM_PUSH r12
    LSASM_PUSH r15
    LSASM_SAVE_XMM
    LSASM_ALLOC 40
    LSASM_END_PROLOGUE
    mov qword ptr [rsp], -1
    mov qword ptr [rsp + 32], -1
    mov rbx, -1
    mov r12, -1
    mov r15, -1
    mov rsi, -1
    .irp i, 0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15
    pcmpeqd xmm\i, xmm\i
    .endr
    mov rax, [rdi]
    mov rdi, -1
    LSASM_FREE 40
    LSASM_RESTORE_XMM
    LSASM_POP r15
    LSASM_POP r12
    LSASM_POP rbx
    LSASM_RET
LSASM_ENDFUNC lsasm_probe_fault

/* uint64_t lsasm_probe_align0/1/2(x): rsp modulo 16 in the body, which must be 0 (Win64 asks it of a function with a
   frame; LSASM_ALLOC's scratch at [rsp] is 16-byte aligned so). Scratch alone, one push and scratch, two pushes and the
   xmm saves: an even and an odd count of pushes in both conventions (Win64's LSASM_ARGS pushes two more) */
LSASM_FUNC lsasm_probe_align0
    LSASM_ARGS 1
    LSASM_ALLOC 16
    LSASM_END_PROLOGUE
    mov qword ptr [rsp], -1
    mov rax, rsp
    and rax, 15
    LSASM_FREE 16
    LSASM_RET
LSASM_ENDFUNC lsasm_probe_align0

LSASM_FUNC lsasm_probe_align1
    LSASM_ARGS 1
    LSASM_PUSH rbx
    LSASM_ALLOC 8
    LSASM_END_PROLOGUE
    mov qword ptr [rsp], -1
    mov rbx, -1
    mov rax, rsp
    and rax, 15
    LSASM_FREE 8
    LSASM_POP rbx
    LSASM_RET
LSASM_ENDFUNC lsasm_probe_align1

LSASM_FUNC lsasm_probe_align2
    LSASM_ARGS 1
    LSASM_PUSH rbx
    LSASM_PUSH r12
    LSASM_SAVE_XMM
    LSASM_END_PROLOGUE
    mov rbx, -1
    mov r12, -1
    .irp i, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15
    pcmpeqd xmm\i, xmm\i
    .endr
    mov rax, rsp
    and rax, 15
    LSASM_RESTORE_XMM
    LSASM_POP r12
    LSASM_POP rbx
    LSASM_RET
LSASM_ENDFUNC lsasm_probe_align2

/* uint64_t lsasm_probe_table(x): table[x & 3], from LSASM_RODATA, reached RIP-relative */
    LSASM_RODATA
    .p2align 4
lsasm_probe_table_data:
    .quad 0x1111, 0x2222, 0x3333, 0x4444
LSASM_FUNC lsasm_probe_table
    LSASM_ARGS 1
    LSASM_END_PROLOGUE
    and edi, 3
    lea rax, [rip + lsasm_probe_table_data]
    mov rax, [rax + rdi * 8]
    LSASM_RET
LSASM_ENDFUNC lsasm_probe_table

#ifndef _WIN32
/* uint64_t lsasm_probe_unwind(x) (Linux): the frame of a kernel with scratch and padding, the callee-saved registers it
   pushed clobbered, then a call to the fixture's lsasm_unwind_check, which unwinds from there through the DWARF CFI: as a
   profiler or a debugger stopping a kernel in its body does. Its answer is the result. (A kernel calls nothing: the probe
   calls out only to be stopped mid-body. rsp is 16-byte aligned for the call: two pushes, the padding, 48 of scratch) */
LSASM_FUNC lsasm_probe_unwind
    LSASM_ARGS 1
    LSASM_PUSH rbx
    LSASM_PUSH r12
    LSASM_ALLOC 40
    LSASM_END_PROLOGUE
    mov qword ptr [rsp], -1
    mov rbx, -1
    mov r12, -1
    call lsasm_unwind_check
    .globl lsasm_probe_unwind_ret
lsasm_probe_unwind_ret:
    LSASM_FREE 40
    LSASM_POP r12
    LSASM_POP rbx
    LSASM_RET
LSASM_ENDFUNC lsasm_probe_unwind
#endif

#ifdef LSASM_WIN64
/* uint64_t lsasm_probe_on_stack(uint64_t (*fn)(uint64_t), uint64_t arg, void* top) (Win64): fn(arg) called on a stack
   that ends at top, with only the 32-byte home area between the return address and top: all a one-argument call owes its
   callee. tests/test_asm_abi.py leaves the page from top up unreadable, so a read of a fifth or sixth argument's slot
   faults. Not a kernel: its own frame, no unwind data */
    .text
    .globl lsasm_probe_on_stack
lsasm_probe_on_stack:
    push rbx
    mov rbx, rsp
    lea rsp, [r8 - 32]
    mov rax, rcx
    mov rcx, rdx
    call rax
    mov rsp, rbx
    pop rbx
    ret
#endif

/* uint64_t lsasm_probe_harness(uint64_t (*fn)(uint64_t), uint64_t arg, uint64_t* result): fn(arg) into *result, called
   with every callee-saved register of the convention set to its own value; returns a bit for each that came back changed
   (bit order: rbx, rbp, r12, r13, r14, r15, rsi, rdi, xmm6-xmm15). Not a kernel: its own frame, no unwind data. */
    .text
    .globl lsasm_probe_harness
lsasm_probe_harness:
#ifdef LSASM_WIN64
    push rbx
    push rbp
    push rsi
    push rdi
    push r12
    push r13
    push r14
    push r15
    sub rsp, 216   /* (32 home, 8 result pointer, 8 spare, 160 xmm6-xmm15, 8 to align the call) */
    .irp i, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15
    movups [rsp + 48 + (\i - 6) * 16], xmm\i
    .endr
    mov [rsp + 32], r8
    mov rax, rcx
    mov rcx, rdx
#else
    push rbx
    push rbp
    push r12
    push r13
    push r14
    push r15
    sub rsp, 24
    mov [rsp], rdx
    mov rax, rdi
    mov rdi, rsi
#endif
    mov rbx, 0x1001
    mov rbp, 0x1002
    mov r12, 0x1003
    mov r13, 0x1004
    mov r14, 0x1005
    mov r15, 0x1006
#ifdef LSASM_WIN64
    mov rsi, 0x1007
    mov rdi, 0x1008
    .irp i, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15
    mov r10, 0x2000 + \i
    movq xmm\i, r10
    punpcklqdq xmm\i, xmm\i
    .endr
#endif
    call rax
    .globl lsasm_probe_harness_ret   /* (where fn returns to: tests/test_asm_abi.py's Linux unwind checks it) */
lsasm_probe_harness_ret:
#ifdef LSASM_WIN64
    mov r8, [rsp + 32]
#else
    mov r8, [rsp]
#endif
    mov [r8], rax
    xor eax, eax
    .macro LSASM_PROBE_CHECK reg, want, bit
    mov r10, \want
    xor r11d, r11d
    cmp \reg, r10
    setne r11b
    shl r11, \bit
    or rax, r11
    .endm
    LSASM_PROBE_CHECK rbx, 0x1001, 0
    LSASM_PROBE_CHECK rbp, 0x1002, 1
    LSASM_PROBE_CHECK r12, 0x1003, 2
    LSASM_PROBE_CHECK r13, 0x1004, 3
    LSASM_PROBE_CHECK r14, 0x1005, 4
    LSASM_PROBE_CHECK r15, 0x1006, 5
#ifdef LSASM_WIN64
    LSASM_PROBE_CHECK rsi, 0x1007, 6
    LSASM_PROBE_CHECK rdi, 0x1008, 7
    .irp i, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15
    movq r9, xmm\i
    movhlps xmm0, xmm\i
    movq rdx, xmm0
    cmp r9, rdx   /* (both halves hold the value) */
    jne 1f
    LSASM_PROBE_CHECK r9, 0x2000 + \i, (\i + 2)
    jmp 2f
1:  bts rax, \i + 2
2:
    .endr
    .irp i, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15
    movups xmm\i, [rsp + 48 + (\i - 6) * 16]
    .endr
    add rsp, 216
    pop r15
    pop r14
    pop r13
    pop r12
    pop rdi
    pop rsi
    pop rbp
    pop rbx
#else
    add rsp, 24
    pop r15
    pop r14
    pop r13
    pop r12
    pop rbp
    pop rbx
#endif
    ret
