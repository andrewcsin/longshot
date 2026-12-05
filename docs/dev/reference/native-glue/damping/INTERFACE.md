# Cloth damping loop: the C interface

The candidate is one file, `glue_damping.c`, implementing the one function of `glue_damping.h` (this folder):

```c
int glue_damping(const GlueDampingCall *call, uint32_t *processed);
```

Plain C (gnu11), x86-64. It is built with `-std=gnu11 -O2 -ffp-contract=off -fno-strict-aliasing -Wall -Wextra` for
`-march=x86-64-v3` and for `-march=x86-64`, and must be exact in both. SSE2 intrinsics are allowed, SSE4.1 and AVX2
behind the compiler's own `__SSE4_1__` / `__AVX2__`; the plain build has SSE2 alone. No C++, no other source files, no
build files. It may include `glue_damping.h`, the standard C headers and the intrinsics headers.

## The call

`GlueDampingCall` carries the loop's state at the current particle (SPEC.md section 3), by meaning. Addresses are
full 64-bit guest addresses; each float is passed as its binary32 bits.

| Field | Meaning |
|---|---|
| `velocity`, `weight`, `position`, `previous` | the current particle's record in each of the four arrays (SPEC.md section 1); particle `i` of the call is 16 `i` bytes further on in each |
| `settings` | the settings block; the kernel reads its bytes 28 to 79 |
| `stack` | the routine's stack address; the routine's own frame is the 400 bytes from it up, and the 4096 bytes below it are where the loop's calls keep their scratch |
| `count` | the particles left, the current one included |
| `blend` | 1 in blend mode, 0 in plain mode |
| `anchor[3]` | the anchor `A` (x, y, z) |
| `inv_step` | `inv`, the reciprocal of the time step |
| `neg_strength` | `ns`, the negated blend strength |
| `radius_floor` | `floor` |
| `power_a`, `power_b` | `pa` and `pb`, the current particle's two powers as the game's power function returned them |
| `flush_to_zero` | 1 when flush to zero is on for the call, else 0 |
| `read` | `read(a, n)` gives a host pointer to guest bytes `[a, a + n)`, or NULL when they are not all mapped |
| `write` | `write(a, n)` gives a writable host pointer to guest bytes `[a, a + n)`, or NULL when they are not all mapped and writable |

Within one range a callback returned, host and guest addresses differ by the same amount. Pointers may be unaligned.
A callback may be called more than once and reads or writes nothing itself.

## The answer

Return `GLUE_DAMPING_DONE` with `*processed` set to the number of particles answered, from 1 to `count` (SPEC.md
section 3: the current particle and the following ones up to the first one the kernel stopped before). The kernel has
then stored the velocity record of every particle it answered that moves, exactly as SPEC.md section 2 gives it, and
nothing else: no other record, no other byte, not even the same bytes again.

Or return one of the reasons below with nothing written anywhere. The caller then lets the game's own code take the
current particle and the rest. The conditions are tested in this order, and a kernel must decline when one holds:

| Reason | When |
|---|---|
| `GLUE_DAMPING_COUNT` | `count` is 0 or above `2^31 - 1` |
| `GLUE_DAMPING_RANGE` | `read` refuses any of the weight, position or previous spans (16 `count` bytes from each first record) or settings bytes 28 to 79, or `write` refuses the velocity span (16 `count` bytes) |
| `GLUE_DAMPING_ALIAS` | the velocity span overlaps the weight, position or previous span or settings bytes 28 to 79; or any of those five spans overlaps the stack window, the 4496 bytes from `stack - 4096` (up to, not including, `stack + 400`). Overlap means at least one byte in common |
| `GLUE_DAMPING_NARROW` | flush to zero is on, and the damping amount `d` or an operation of the current particle is in the lift's flush class (SPEC.md section 0); a later particle in the class is not a decline: the answer stops before it (SPEC.md section 3) |
| `GLUE_DAMPING_VALUE` | (optional) a value the kernel does not handle, below |

Ask for every span before writing anything; work out the spans' ends in 64-bit arithmetic.

**What must be answered.** A call where no condition of the first four rows holds, and where every float the
kernel reads (the call's values and the records' fields that SPEC.md uses) is a zero or a finite normal number, and
nothing it computes from them is subnormal, infinite or a NaN, must be answered, and the answer must reach the end of the loop or the first particle whose powers' arguments differ
(SPEC.md section 3, step 2). Elsewhere the kernel may decline the current particle with `GLUE_DAMPING_VALUE`, or stop
before a later particle (its answer then counts the particles before it): both are always exact, because the game's
own code takes over from there. Declines and early stops cost speed, not correctness.

## Float control and status

- **Float control.** `flush_to_zero` gives the guest's flush-to-zero setting. The caller calls the kernel only when the
  rest of the guest's float control is at its default: round to nearest, no default-NaN mode, no traps.
- **Float status: none.** Longshot's lift raises none of the Arm's cumulative status flags, so the kernel is told every
  flag is already set and reports none: there is no status result, and the guest's status is left as it was.
- **The host's float environment.** The kernel is entered with the x86 MXCSR at round to nearest, flush-to-zero and
  denormals-are-zero off, every exception masked, status flags anything. If it changes MXCSR it puts it back before
  returning. The check fails a kernel that leaves MXCSR's control bits changed.

## Threads

The game runs the loop on several worker threads at once: no writable globals shared between calls.
