/* A mirror sync's walk over the page write generations (gpu/vk/asm/mirror.h): the next page gpu/vk/vk_memory.cpp's
   mirror_sync copies, the decisions on it left to the C++. The page as the C walk found it (tests/test_asm_mirror.py) */
#include "../../asm/lsasm.h"

#if defined(__AVX2__)
#define W 4   /* (64-bit generations a vector) */
#else
#define W 2
#endif

/* Unaligned loads: a pool's walk starts at any page. Bias both operands' sign bit before the signed compare.
   SSE2 has no qword compare: the high dword decides unless equal, then the low dword decides. Only the
   high dword's sign is read by movmskpd. */
#if !defined(__AVX2__)
.macro ABOVE_XMM dest, base, at, off
    movdqu \dest, [\base + \at * 8 + \off]
    pxor \dest, xmm4
#if defined(__SSE4_2__)
    pcmpgtq \dest, xmm5
#else
    movdqa xmm1, \dest
    pcmpeqd xmm1, xmm5
    pcmpgtd \dest, xmm5
    movdqa xmm2, \dest
    psllq xmm2, 32
    pand xmm2, xmm1
    por \dest, xmm2
#endif
.endm
#endif

.macro ABOVE1 base, at, off
#if defined(__AVX2__)
    vpxor ymm0, ymm4, [\base + \at * 8 + \off]
    vpcmpgtq ymm0, ymm0, ymm5
    vmovmskpd ebx, ymm0
#else
    ABOVE_XMM xmm0, \base, \at, \off
    movmskpd ebx, xmm0
#endif
.endm

/* ebx nonzero: one of the 4 * W generations from [base + at * 8] is above synced */
.macro ABOVE4 base, at
#if defined(__AVX2__)
    vpxor ymm0, ymm4, [\base + \at * 8]
    vpxor ymm1, ymm4, [\base + \at * 8 + 32]
    vpxor ymm2, ymm4, [\base + \at * 8 + 64]
    vpxor ymm3, ymm4, [\base + \at * 8 + 96]
    vpcmpgtq ymm0, ymm0, ymm5
    vpcmpgtq ymm1, ymm1, ymm5
    vpcmpgtq ymm2, ymm2, ymm5
    vpcmpgtq ymm3, ymm3, ymm5
    vpor ymm0, ymm0, ymm1
    vpor ymm2, ymm2, ymm3
    vpor ymm0, ymm0, ymm2
    vmovmskpd ebx, ymm0
#else
    ABOVE_XMM xmm3, \base, \at, 0
    ABOVE_XMM xmm0, \base, \at, 16
    por xmm3, xmm0
    ABOVE_XMM xmm0, \base, \at, 32
    por xmm3, xmm0
    ABOVE_XMM xmm0, \base, \at, 48
    por xmm3, xmm0
    movmskpd ebx, xmm3
#endif
.endm

/* The first i in [at, lim) with the 64-bit base[i] above synced (r9): at = i, on to found. None: at = lim (at >= lim
   left as it was), on past the macro. Reads base[at, lim) only: 4 vectors a step, then one, then one generation (rbx) */
.macro FIND base, at, lim, found
.L4\@:
    lea rbx, [\at + 4 * W]
    cmp rbx, \lim
    ja .L1\@
    ABOVE4 \base, \at
    test ebx, ebx
    jnz .L1\@   /* (which vector: one at a time below, the first of them found) */
    add \at, 4 * W
    jmp .L4\@
.L1\@:
    lea rbx, [\at + W]
    cmp rbx, \lim
    ja .Ls\@
    ABOVE1 \base, \at, 0
    test ebx, ebx
    jnz .Lbit\@
    add \at, W
    jmp .L1\@
.Lbit\@:
    bsf ebx, ebx
    add \at, rbx
    jmp \found
.Ls\@:
    cmp \at, \lim
    jae .Lnone\@
    cmp qword ptr [\base + \at * 8], r9
    ja \found
    inc \at
    jmp .Ls\@
.Lnone\@:
.endm

/* uint64_t lsasm_mirror_next(region_gen, region_full, chunks, page, end, synced): rdi, rsi, rdx, rcx, r8, r9. The
   region_gens first, W at a time, for the next region written after synced; in it, its region_full (above synced: every
   page is, the first one returned) and then its chunk's page entries (none: every page is region_full's, so none is) */
LSASM_FUNC lsasm_mirror_next
    LSASM_ARGS 6
    LSASM_PUSH rbx
    LSASM_END_PROLOGUE
    mov rax, r8
    cmp rcx, r8
    jae .Lm_done
#if defined(__AVX2__) || defined(__SSE4_2__)
    mov rax, 0x8000000000000000
#else
    mov rax, 0x8000000080000000
#endif
    mov r10, r9
    xor r10, rax
#if defined(__AVX2__)
    vmovq xmm4, rax
    vmovq xmm5, r10
    vpbroadcastq ymm4, xmm4
    vpbroadcastq ymm5, xmm5
#else
    movq xmm4, rax
    movq xmm5, r10
    punpcklqdq xmm4, xmm4
    punpcklqdq xmm5, xmm5
#endif
    mov r11, rcx
    shr r11, 9   /* (r11: the region; rcx: the page, in it or at its start) */
.Lm_region:
    lea r10, [r8 + 511]
    shr r10, 9   /* (the regions up to end's) */
    FIND rdi, r11, r10, .Lm_written
    mov rax, r8
    jmp .Lm_done
.Lm_written:
    mov rax, r11
    shl rax, 9
    cmp rcx, rax
    cmovb rcx, rax   /* (the region's first page, or the walk's when it starts in the region) */
    mov rax, rcx
    cmp qword ptr [rsi + r11 * 8], r9
    ja .Lm_done
    mov rax, rcx
    shr rax, 16
    mov rax, [rdx + rax * 8]
    inc r11
    test rax, rax
    jz .Lm_no_chunk
    mov r10, r11
    shl r10, 9
    cmp r10, r8
    cmova r10, r8   /* (r10: the region's end, or end) */
    mov rbx, rcx
    and rbx, -65536
    shl rbx, 3
    sub rax, rbx   /* (the chunk indexed by the page itself: a region is inside one chunk) */
    FIND rax, rcx, r10, .Lm_page
    mov rax, r8
    cmp rcx, r8
    jae .Lm_done
    jmp .Lm_region
.Lm_no_chunk:
    mov rcx, r11
    shl rcx, 9
    jmp .Lm_region
.Lm_page:
    mov rax, rcx
.Lm_done:
    LSASM_POP rbx
    LSASM_RET
LSASM_ENDFUNC lsasm_mirror_next
