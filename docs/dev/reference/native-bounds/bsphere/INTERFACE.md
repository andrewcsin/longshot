# A model's bounding sphere: the C interface

The candidate is ONE file, `bounds_bsphere.c`, implementing the one function of `bounds_bsphere.h` (this folder):

```c
int bounds_bsphere_800a8400(BoundsBsphere *s);
```

Plain C (gnu11). It is built with `-std=gnu11 -O2 -ffp-contract=off -fno-strict-aliasing -Wall -Wextra -Werror`
(Longshot's own test flags: a warning is a build failure) three times for x86-64, `-march=x86-64-v3` (AVX2, FMA3),
`-march=x86-64-v2` (SSE4.2) and `-march=x86-64` (SSE2 only), and must be exact in all three; it is also compiled (not
run) for AArch64 with the same flags, so x86 intrinsics must sit behind the compiler's feature macros (`__SSE2__`,
`__SSE4_1__`, `__AVX2__`, `__FMA__`, ...) with a portable path beside them. No other source files, no build files. It
may include `bounds_bsphere.h` and the standard C headers. No `-ffast-math`-style shortcuts, no `long double`, and no
fused multiply-add except where SPEC.md says *fused* (the flags above keep the compiler from fusing on its own; where
the build has FMA3 the intrinsic or `__builtin_fmaf` gives the fused operation; elsewhere compute the same
once-rounded value yourself, SPEC.md section 0).

## The call

`BoundsBsphere` carries the routine's arguments by meaning (SPEC.md section 1) and the call's float context:

| Field | In / out | Meaning |
|---|---|---|
| `mem` | in | the host address of guest address 0: guest address `g` is at `mem + g` |
| `bounds` | in | guest address of the bounds object |
| `owner` | in | guest address of the palette owner |
| `stack` | in | the guest stack pointer at the call (the leftover bytes are 28 to 17 bytes below it; the working area is the 144 bytes below it) |
| `fz` | in | 1 when flush-to-zero is on for this call, else 0 |
| `why` | out | `BSPHERE_OK` when done, else the reason of the decline |
| `spheres` | out | when done: how many spheres were folded in (`n` of SPEC.md section 2; 0 when there is no record) |
| `merged` | out | when done: how many later spheres took the merged sphere (SPEC.md 3.5) |
| `replaced` | out | when done: how many later spheres replaced the record whole (SPEC.md 3.4, second case) |

The caller has checked nothing but the float mode: it calls the kernel only when the float control is round to nearest,
default-NaN off, no traps (flush-to-zero either way, given in `fz`) and the Inexact status bit is already set. Every
guest address the call uses (the two arguments, the stack pointer and every address read from guest memory) is the
kernel's to check, by SPEC.md section 5's range rule alone: exact (non-wrapping) arithmetic, every byte below
`BSPHERE_WINDOW` (2^39, exclusive). The kernel must decline before it touches a byte of a range that is not valid. Of
the valid ranges, the kernel reads only the bytes SPEC.md section 5 allows (every byte of them is mapped); nothing else
in guest memory is promised to be mapped.

The caller also guarantees: `*s` is a live, writable host object outside guest memory (writing `why` and the counts
never changes a guest byte); `mem` maps the whole window as above; and no other thread writes the guest bytes the call
uses while the call runs.

**The host float environment.** The kernel is entered with the x86 MXCSR at round to nearest, flush-to-zero and
denormals-are-zero off, all exceptions masked; its status flags may hold anything. On every return, done or declined,
MXCSR's control bits (rounding, flush-to-zero, denormals-are-zero, the exception masks) must be as they were at entry;
if the kernel changes them it puts them back. MXCSR's status flags are not part of the result: the host's own
arithmetic, the kernel's included, may leave them raised (the guest's float status is kept apart from them). The check
fails a call that changes the control bits. The kernel reports no guest float status: an answered call leaves the
guest's status as it was (SPEC.md section 4).

## The result

Return **1** when the call is done: the record written exactly as SPEC.md section 3 says (or nothing at all when the
bounds object has no record), `why = BSPHERE_OK`, the three counts set, and `left` and `last` set (below). Nothing else
is written: no other guest byte, and nothing in the working area below the stack pointer (the caller writes what the
routine leaves there).

**What the routine leaves below the stack pointer** (SPEC.md 5.1) is an output: `left` says which parts the call leaves
(`BSPHERE_LEFT_SAVED` when the bounds object has a record; `BSPHERE_LEFT_LAST` when `n` >= 2), and `last[0..4]` holds
the last sphere placed (centre, then radius, as float bit patterns). The caller writes `last` at 48 to 29 bytes below
the stack pointer, and the save area (16 bytes just below it) itself, from the state it handed the call; the kernel
does not. A kernel that omits these fails the check.

Return **0** when the call is declined: no guest byte written and the guest's float status untouched; `why` set to the
first of these that applies, in this order (a call that fails several checks gets the first); the three counts are
unspecified (the caller does not read them):

| Reason | When |
|---|---|
| `BSPHERE_RANGE` | some range the call uses, the working area included, is not valid (SPEC.md section 5) |
| `BSPHERE_ALIAS` | every range is valid, and the record overlaps another range the call uses, or the record or a range the call reads overlaps the working area (SPEC.md section 5) |
| `BSPHERE_CLASS` | ranges and overlaps are fine, and some float operation of the call is outside SPEC.md section 4's class |

The kernel answers exactly the calls SPEC.md section 4's rule names and declines every other one: the check compares
each call's outcome (done, or the reason) with the reference kernel's, case by case. The caller then runs the game's
own routine on the unchanged memory.

There is no exit register state: the routine returns no value and leaves nothing else a caller can see, so the kernel
reports nothing but memory and what the routine leaves below the stack pointer (`left`, `last`).

Threads: the game runs this on several threads; the kernel must be reentrant (no writable globals shared between calls).
