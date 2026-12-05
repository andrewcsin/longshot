# The transform history's rotation step: the C interface

The candidate is one file, `bounds_rot.c`, implementing the one function of `bounds_rot.h` (this folder). Plain C
(`-std=gnu11`), no C++. The check builds it for x86-64 with `-march=x86-64-v3` (it has FMA3 and AVX2), `-march=x86-64-v2`
and plain `-march=x86-64` (no hardware fused multiply-add), each with `-O2 -ffp-contract=off -fno-strict-aliasing`, and
once more `-march=x86-64-v3 -ffp-contract=on`; and it compiles it (no run) for AArch64 (`aarch64-w64-mingw32-clang`,
`-O2`). Every build has the warnings `-Wall -Wextra -Werror`. x86 intrinsics are allowed only under the matching
preprocessor test (`__FMA__`, `__SSE2__`, `__AVX__`, ...) with a portable path beside them; on AArch64 `__builtin_fma`
is a single hardware instruction. No other source file, no new build files, no global state that outlives a call (the
function is called by several threads at once), no `-ffast-math` assumptions.

## The function

```
int bounds_rot_80021ca0(const BoundsRotArgs *a, BoundsRotResult *r);
```

| Argument field | Meaning |
|---|---|
| `prev[9]` | `P`: the previous transform's rotation part, binary32 bit patterns `p00 p01 p02 p10 p11 p12 p20 p21 p22` (SPEC.md 1) |
| `latest[9]` | `L`: the latest transform's, the same order |
| `eps` | binary64 bit pattern: the length at or below which section 3.4's `q` and 3.5's axis are not scaled |
| `fz` | 1: flush-to-zero mode is on; 0: off |

| Result field | Meaning (SPEC.md 5) |
|---|---|
| `w`, `x`, `y`, `z` | the relative rotation `q` after its normalisation (if any), before any sign change |
| `axis[3]` | the unit axis (with `w`'s sign made non-negative), or `+0` three times |
| `axis_len` | the length of `q`'s vector part, as computed |
| `axis_inv` | `1 / axis_len`; looked at only when `axis_scaled` is 1 |
| `q_scaled` | 1: `q` was scaled (its length was above `eps`); 0: not |
| `axis_scaled` | 1: the axis was scaled; 0: it is zero |
| `negative` | 1: `w` was below zero; 0: not |
| `ends` | 1: on to the arc cosine of `|w|`; 2: `|w| > 1`, the angle is 0 |

Every binary64 value is a bit pattern in a `uint64_t` (use `memcpy` between `double` and `uint64_t`). The four facts are
exactly 0 or 1 (`ends` exactly 1 or 2).

**What it does:** returns 1 and fills every field of `*r` as SPEC.md 5 says (`axis_inv` may be left as it is when
`axis_scaled` is 0); or returns 0 (declined, SPEC.md 2), and then `*r` is not looked at. It writes nothing else: no
memory but `*r`, nothing past it. It must decline in the cases SPEC.md 2 names; it may decline others, at a cost in
speed (the check's count of answered calls must reach the number in `HARNESS.md`).

**A build without a hardware fused multiply-add** (x86-64 without `__FMA__`): either decline every call, or compute
every fused multiply-add exactly another way (for instance in software, exact in every case the kernel answers). The
check runs those builds too: their answers must be exact as well; their count is not held to the number in HARNESS.md.

**The hook in `game/crates/bounds`** reads both matrices and the threshold from guest memory. It checks the guest float mode, object error state, input ranges and stack destinations before calling the kernel. On an answer it restores the full register values left by the stretch, including the scalar results’ cleared upper lanes, saves the three frame words, and resumes at the exit selected by `ends`. The target lift preserves incoming FPSR regardless of its cumulative flags.

**Float environment on the host:** the kernel runs with the host's default float environment (MXCSR on x86: round to
nearest, exceptions masked, no flush-to-zero, no denormals-are-zero) and must leave it as it found it. The host's
status bits are not looked at: decide declines from the values (SPEC.md 2 and 6).

## What is checked of a call

The kernel reports the values listed in SPEC.md 5. In check mode the hook compares every register bit, the condition
flags, float status, frame stores and exit selection before the continuation runs. The offline check compares each
answered case with the game's routine in an emulator, including memory and the whole state at the step's end.
A decline must preserve the input state. The kit also checks the four result facts for their allowed ranges and
checks the bounds of writes to `*r`.
