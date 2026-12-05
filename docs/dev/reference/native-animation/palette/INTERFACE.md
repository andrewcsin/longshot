# Palette kernel: the C interface

The candidate is ONE C file, `anim_palette.c`, implementing `anim_skin_palette` of `anim_palette.h` (this folder)
exactly as declared, in its own structure and names (everything else in it `static`). Plain C (`-std=gnu11`), x86-64,
SSE / AVX intrinsics allowed (`<immintrin.h>`), no C++, no other files.

## Builds it must pass

`check.py` compiles the file on its own with

    clang -std=gnu11 -O2 -ffp-contract=off -Wall -Wextra -Werror -march=<m> -c anim_palette.c

for `-march=x86-64-v3` (the build that counts: SSE4.1 and FMA), `-march=x86-64-v3 -ffp-contract=fast`,
`-march=x86-64-v2` and `-march=x86-64`. Every build must compile without a warning, and:

- the two x86-64-v3 builds must give the same bits. `-ffp-contract=fast` lets the compiler fuse a product written in C
  into the sum that uses it, even under `#pragma clang fp contract(off)`; the first product of each row is rounded
  apart from the fused steps, and must stay apart in that build too;
- the x86-64-v2 and x86-64 builds (no FMA) must decline every call (SPEC.md 1.3); unused parameters and unused static
  functions are errors under `-Werror` in those builds too.

Not built with `-ffast-math` (it may `#error` if `__FAST_MATH__` is defined).

## `int anim_skin_palette(AnimMem mem, uint64_t obj, uint64_t out, uint8_t *scratch, size_t room, uint32_t *bytes)`

- `mem(a, n)`: the host pointer to guest bytes `[a, a + n)`, or NULL when they are not all readable. It is the only way
  to read guest memory. Ask exactly for the ranges SPEC.md section 3 lists (asking reads nothing; the host pointer of a
  range asked once may be used for any part of it). Guest memory is never written by the kernel.
- `obj`: the model object's guest address. `out`: the palette buffer's guest address (only compared with the ranges
  read, never asked for or written by the kernel).
- `scratch`, `room`: a host buffer of `room` bytes (the caller gives 1024 x 48) for the matrices.
- `n` is the full 32-bit sum of the two unsigned 16-bit counts. Decline when `48 n > room`.
- Return 1 and `*bytes = 48 n` with entry `i` at `scratch + 48 i` (SPEC.md 5): the caller copies `*bytes` bytes to
  `out`. Return 0: declined; the caller copies nothing and runs the game's loops (`*bytes` and `scratch` may hold
  anything then).
- The caller calls only when the game's float mode is plain (no control bit but flush to zero) and its status flag
  "inexact" is already set. The kernel neither reads nor reports float status. The host float environment is the
  default (round to nearest, no FTZ / DAZ); leave MXCSR as found.
- No value is handed back (SPEC.md 6): the caller restores the one register the routine reads after the loops.
