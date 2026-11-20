/* FNV-1a 64 over byte buffers, for both modules (gpu/asm/fnv.h): a byte or a word at a time. Bit for bit the C it replaced:
   the hashes key files on disk (the state lists, the program cache's stamp). tests/test_asm_fnv.py */
#include "lsasm.h"

/* lsasm_fnv1a64(p, n, h): h = (h ^ byte) * 0x100000001b3 for each byte. One body for every level: each byte waits on the
   multiply before it (xor 1 + imul 3 cycles a byte), so no vector form exists. xor al takes the byte from memory: only
   h's low byte changes */
LSASM_FUNC lsasm_fnv1a64
    LSASM_ARGS 3
    LSASM_END_PROLOGUE
    mov rax, rdx
    movabs r8, 0x100000001b3
    sub rsi, 8
    jb .Lfnv_left
.Lfnv_8:
    .irp k, 0, 1, 2, 3, 4, 5, 6, 7
    xor al, byte ptr [rdi + \k]
    imul rax, r8
    .endr
    add rdi, 8
    sub rsi, 8
    jae .Lfnv_8
.Lfnv_left:
    add rsi, 8
    jz .Lfnv_done
.Lfnv_1:
    xor al, byte ptr [rdi]
    imul rax, r8
    inc rdi
    dec rsi
    jnz .Lfnv_1
.Lfnv_done:
    LSASM_RET
LSASM_ENDFUNC lsasm_fnv1a64

/* lsasm_fnv1a64_words(p, n, h): the same over 8-byte little-endian words while 8 bytes remain, then over the bytes left
   (drawn_writeback.h's hash). Serial as above, a word a step */
LSASM_FUNC lsasm_fnv1a64_words
    LSASM_ARGS 3
    LSASM_END_PROLOGUE
    mov rax, rdx
    movabs r8, 0x100000001b3
    sub rsi, 32
    jb .Lfnw_left
.Lfnw_32:
    .irp k, 0, 8, 16, 24
    xor rax, qword ptr [rdi + \k]
    imul rax, r8
    .endr
    add rdi, 32
    sub rsi, 32
    jae .Lfnw_32
.Lfnw_left:
    add rsi, 32
    cmp rsi, 8
    jb .Lfnw_bytes
.Lfnw_8:
    xor rax, qword ptr [rdi]
    imul rax, r8
    add rdi, 8
    sub rsi, 8
    cmp rsi, 8
    jae .Lfnw_8
.Lfnw_bytes:
    test rsi, rsi
    jz .Lfnw_done
.Lfnw_1:
    xor al, byte ptr [rdi]
    imul rax, r8
    inc rdi
    dec rsi
    jnz .Lfnw_1
.Lfnw_done:
    LSASM_RET
LSASM_ENDFUNC lsasm_fnv1a64_words
