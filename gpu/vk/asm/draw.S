/* A draw's state compares (draw.h; tests/test_asm_draw.py): what gpu/vk/vk_draw.cpp checks against the draw before at
   every draw (dyn_same, vertex_set_same, vertex_changed_range, pipe_same). Each answers what the C loop it replaced
   answered, a vector at a time: the inputs are a few hundred bytes at most. */
#include "../../asm/lsasm.h"

/* ---- lsasm_same_bytes(a: rdi, b: rsi, n: rdx): eax 1 when the n bytes are the same. Two vectors a step, then one; the
   last vector overlaps the one before it (a byte compared twice is the same answer), so no byte past n is read ---- */
LSASM_FUNC lsasm_same_bytes
    LSASM_ARGS 3
    LSASM_END_PROLOGUE
    xor eax, eax
#if defined(__AVX2__)
    cmp rdx, 32
    jb .Lsb_16
    lea rcx, [rdx - 32]   /* (the last vector's offset) */
    xor r8d, r8d
.Lsb_two:
    lea r9, [r8 + 32]
    cmp r9, rcx
    ja .Lsb_loop
    vmovdqu ymm0, [rdi + r8]
    vpxor ymm0, ymm0, [rsi + r8]
    vmovdqu ymm1, [rdi + r8 + 32]
    vpxor ymm1, ymm1, [rsi + r8 + 32]
    vpor ymm0, ymm0, ymm1
    vptest ymm0, ymm0
    jnz .Lsb_out
    add r8, 64
    jmp .Lsb_two
.Lsb_loop:
    cmp r8, rcx
    jae .Lsb_last
    vmovdqu ymm0, [rdi + r8]
    vpxor ymm0, ymm0, [rsi + r8]
    vptest ymm0, ymm0
    jnz .Lsb_out
    add r8, 32
    jmp .Lsb_loop
.Lsb_last:
    vmovdqu ymm0, [rdi + rcx]
    vpxor ymm0, ymm0, [rsi + rcx]
    vptest ymm0, ymm0
    setz al
    jmp .Lsb_out
.Lsb_16:
    cmp rdx, 16
    jb .Lsb_8
    vmovdqu xmm0, [rdi]
    vpxor xmm0, xmm0, [rsi]
    vmovdqu xmm1, [rdi + rdx - 16]
    vpxor xmm1, xmm1, [rsi + rdx - 16]
    vpor xmm0, xmm0, xmm1
    vptest xmm0, xmm0
    setz al
    jmp .Lsb_out
#else
    cmp rdx, 16
    jb .Lsb_8
    lea rcx, [rdx - 16]
    xor r8d, r8d
.Lsb_two:
    lea r9, [r8 + 16]
    cmp r9, rcx
    ja .Lsb_loop
    movdqu xmm0, [rdi + r8]
    movdqu xmm1, [rsi + r8]
    pcmpeqb xmm0, xmm1
    movdqu xmm1, [rdi + r8 + 16]
    movdqu xmm2, [rsi + r8 + 16]
    pcmpeqb xmm1, xmm2
    pand xmm0, xmm1
    pmovmskb r9d, xmm0
    cmp r9d, 0xFFFF
    jne .Lsb_out
    add r8, 32
    jmp .Lsb_two
.Lsb_loop:
    cmp r8, rcx
    jae .Lsb_last
    movdqu xmm0, [rdi + r8]
    movdqu xmm1, [rsi + r8]
    pcmpeqb xmm0, xmm1
    pmovmskb r9d, xmm0
    cmp r9d, 0xFFFF
    jne .Lsb_out
    add r8, 16
    jmp .Lsb_loop
.Lsb_last:
    movdqu xmm0, [rdi + rcx]
    movdqu xmm1, [rsi + rcx]
    pcmpeqb xmm0, xmm1
    pmovmskb r9d, xmm0
    cmp r9d, 0xFFFF
    sete al
    jmp .Lsb_out
#endif
.Lsb_8:   /* (under 16: the first and the last 8, 4 or 1 bytes, overlapping) */
    cmp rdx, 8
    jb .Lsb_4
    mov r8, [rdi]
    xor r8, [rsi]
    mov r9, [rdi + rdx - 8]
    xor r9, [rsi + rdx - 8]
    or r8, r9
    setz al
    jmp .Lsb_out
.Lsb_4:
    cmp rdx, 4
    jb .Lsb_1
    mov r8d, [rdi]
    xor r8d, [rsi]
    mov r9d, [rdi + rdx - 4]
    xor r9d, [rsi + rdx - 4]
    or r8d, r9d
    setz al
    jmp .Lsb_out
.Lsb_1:   /* (0 to 3: the first, the middle and the last) */
    test rdx, rdx
    jz .Lsb_yes
    movzx r8d, byte ptr [rdi]
    cmp r8b, [rsi]
    jne .Lsb_out
    movzx r8d, byte ptr [rdi + rdx - 1]
    cmp r8b, [rsi + rdx - 1]
    jne .Lsb_out
    mov rcx, rdx
    shr rcx, 1
    movzx r8d, byte ptr [rdi + rcx]
    cmp r8b, [rsi + rcx]
    jne .Lsb_out
.Lsb_yes:
    mov eax, 1
.Lsb_out:
    LSASM_RET
LSASM_ENDFUNC lsasm_same_bytes

/* ---- lsasm_same_f32(a: rdi, b: rsi, n: rdx): eax 1 when every a[i] == b[i] as floats (C's ==: -0 and 0 the same, a NaN
   the same as nothing). The compare is "not equal, or unordered", C's != ---- */
LSASM_FUNC lsasm_same_f32
    LSASM_ARGS 3
    LSASM_END_PROLOGUE
    xor eax, eax
#if defined(__AVX2__)
    cmp rdx, 8
    jb .Lsf_4
    lea rcx, [rdx - 8]
    xor r8d, r8d
.Lsf_loop:
    cmp r8, rcx
    jae .Lsf_last
    vmovups ymm0, [rdi + r8 * 4]
    vcmpneqps ymm0, ymm0, [rsi + r8 * 4]
    vmovmskps r9d, ymm0
    test r9d, r9d
    jnz .Lsf_out
    add r8, 8
    jmp .Lsf_loop
.Lsf_last:
    vmovups ymm0, [rdi + rcx * 4]
    vcmpneqps ymm0, ymm0, [rsi + rcx * 4]
    vmovmskps r9d, ymm0
    test r9d, r9d
    setz al
    jmp .Lsf_out
.Lsf_4:
    cmp rdx, 4
    jb .Lsf_1
    vmovups xmm0, [rdi]
    vcmpneqps xmm0, xmm0, [rsi]
    vmovups xmm1, [rdi + rdx * 4 - 16]
    vcmpneqps xmm1, xmm1, [rsi + rdx * 4 - 16]
    vorps xmm0, xmm0, xmm1
    vmovmskps r9d, xmm0
    test r9d, r9d
    setz al
    jmp .Lsf_out
#else
    cmp rdx, 4
    jb .Lsf_1
    lea rcx, [rdx - 4]
    xor r8d, r8d
.Lsf_loop:
    cmp r8, rcx
    jae .Lsf_last
    movups xmm0, [rdi + r8 * 4]
    movups xmm1, [rsi + r8 * 4]
    cmpneqps xmm0, xmm1
    movmskps r9d, xmm0
    test r9d, r9d
    jnz .Lsf_out
    add r8, 4
    jmp .Lsf_loop
.Lsf_last:
    movups xmm0, [rdi + rcx * 4]
    movups xmm1, [rsi + rcx * 4]
    cmpneqps xmm0, xmm1
    movmskps r9d, xmm0
    test r9d, r9d
    setz al
    jmp .Lsf_out
#endif
.Lsf_1:   /* (under 4: one at a time) */
    xor r8d, r8d
.Lsf_one:
    cmp r8, rdx
    jae .Lsf_yes
    movss xmm0, [rdi + r8 * 4]
    ucomiss xmm0, [rsi + r8 * 4]
    jp .Lsf_out
    jne .Lsf_out
    inc r8
    jmp .Lsf_one
.Lsf_yes:
    mov eax, 1
.Lsf_out:
    LSASM_RET
LSASM_ENDFUNC lsasm_same_f32

/* ---- lsasm_diff_mask64x4(a: rdi, b: rsi, n: rdx): rax, bit i set where a[k][i] != b[k][i] for any of the four arrays k
   (n at most 64). The arrays in r8-r11 (a) and rsi, rbx, rbp, r12 (b); rcx i (the shift count), rdi i + a vector ---- */
LSASM_FUNC lsasm_diff_mask64x4
    LSASM_ARGS 3
    LSASM_PUSH rbx
    LSASM_PUSH rbp
    LSASM_PUSH r12
    LSASM_PUSH r13
    LSASM_END_PROLOGUE
    mov r8, [rdi]
    mov r9, [rdi + 8]
    mov r10, [rdi + 16]
    mov r11, [rdi + 24]
    mov rbx, [rsi + 8]
    mov rbp, [rsi + 16]
    mov r12, [rsi + 24]
    mov rsi, [rsi]
    xor eax, eax
    xor ecx, ecx   /* (i, the shift count) */
#if defined(__AVX2__)
.Ldm_loop:
    lea rdi, [rcx + 4]
    cmp rdi, rdx
    ja .Ldm_tail
    vmovdqu ymm0, [r8 + rcx * 8]
    vpcmpeqq ymm0, ymm0, [rsi + rcx * 8]
    vmovdqu ymm1, [r9 + rcx * 8]
    vpcmpeqq ymm1, ymm1, [rbx + rcx * 8]
    vmovdqu ymm2, [r10 + rcx * 8]
    vpcmpeqq ymm2, ymm2, [rbp + rcx * 8]
    vmovdqu ymm3, [r11 + rcx * 8]
    vpcmpeqq ymm3, ymm3, [r12 + rcx * 8]
    vpand ymm0, ymm0, ymm1
    vpand ymm2, ymm2, ymm3
    vpand ymm0, ymm0, ymm2
    vmovmskpd r13d, ymm0
    xor r13d, 0xF   /* (the lanes that differ) */
    shl r13, cl
    or rax, r13
    mov rcx, rdi
    jmp .Ldm_loop
#else
.Ldm_loop:   /* (two lanes a vector: a 64-bit lane is equal when both its halves are) */
    lea rdi, [rcx + 2]
    cmp rdi, rdx
    ja .Ldm_tail
    movdqu xmm0, [r8 + rcx * 8]
    movdqu xmm4, [rsi + rcx * 8]
    pcmpeqd xmm0, xmm4
    movdqu xmm1, [r9 + rcx * 8]
    movdqu xmm4, [rbx + rcx * 8]
    pcmpeqd xmm1, xmm4
    movdqu xmm2, [r10 + rcx * 8]
    movdqu xmm4, [rbp + rcx * 8]
    pcmpeqd xmm2, xmm4
    movdqu xmm3, [r11 + rcx * 8]
    movdqu xmm4, [r12 + rcx * 8]
    pcmpeqd xmm3, xmm4
    pand xmm0, xmm1
    pand xmm2, xmm3
    pand xmm0, xmm2
    pshufd xmm1, xmm0, 0xB1
    pand xmm0, xmm1
    movmskpd r13d, xmm0
    xor r13d, 3
    shl r13, cl
    or rax, r13
    mov rcx, rdi
    jmp .Ldm_loop
#endif
.Ldm_tail:   /* (the lanes after the last whole vector, one at a time) */
    cmp rcx, rdx
    jae .Ldm_out
    mov rdi, [r8 + rcx * 8]
    cmp rdi, [rsi + rcx * 8]
    jne .Ldm_bit
    mov rdi, [r9 + rcx * 8]
    cmp rdi, [rbx + rcx * 8]
    jne .Ldm_bit
    mov rdi, [r10 + rcx * 8]
    cmp rdi, [rbp + rcx * 8]
    jne .Ldm_bit
    mov rdi, [r11 + rcx * 8]
    cmp rdi, [r12 + rcx * 8]
    je .Ldm_next
.Ldm_bit:
    bts rax, rcx
.Ldm_next:
    inc rcx
    jmp .Ldm_tail
.Ldm_out:
    LSASM_POP r13
    LSASM_POP r12
    LSASM_POP rbp
    LSASM_POP rbx
    LSASM_RET
LSASM_ENDFUNC lsasm_diff_mask64x4

/* ---- lsasm_vertex_set_same(addr: rdi, size: rsi, stride: rdx, caddr: rcx, csize: r8, cstride: r9): eax 1 when the 16
   vertex streams are the set kept (vk_draw.cpp vertex_set_same, its stamp and on left to the caller). A stream is used
   when its address is not 0 and it is not the 16th (the zero stream's): a used one has the kept address, size (its 0 as
   1) and stride; one not used has address and stride 0 kept. As lanes, the 16th's address taken as 0 (lsasm_vss_keep):
   caddr == addr, cstride == (stride & used), csize == (size ? size : 1) or not used. xmm4/ymm4 gathers the lanes'
   answers, xmm5/ymm5 is 0 ---- */
LSASM_FUNC lsasm_vertex_set_same
    LSASM_ARGS 6
    LSASM_END_PROLOGUE
#if defined(__AVX2__)
    vpxor xmm5, xmm5, xmm5
    vpcmpeqq ymm4, ymm4, ymm4
    .irp g, 0, 1, 2, 3
    vmovdqu ymm0, [rdi + \g * 32]
    .if \g == 3
    vpand ymm0, ymm0, [rip + lsasm_vss_keep]
    .endif
    vpcmpeqq ymm1, ymm0, [rcx + \g * 32]
    vpand ymm4, ymm4, ymm1
    vpcmpeqq ymm1, ymm0, ymm5           /* (not used) */
    vmovdqu ymm0, [rsi + \g * 32]
    vpcmpeqq ymm2, ymm0, ymm5
    vpsrlq ymm2, ymm2, 63
    vpor ymm0, ymm0, ymm2               /* (size ? size : 1) */
    vpcmpeqq ymm0, ymm0, [r8 + \g * 32]
    vpor ymm0, ymm0, ymm1
    vpand ymm4, ymm4, ymm0
    vpmovzxdq ymm0, [rdx + \g * 16]
    vpandn ymm0, ymm1, ymm0
    vpmovzxdq ymm2, [r9 + \g * 16]
    vpcmpeqq ymm0, ymm0, ymm2
    vpand ymm4, ymm4, ymm0
    .endr
    vmovmskpd eax, ymm4
    cmp eax, 0xF
#else
    /* (two lanes a vector. The answers are kept by 32-bit halves and all of them must hold: a 64-bit compare is both its
       halves', so only "not used" and "size 0", which mask other lanes, are made whole 64-bit answers) */
    pxor xmm5, xmm5
    pcmpeqd xmm4, xmm4
    .irp g, 0, 1, 2, 3, 4, 5, 6, 7
    movdqu xmm0, [rdi + \g * 16]
    .if \g == 7
    pand xmm0, [rip + lsasm_vss_keep + 16]
    .endif
    movdqu xmm1, [rcx + \g * 16]
    pcmpeqd xmm1, xmm0
    pand xmm4, xmm1
    pcmpeqd xmm0, xmm5
    pshufd xmm1, xmm0, 0xB1
    pand xmm1, xmm0                     /* (not used) */
    movdqu xmm0, [rsi + \g * 16]
    movdqa xmm2, xmm0
    pcmpeqd xmm2, xmm5
    pshufd xmm3, xmm2, 0xB1
    pand xmm2, xmm3
    psrlq xmm2, 63
    por xmm0, xmm2                      /* (size ? size : 1) */
    movdqu xmm2, [r8 + \g * 16]
    pcmpeqd xmm0, xmm2
    por xmm0, xmm1
    pand xmm4, xmm0
    movq xmm0, qword ptr [rdx + \g * 8]
    punpckldq xmm0, xmm5
    pandn xmm1, xmm0                    /* (stride & used) */
    movq xmm0, qword ptr [r9 + \g * 8]
    punpckldq xmm0, xmm5
    pcmpeqd xmm0, xmm1
    pand xmm4, xmm0
    .endr
    movmskps eax, xmm4
    cmp eax, 0xF
#endif
    sete al
    movzx eax, al
    LSASM_RET
LSASM_ENDFUNC lsasm_vertex_set_same

    LSASM_RODATA
    .p2align 5
lsasm_vss_keep:   /* (lsasm_vertex_set_same: the last vector's lanes but the 16th stream's, AVX2's four, SSE2's last two) */
    .quad -1, -1, -1, 0
