# The model box kernel: the C interface

The candidate is ONE file, `bounds_kernels.c`, implementing the one function of `bounds_kernels.h` (this folder):

```c
int bounds_model_box_80ba37a0(const BoundsBoxCall *call, BoundsBoxResult *res);
```

C (GNU C11), for x86-64 hosts with SSE / SSE4.1 / AVX2 / FMA intrinsics allowed behind the compiler's own feature
macros (`__SSE4_1__`, `__AVX2__`, `__FMA__`), and it must also compile for AArch64 hosts (plain C or NEON there; the
harness compiles that build but does not run it). The file is built with
`-std=gnu11 -O2 -fno-strict-aliasing -Wall -Wextra -Werror` four times: `-march=x86-64-v3` (AVX2, FMA3),
`-march=x86-64-v2` (SSE4.2, no FMA), `-march=x86-64` (SSE2 only), each with `-ffp-contract=off`, and once more
`-march=x86-64-v3 -ffp-contract=on`; it must be exact in all four (so it must turn contraction off itself where it
matters, see SPEC.md section 5). Warnings are errors: a variable used only by one build's path needs a `(void)` in the
others. No other source files, no build files. It may include `bounds_kernels.h` (this folder, do not change it) and
the standard C headers and the compiler's intrinsic headers. No `-ffast-math`-style shortcuts, no `long double`.

## The call

`BoundsBoxCall` carries the routine's arguments by meaning (SPEC.md section 1) and the call's context:

| Field | Meaning |
|---|---|
| `mem` | host address of guest address 0: guest byte `a` is at `mem + a`, for every `a < end` |
| `end` | the guest window's end (exclusive); a range `[a, a + len)` is inside the window when `len <= end` and `a <= end - len` |
| `model` | guest address of the model object (SPEC.md 1.1) |
| `out` | guest address of the output box (1.8) |
| `flags` | the routine's 3rd argument (bit 0 is the only one used, 1.7) |
| `stack` | the stack top at the call: the routine's working area is `[stack - 0x300, stack)` (SPEC.md 4) |
| `shape_fn` | the known "shape of a mesh" class function (1.2): compare the class table's +0x1f8 with it |
| `mesh_box_fn` | the known "box of a mesh" class function (1.2): compare the class table's +0x2f8 with it |
| `fz` | 1 when flush-to-zero is on for this call, else 0 |
| `fpsr` | the guest's float status bits at the call; IXC (bit 4) is always set |

The caller calls the kernel only when the float control is round to nearest with default-NaN off, no alternate
handling, no traps (flush-to-zero either way, given in `fz`), and IXC is already set: a kernel never reports IXC and
never meets another rounding mode.

**Memory.** Guest memory is one flat mapping: guest byte `a` is at `mem + a`. Read only the bytes SPEC.md section 4
lists ("Memory the routine reads"), and only after checking that they lie inside the window (else decline RANGE): pages
outside the objects may not be mapped. Write nothing to guest memory: the caller stores the result.

**The host float environment.** The kernel is entered with the x86 MXCSR at round to nearest, flush-to-zero and
denormals-are-zero off, all exceptions masked (status flags: anything). If it changes MXCSR it must put it back before
returning. x86 status flags are not the guest's: compute the Arm status bits as SPEC.md says, or prove them.

## The result

Return **1** when the call is done:
- `res->box[0..5]`: the six words the routine leaves at `out` (bit patterns; min x, y, z, max x, y, z). The caller
  stores them at `out` (and marks the page written);
- `res->fpsr`: the status bits the routine raises (SPEC.md section 0; bits already set in `call->fpsr` may be left out,
  IXC never needs reporting). The caller ORs them into the guest's;
- `res->left`: what the call leaves below the stack top (SPEC.md 4.1; below);
- `res->meshes`: the model's mesh count `n`; `res->boxes`: how many local boxes were put under a matrix (one a
  single-bone mesh, `count` a multi-bone mesh). Both are for the caller's statistics only;
- `res->why = BOUNDS_BOX_DONE`.

Return **0** when the call is declined: nothing written anywhere, `res->why` = one of

| Reason | When |
|---|---|
| `BOUNDS_BOX_RANGE` | a range the routine reads (or the output box, or the working area) is not inside the window |
| `BOUNDS_BOX_ALIAS` | a read overlaps the output box or the working area, or the output box overlaps the working area |
| `BOUNDS_BOX_CLASS_FN` | a class table entry the routine asks is not the known function (SPEC.md 1.2) |
| `BOUNDS_BOX_PER_VERTEX` | a mesh takes the per-vertex form (SPEC.md 3.3) |
| `BOUNDS_BOX_VALUE` | a value for which the kernel cannot give the routine's exact bits or status bits; and, required, under `fz` = 1 a product or fused multiply-add of SPEC.md 2.1 whose exact value lies in the flush boundary class (SPEC.md section 0), in lanes 0 to 2 of any box under a matrix or in lane 3 of the last one (left below the stack top, SPEC.md 4.1) |
| `BOUNDS_BOX_NAN` | (required, added 2026-12-07) a word the call leaves (the output box, the last mesh's box or the last corners below the stack top, SPEC.md 3 and 4.1) is a NaN an operation made: main's lift (since #2235, `LONGSHOT_FP_NATIVE`) gives x86's NaN bits there, not the Arm's of SPEC.md 0. None of those words is ever a copied input, so any NaN among them is one |
| `BOUNDS_BOX_OTHER` | anything else |

`VALUE` is optional except for the flush boundary class: there the Arm and Longshot's lift give different values (a zero
against `2^-126`), and the native path must give what the translated code gives, so a kernel must never answer such a
call, even with the Arm's exact bits. It may decline more widely (for example on any product or fused multiply-add of
lanes 0 to 2 whose host result is nonzero with a magnitude of at most `2^-126`). The check fails a done call in the
class and prints how many of its cases fall in it.

The caller then runs the game's own routine on the unchanged memory. Declines cost speed, not correctness: a kernel
that declines ordinary model boxes does not do its job (HARNESS.md gives the share the reference kernel answers).

**What the routine leaves below the stack top** (SPEC.md 4.1) is an output: a done call also fills `res->left`
(`BoundsBoxLeft`, `bounds_kernels.h`), and the caller writes it into the working area at the offsets SPEC.md 4.1 lists:
`left.parts` says which groups the call leaves (`BOUNDS_BOX_LEFT_MESHES` when `n` >= 1: the addresses, the last mesh's
key, entry, local box and box; `BOUNDS_BOX_LEFT_CORNERS` when a box under a matrix was computed: `left.lo`, `left.hi`).
The caller writes the register save area (`[stack - 0x60, stack)`) itself, from the state it handed the call; the
kernel does not. Bytes of the working area that the call does not leave keep their values. A kernel that omits these
fails the check.

There is no exit register state: the routine returns no value and leaves nothing else a caller can see, so the kernel
reports nothing but the six words, the status bits and what it leaves below the stack top (`res->left`).

Threads: the game computes boxes on several threads; the kernel must be reentrant (no writable globals shared between
calls).
