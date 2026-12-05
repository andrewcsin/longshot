# The effect and sound trigger kernels: the C interface

The candidate is ONE file, `fxt_kernels.c`, implementing the two functions of `fxt_kernels.h` (this folder):

```c
int fxt_emitter_axes(const uint8_t matrix[64], int fz, uint8_t out[80], uint32_t *fpsr);
int fxt_angle_fraction(const FxtAngleCall *call, uint32_t *answer, uint32_t *fpsr);
```

**Language and build.** C (GNU C11), x86-64. The file is built with
`-std=gnu11 -O2 -ffp-contract=off -fno-strict-aliasing -Wall -Wextra -Werror` three times: for `-march=x86-64-v3`
(AVX2, FMA3), `-march=x86-64-v2` (SSE4.2, no FMA) and `-march=x86-64` (SSE2 only), and must be exact in all three and
compile without a warning in all three. Intrinsics are allowed behind the compiler's own feature macros (`__SSE4_1__`,
`__AVX2__`, `__FMA__`). It must also stay portable C that GCC and Clang on Linux compile (Longshot's tests build it
there too): no Windows headers, no MSVC-only constructs. It may include `fxt_kernels.h` and the standard C headers
(`<math.h>`'s `sqrtf` and `fmaf` are correctly rounded by IEEE 754; note that `fmaf` without the FMA instructions is a
slow library routine). No other files, no build files, no `-ffast-math`-style shortcuts, no `long double`.

## The emitter axes (SPEC.md section 1)

| Argument | Meaning |
|---|---|
| `matrix` | the 64 input bytes (four rows of four floats), readable, 4-byte aligned at least |
| `fz` | 1 when flush-to-zero is on for this call, else 0 |
| `out` | 80 bytes to fill, disjoint from `matrix` and `fpsr` |
| `fpsr` | separate output word for the status bits, disjoint from `matrix` and `out` |

Return **1** when done: all 80 bytes of `out` written, `*fpsr` = the status bits raised other than IXC (0 in the
ordinary domain). Return **0** when declined: `out` and `*fpsr` not written.

## The angle fraction (SPEC.md section 2)

`FxtAngleCall` carries the routine's inputs by meaning (`position`, `matrix`, `table` point to readable memory of 12,
48 and 1,032 bytes; floats are passed as their bits): SPEC.md 2, "Inputs". Return **1** when done: `*answer` = the
result's float bits, `*fpsr` = the status bits raised other than IXC (0 in the ordinary domain). Return **0** when
declined: `*answer` and `*fpsr` not written. A call SPEC.md 2 says must be declined (an axis number above 2, a zero
determinant) must return 0. The caller provides two distinct output words, each disjoint from `call` and all three
input ranges. The three input ranges may overlap one another. Read their entry values, including the selected table row.

## Both

- **The float context.** The caller calls a kernel only when the guest's float control is round to nearest with
  default-NaN off and no traps (flush-to-zero either way, given in `fz`), and IXC is already set. The host's x86 MXCSR
  on entry: round to nearest, flush-to-zero and denormals-are-zero off, all exceptions masked, status flags anything.
  If a kernel changes MXCSR it must restore it before returning. x86 status flags are not the guest's: report the Arm
  status bits as SPEC.md says.
- **Declines cost speed, not correctness**: the caller then runs the game's own routine. But a kernel that declines
  calls of the ordinary domain does not do its job: SPEC.md section 0 says a kernel must answer every one of them (the
  must-decline cases aside). HARNESS.md gives how many calls the reference kernel answers.
- **Nothing else is observable**: the routines return no other value and leave nothing else a caller can see, so a
  kernel reports nothing but the output named above and the status bits.
- **Threads**: the game calls both routines from several threads at once. A kernel must be reentrant: no writable
  data shared between calls (constant tables, `static const`, are fine; a table filled once at run time must be filled
  race-free).
