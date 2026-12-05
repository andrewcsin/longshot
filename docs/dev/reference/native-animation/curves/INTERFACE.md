# Curve kernel: the C interface

The candidate is ONE C file, `anim_curves.c`, implementing `anim_bone_curves` of `anim_curves.h` (this folder) exactly
as declared, in its own structure and names (everything else in it `static`). Plain C (`-std=gnu11`), x86-64, SSE /
AVX intrinsics allowed (`<immintrin.h>`), no C++, no other files.

## Builds it must pass

`check.py` compiles the file on its own with

    clang -std=gnu11 -O2 -ffp-contract=off -Wall -Wextra -Werror -march=<m> -c anim_curves.c

for `-march=x86-64-v3` (the build that counts: SSE4.1 and FMA), `-march=x86-64-v3 -ffp-contract=fast`,
`-march=x86-64-v2` and `-march=x86-64`. Every build must compile without a warning, and:

- the two x86-64-v3 builds must give the same bits. `-ffp-contract=fast` lets the compiler fuse a product written in C
  into the sum that uses it, even under `#pragma clang fp contract(off)`. Every product the spec rounds apart from its
  sum must stay apart in that build too;
- the x86-64-v2 and x86-64 builds (no FMA) must decline every call (SPEC.md 1.3); unused parameters and unused static
  functions are errors under `-Werror` in those builds too.

Not built with `-ffast-math` (it may `#error` if `__FAST_MATH__` is defined).

## `int anim_bone_curves(AnimMem mem, const AnimCurveLib *lib, uint64_t anim, uint64_t result, uint64_t cache, float frame, AnimCurvesPlan *plan)`

- `mem(a, n)`: the host pointer to guest bytes `[a, a + n)`, or NULL when they are not all readable. It is the only way
  to read guest memory; the kernel never writes guest memory. Ask for exactly the ranges SPEC.md names, on the paths
  where it reads them (a NULL answer declines; asking for more, or earlier, could decline a call the game's routine
  does); a pointer from one ask may be used for any part of its range. The overlap test of SPEC.md 3 step 7 uses
  exactly the ranges SPEC.md names on the paths the call took.
- `lib`: the library's table words and twelve function words (SPEC.md 6). A search slot accepts the three search words. An evaluator
  slot accepts any of the nine value words across families. Each table word independently supplies its table base.
  Use the identifiers supplied by `lib` for these comparisons.
- `anim`, `result`, `cache`: guest addresses; `frame`: the frame.
- `plan`: output. On a done call: `plan->n` and, for each curve `i < n`, `plan->rec[i]` (all 32 bytes of the record
  after the call: bytes the call does not change are the record's own), `plan->changed[i]` (1 if any of the 32 bytes
  differs from the record before the call, else 0), `plan->off[i]`, `plan->val[i]`. The caller stores them as SPEC.md 3
  step 8 says. Unused entries (index `n` and above) may hold anything.
- Return 1: done. Return 0: declined (the caller runs the game's routine; the plan is not used).
- The caller calls only when the game's float mode is plain (no control bit but flush to zero) and its status flag
  "inexact" is already set. The kernel neither reads nor reports float status. The host float environment is the
  default (round to nearest, no FTZ / DAZ); leave MXCSR as found.
- `AnimCurvesPlan` is about 9 KB: the caller keeps one per thread; the kernel should not copy it.
