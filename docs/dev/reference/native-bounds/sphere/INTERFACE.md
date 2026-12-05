# The sphere merge kernel: the C interface

The candidate is ONE file, `bounds_sphere.c`, implementing the one function of `bounds_kernels.h` (this folder):

```c
int bounds_sphere_800a8000(BoundsSphere *s);
```

Plain C (gnu11). It is built with `-std=gnu11 -O2 -ffp-contract=off -fno-strict-aliasing -Wall -Wextra -Werror`
(Longshot's own test flags: a warning is a build failure) three times for x86-64, `-march=x86-64-v3` (AVX2, FMA3),
`-march=x86-64-v2` (SSE4.2) and `-march=x86-64` (SSE2 only), and must be exact in all three; it is also compiled (not
run) for AArch64 with the same flags, so x86 intrinsics must sit behind the compiler's feature macros (`__SSE2__`,
`__SSE4_1__`, `__AVX__`, ...) with a portable path beside them. No other source files, no build files. It may include
`bounds_kernels.h` and the standard C headers. No `-ffast-math`-style shortcuts, no `long double`, no fused
multiply-add (the flags above keep the compiler from fusing; do not call `fma` yourself).

## The call

`BoundsSphere` carries the routine's arguments by meaning (SPEC.md section 1) and the call's float context:

| Field | In / out | Meaning |
|---|---|---|
| `mem` | in | the host address of guest address 0: guest address `g` is at `mem + g` |
| `out` | in | guest address of the result (32 bytes) |
| `a` | in | guest address of sphere A (32 bytes) |
| `b` | in | guest address of sphere B (32 bytes) |
| `fz` | in | 1 when flush-to-zero is on for this call, else 0 |
| `why` | out | `BOUNDS_OK` when done, else the reason of the decline |
| `path` | out | when done: 1 = one sphere inside the other, the larger copied (SPEC.md 2.2); 2 = the merged sphere (2.3) |

The caller has checked that the 32 bytes at each of `out`, `a`, `b` are mapped, readable and writable, and calls the
kernel only when the float control is round to nearest, default-NaN off, no traps (flush-to-zero either way, given in
`fz`) and the Inexact status bit is already set. The three addresses may be equal or overlap in any way (SPEC.md 1).

**The host float environment.** The kernel is entered with the x86 MXCSR at round to nearest, flush-to-zero and
denormals-are-zero off, all exceptions masked (status flags: anything). If it changes MXCSR it must put it back before
returning. It reports no float status: an answered call leaves the guest's status as it was (SPEC.md 3).

## The result

Return **1** when the call is done: guest memory at `out` written exactly as SPEC.md 2.2 or 2.3 says (bytes and the
order of the copy's two steps), `why = BOUNDS_OK`, `path` set. Nothing else is written.

Return **0** when the call is declined: nothing written anywhere, `why` = one of

| Reason | When |
|---|---|
| `BOUNDS_CLASS` | some float operation on the way taken is outside SPEC.md section 3's class |
| `BOUNDS_PATH` | (optional) the square root of a NaN or a negative number, where the routine calls the C library (SPEC.md 2.3 step 1). Such a call is outside the class anyway; `BOUNDS_CLASS` is fine too |

The caller then runs the game's own routine on the unchanged memory. Declines cost speed, not correctness: a kernel that
declines ordinary spheres does not do its job (HARNESS.md gives the share the reference answers).

There is no exit register state: the routine returns no value and leaves nothing else a caller can see, so the kernel
reports nothing but memory.

Threads: the game runs this on several threads; the kernel must be reentrant (no writable globals shared between calls).
