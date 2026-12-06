# Particle emitter update: the C interface

The candidate is one file, `vfx_pemit.c`, implementing the one function of `vfx_pemit.h` (this folder):

```c
int vfx_pemit(const PemitCall *call, PemitOut *o, int *why);
```

Plain C (gnu11), x86-64. SSE2 intrinsics always; SSE4.1, AVX2 and FMA3 behind the compiler's own macros
(`__SSE4_1__`, `__AVX2__`, `__FMA__`). The file is built with
`-std=gnu11 -O2 -ffp-contract=off -fno-strict-aliasing -Wall -Wextra -Werror` twice, for `-march=x86-64-v3` (AVX2,
FMA3) and for plain `-march=x86-64` (SSE2 only), and must be exact in both. No C++, no other source files, no build
files. It may include `vfx_pemit.h`, `pemit_arm.h` (this folder: use it freely, do not change it), the standard C
headers and the intrinsics headers. No `-ffast-math`-style shortcuts, no `long double`.

## The call

One call answers one call of the update: everything SPEC.md sections 2 and 3 describe, the part of the game's routine
before its module calls. `PemitCall` carries its inputs by meaning:

| Field | Meaning |
|---|---|
| `emitter` | guest address of the emitter record (SPEC.md 1.1) |
| `system` | guest address of the particle system (1.2) |
| `set` | guest address of the emitter set (1.3) |
| `slot` | this frame's buffer slot, signed |
| `frame` | guest address of the routine's own stack frame, `PEMIT_FRAME_SIZE` bytes (1.4) |
| `fz` | 1 when the call runs with flush-to-zero on, else 0 |
| `range` | `range(a, n)`: the host pointer of guest bytes `[a, a + n)`, or NULL when they are not all mapped |
| `store` | the same for a range the call writes: NULL also when any byte lies in the game image |

**Reads.** All guest memory goes through `range`. Ask for a range only on the path where SPEC.md reads it; asking
reads nothing and may be repeated, but costs a little: ask for spans once. Guest memory is one flat mapping: within a
range `range` returned, host and guest addresses differ by the same amount. A range the call reads that is not
mapped: decline `PEMIT_RANGE`. The read-only data of SPEC.md 1.5 is read through `range` too, at the addresses the
header names (the two cells hold the coefficient tables' addresses), never from a copy kept by the kernel.

**Writes.** The kernel returns a publication plan in `PemitOut`. It leaves guest memory untouched. Validate every
active destination with `call->store` and every active copy source with `call->range` before returning a plan.
Decline with `PEMIT_STORE` or `PEMIT_RANGE` when the corresponding grant fails. A grant only validates and
resolves an address. The kernel need not read any copy payload.

**Float control.** `call->fz` is FPCR.FZ for this call. The caller calls the kernel only when the guest's float
control is at its default (round to nearest, no default NaN, no alternate handling, no traps) apart from
flush-to-zero.

**Float status.** Treat the Arm's ordinary cumulative exception flags as already set. Saturation status (FPSR.QC)
also stays unchanged because this update performs no saturating arithmetic. The interface has no status result
(SPEC.md 0.3).

**The host's float environment.** The kernel is entered with the x86 MXCSR at round to nearest, flush-to-zero and
denormals-are-zero off, all exceptions masked (status flags: anything). If it changes MXCSR it puts it back before
returning. x86 arithmetic is IEEE's, not the Arm's: where they can differ (NaN operands, subnormal operands or results
under flush-to-zero, a fused operation without FMA3) a kernel computes the Arm's result (`pemit_arm.h` gives each
operation exactly) or proves the cases cannot occur.

**Threads.** The game runs the update on several worker threads: no writable globals shared between calls
(`_Thread_local` scratch is fine).

## The result

Return **1** with `*why = PEMIT_DONE` and `*o` filled:

| Field | Meaning |
|---|---|
| `word_written`, `word_at`, `word` | the published word (SPEC.md 2.1): 1, its address and its 4 bytes; else 0 |
| `copy[0]`, `copy[1]`, `copy[2]` | the copies of 2.1, 2.2 and 2.3: destination, source, byte count; `n` = 0 for a copy not made |
| `marks_written`, `marks` | 1 and the six marks (2.2: the lowest three, then the highest three) when the marks path ran; else 0 |
| `block_written`, `block_at`, `block` | 1, the block's address and its `PEMIT_BLOCK_SIZE` bytes (3.6) when the draw constants ran; else 0 |

The caller validates the whole plan before its first guest store. It publishes the word, `copy[0]`, the marks at
`emitter + 0x110`, `copy[1]`, `copy[2]` and the block in that order. Fields of an inactive operation are ignored.
Each copy reads its source at publication time. Resolving the source pointer early is safe. Saving the bytes
early would lose any intersection with the newly published word. This dependency is a required answer when
the grants, alias rules and numeric requirements are met (SPEC.md 1.4 and 2). The module calls follow publication.

Return **0** with `*why` set to the reason; nothing is stored, and the caller runs the game's own code for the call:

| Reason | When |
|---|---|
| `PEMIT_RANGE` | a range the call reads is not mapped |
| `PEMIT_STORE` | a range the call writes is not accepted by `store` (not mapped, or in the game image) |
| `PEMIT_ALIAS` | ranges overlap where SPEC.md 1.4 forbids it |
| `PEMIT_SLOT` | the marks path with a mark count above 3 or a slot outside 0..2 (2.2) |
| `PEMIT_VALUE` | a value for which the kernel cannot give the routine's exact bits |

The check requires answers for the time-word publication in the first copy's source and for other supported
layouts it explicitly generates. It also requires declines for the excluded aliases and FZ round-up cases it
generates. See HARNESS.md for the cases and counters.

The update hands back only memory publications. The translated continuation prepares its own live state and
handles the function return.

Return `PEMIT_VALUE` under flush-to-zero for the exact-result interval in SPEC.md 0.4. A conservative numerical
guard may decline where it cannot exclude the boundary. It must answer the required-answer fixtures.
