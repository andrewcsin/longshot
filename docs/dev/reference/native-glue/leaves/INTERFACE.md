# The physics glue leaves: the C interface

The candidate is ONE file, `glue_kernels.c`, implementing the three functions of `glue_kernels.h` (this folder):

```c
int glue_quat_801c0d7c(const uint8_t *m, uint8_t *out, int fz, uint32_t *fpsr);
int glue_aabb_80825860(const uint8_t *xf, const uint8_t *box, uint8_t *out, const uint8_t *half, const uint8_t *bias, int fz,
                       uint32_t *fpsr);
int glue_qst_80171890(const uint8_t *xf, const uint8_t *p, uint8_t *out, const uint8_t *half, int fz, uint32_t *fpsr);
```

It is C (GNU C11), x86-64. It is built with `-std=gnu11 -ffp-contract=off -fno-strict-aliasing -Wall -Wextra -Werror`
four times: `-O2 -march=x86-64-v3` (AVX2, FMA3), `-O2 -march=x86-64-v2` (SSE4.2, no FMA), `-O2 -march=x86-64` (SSE2
only) and `-O0 -march=x86-64`, and must give the same results in all four (no warnings either: `-Werror`). SSE / SSE4.1
/ AVX intrinsics and GCC / clang vector extensions are allowed behind the compiler's own feature macros (`__SSE4_1__`,
`__AVX__`, ...); the plain x86-64 build must work with SSE2 alone. No other source files, no build files. It may include
`glue_kernels.h` and the standard C headers (and `<immintrin.h>` and the like). No `long double`, no fast-math style
shortcuts, no FMA (the routines round every product: SPEC.md section 0).

## The calls

The arguments are host pointers to the bytes the routine reads and writes (SPEC.md gives every layout); the caller has
checked that each range is mapped. Pointers may be unaligned. Inputs may overlap the output (SPEC.md section 1 and 3.2
say what happens). `fz` is 1 when flush-to-zero is on for the call, else 0.

The hook calls a kernel when the float control is round to nearest, default NaN off, alternative handling off,
input flush off and traps disabled. It passes the guest's flush-to-zero bit in `fz`. The Rust lift leaves the
cumulative exception flags in FPSR alone. The hook initializes the kernel's local `*fpsr` to `0x9f`, so every
cumulative exception flag is considered set for the kernel regardless of the guest's FPSR. See the
[original interface](INTERFACE-as-given.md) for the kernel writer's status-bit contract.

**The host float environment.** A kernel is entered with the x86 MXCSR at round to nearest, flush-to-zero and
denormals-are-zero off, all exceptions masked (its status flags: anything). If it changes MXCSR it must put it back
before returning. x86 status flags are not the guest's: compute the Arm status bits SPEC.md gives, or decline.

## The result

Return **1** when the call is done:
- `out` written exactly as the routine writes it (every byte of it; nothing else in memory);
- `*fpsr`: the routine's modeled status bits ORed in (SPEC.md section 5). The hook leaves guest FPSR unchanged.

Return **0** when the call is declined: nothing written at all (`out` untouched, `*fpsr` untouched). The caller then
runs the game's own routine on the unchanged memory. A kernel may decline whenever a value of the call is outside the
routine's class (SPEC.md 0, 2.3, 3.7, section 4); it must not decline a call whose values are all inside the class
(the box's zero bounds included): declines cost speed, not correctness, and a kernel that declines ordinary calls does
not do its job (`check.py` prints the declines of ordinary calls, which must be none, and the counts of calls done,
which HARNESS.md gives for the reference). A kernel may also do calls outside the class, if it gives the Arm results and
status bits for them exactly, except a call in SPEC.md 0's flush boundary class, which it must decline (with `fz` = 1,
an operation whose exact value lies just below `2^-126`: the Arm gives a zero, Longshot's lift `2^-126`; the native
path must give what the translated code gives). The check fails a done call in the class and prints how many of its
cases fall in it.

There is no register state: the routines return no value and leave nothing else a caller can see, so the kernel
reports nothing but `out` and the status bits.

Threads: the game calls these from several threads; the kernels must be reentrant (no writable globals).
