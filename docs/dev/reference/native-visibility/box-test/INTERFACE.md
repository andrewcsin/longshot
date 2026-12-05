# The box-against-view test kernel: the C interface

The candidate is ONE file, `visibility_kernels.c`, implementing the two functions of `visibility_kernels.h` (this
folder):

```c
int vis_box_80029240(const uint8_t *volume, uint64_t volume_n, const uint8_t *box, int fz, VisBoxResult *res);
int vis_box_80029240_scalar(const uint8_t *volume, uint64_t volume_n, const uint8_t *box, int fz, VisBoxResult *res);
```

Plain C (`-std=gnu11`), built with `-O2 -ffp-contract=off -fno-strict-aliasing -Wall -Wextra -Werror` (a warning is a
build failure) four times: for `-march=x86-64-v3` (AVX2, FMA3), `-march=x86-64-v2` (SSE4.2), `-march=x86-64` (SSE2
only), and `-march=x86-64 -DVIS_NO_SSE2` (no intrinsics anywhere in the file: the form for hosts that are not x86). It
must be exact in all four. SSE / AVX intrinsics are allowed only behind the compiler's own feature macros (`__SSE2__`,
`__SSE4_1__`, `__AVX__`, ...) and never when `VIS_NO_SSE2` is defined. It may include `visibility_kernels.h` and the
standard C headers. No other source files, no build files, no `-ffast-math`-style shortcuts, no `long double`, no fused
multiply-add (the build's `-ffp-contract=off` keeps the compiler from fusing; do not fuse by hand).

`vis_box_80029240` is the one the game's hook calls. `vis_box_80029240_scalar` is the plain C form (no intrinsics, no
inline assembly: Arm and other hosts, and a second opinion in tests). The check runs both: the x86-64 builds call
`vis_box_80029240`, the `VIS_NO_SSE2` build calls `vis_box_80029240_scalar`.

## The call

| Argument | Meaning |
|---|---|
| `volume` | host pointer to the culling volume (SPEC.md 1.1) |
| `volume_n` | how many bytes from `volume` may be read: `0xe8` for a volume whose count is 6 or less; for a count `n` above 6 the caller makes `0x34 + 32 (n - 1)` bytes readable (up to the last byte the routine reads) |
| `box` | host pointer to the model's box (SPEC.md 1.2), 32 bytes readable |
| `fz` | 1 when flush-to-zero is on for this call, else 0 |
| `res` | the result (below) |

The hook calls the kernel when guest FPCR selects round to nearest with default-NaN off, no alternate handling and
no traps. It passes the guest's flush-to-zero setting as `fz`. The lift leaves cumulative FPSR flags alone, so the
hook treats all those flags as already set for the kernel's purposes and preserves the actual guest FPSR. The
[implementer's interface](INTERFACE-as-given-fresh.md) records the kit's original IXC precondition and status update.

**Memory.** Read only. Reading any byte of `[volume, volume + volume_n)` and of the 32 box bytes is allowed, even bytes
the routine would not read on the path it takes. Compute range ends in unsigned 64-bit arithmetic. For each plane
reached, check `0x34 + 32*i <= volume_n` before reading its 20 bytes. Its trailing padding and any plane after an
early exit impose no range requirement. Apply the same prefix rule to each required fixed field. If a required
range exceeds the prefix, decline with `VIS_BOX_RANGE`. Write nothing but `*res`.

**The host float environment.** The kernel is entered with the x86 MXCSR at round to nearest, flush-to-zero and
denormals-are-zero off, all exceptions masked (status flags: anything). If it changes MXCSR it must put it back before
returning. x86 status flags are not the guest's: compute the Arm status bits as SPEC.md says, or decline where you
cannot.

## The result

Return **1** when the call is done:
- `res->visible`: the routine's answer, 0 or 1 (SPEC.md sections 2 and 3);
- `res->fpsr`: the OR of IOC, OFC, UFC and IDC raised on the path taken (SPEC.md 0 and 4). All other bits,
  including IXC, are clear. The hook preserves guest FPSR.
- `res->why = VIS_BOX_DONE`.

Return **0** when the call is declined, with `res->why` = one of

| Reason | When |
|---|---|
| `VIS_BOX_RANGE` | the routine would read volume bytes at or past `volume_n` |
| `VIS_BOX_VALUE` | a value for which the kernel cannot give the routine's exact answer and status bits |
| `VIS_BOX_OTHER` | anything else |
| `VIS_BOX_BOUNDARY` | under `fz` = 1, a product of a plane the routine computes has an exact value in SPEC.md's flush boundary class (section 0): **must** decline (another reason is fine when the kernel declines for it first) |

(`res->visible` and `res->fpsr` are then not looked at.) The caller then runs the game's own routine.

`VIS_BOX_BOUNDARY` is required, not optional: in that class the Arm and Longshot's lift give different products (a zero
against `2^-126`), and the native path must give what the translated code gives. A kernel may decline more widely (for
example on any product of two finite nonzero factors whose exponents add to below -125), but it must never answer a call
in the class. The check fails a done call in the class and prints how many of its cases fall in it. Declines cost
speed, not correctness: a kernel that declines ordinary view tests does not do its job (HARNESS.md gives the share the
reference kernel answers).

There is no exit register state: the routine leaves nothing else a caller can see.

Threads: the game runs the visibility job on several worker threads at once; the kernel must be reentrant (no writable
globals shared between calls).
