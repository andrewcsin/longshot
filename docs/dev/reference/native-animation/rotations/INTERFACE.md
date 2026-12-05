# Rotation kernels: the C interface

The candidate is ONE C file, `anim_rotations.c`, implementing the three functions of `anim_rotations.h` (this folder)
exactly as declared, in its own structure and names (everything else in it `static`). Plain C (`-std=gnu11`), x86-64,
SSE / AVX intrinsics allowed (`<immintrin.h>`), no C++, no other files, no libm calls needed (none of the arithmetic is
a library function).

## Builds it must pass

`check.py` compiles the file on its own with

    clang -std=gnu11 -O2 -ffp-contract=off -Wall -Wextra -Werror -march=<m> -c anim_rotations.c

for `-march=x86-64-v3` (the build that counts: SSE4.1 and FMA), `-march=x86-64-v3 -ffp-contract=fast`,
`-march=x86-64-v2` and `-march=x86-64`. Every build must compile without a warning, and:

- the two x86-64-v3 builds must give the same bits. Note: `-ffp-contract=fast` lets the compiler fuse a product written
  in C into the sum that uses it, even under `#pragma clang fp contract(off)`. Products that the spec rounds apart from
  their sum must stay apart in that build too;
- each entry point returns 0 and writes nothing on every call unless both `__SSE4_1__` and `__FMA__` are defined.
  This applies to the x86-64-v2 and x86-64 builds. Unused parameters and unused static functions are errors under `-Werror`.

The file must not be built with `-ffast-math` (it may `#error` if `__FAST_MATH__` is defined).

## Common contract

- The caller has checked that every byte the routine may read or write is mapped: `res` 48 bytes, `rec` 0x48 bytes
  (of an 80-byte record), `sincos` 4096 bytes, `out` 48 bytes, `sin_coef` and `cos_coef` 20 bytes each. Any of them may
  be unaligned.
- The caller calls only when the game's float mode is plain (no control bit but flush to zero) and its status flag
  "inexact" is already set. The kernel neither reads nor reports float status: under SPEC.md's acceptance rule a done
  call raises nothing new in the game.
- The host's float environment is the default (round to nearest, no FTZ / DAZ). The kernel must leave MXCSR as it found
  it (it has no reason to change it).
- Return 1: the call is done, and the bytes SPEC.md section 5 names are written with the game's values. Return 0: the
  call is declined, and NOTHING was written (the caller then runs the game's routine).

## `int anim_blend_euler(const uint8_t *res, uint8_t *rec, const uint8_t *sincos, float w)`

SPEC.md section 2. `res`, `rec` and `sincos` do not overlap one another (the caller guarantees it); `rec` is read and
written (its first 0x48 bytes).

## `int anim_blend_quat(const uint8_t *res, uint8_t *rec, const uint8_t *sincos, float w)`

SPEC.md section 3: the angle form when `(res[2] & 0x30) == 0` (then identical to `anim_blend_euler` in every respect,
declines included), else the quaternion form, which does not read `sincos`. Same contract.

## `int anim_rot_rows(const uint8_t *res, uint8_t *out, const uint8_t *sin_coef, const uint8_t *cos_coef)`

SPEC.md section 4. The four ranges may overlap in any combination. Use the entry values of all required inputs before
writing `out`. The angle path reads five floats from each coefficient range. The quaternion path reads neither. The game's routine returns 1; the caller sets that itself when the kernel returns 1.
