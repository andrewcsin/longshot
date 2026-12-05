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

**Writes.** A kernel never writes guest memory. It returns what is to be stored in `PemitOut`, and the caller stores
it. Every region it returns must be accepted by `call->store` (the copies' sources by `call->range`), else decline
`PEMIT_STORE` (`PEMIT_RANGE`).

**Float control.** `call->fz` is FPCR.FZ for this call. The caller calls the kernel only when the guest's float
control is at its default (round to nearest, no default NaN, no alternate handling, no traps) apart from
flush-to-zero.

**Float status: none.** Longshot's lift raises none of the Arm's cumulative status flags, so a kernel is told every
one of them is already set and reports none: there is no status result, and the guest's status stays as it was.
No decline depends on a flag (SPEC.md 0.3).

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

The caller stores, in this order: the word, `copy[0]`, the marks at `emitter + 0x110`, `copy[1]`, `copy[2]`, the
block; then the game's routine goes on with its module calls. Fields of a part not written are ignored.

Return **0** with `*why` set to the reason; nothing is stored, and the caller runs the game's own code for the call:

| Reason | When |
|---|---|
| `PEMIT_RANGE` | a range the call reads is not mapped |
| `PEMIT_STORE` | a range the call writes is not accepted by `store` (not mapped, or in the game image) |
| `PEMIT_ALIAS` | ranges overlap where SPEC.md 1.4 forbids it |
| `PEMIT_SLOT` | the marks path with a mark count above 3 or a slot outside 0..2 (2.2) |
| `PEMIT_VALUE` | a value for which the kernel cannot give the routine's exact bits |

Declines cost speed, not correctness, but a kernel that declines ordinary calls does not do its job: the check prints
the declines of plain cases, which should stay empty (HARNESS.md gives the share the reference answers).

There is no register result: the update returns no value, and what the game's routine leaves in registers and flags
afterwards is set by the rest of the routine.

Return PEMIT_VALUE under flush-to-zero when a draw-row product, fused step or set-matrix transform has exact magnitude in [2^-126 - 2^-150, 2^-126). A conservative numerical guard may decline a wider set where it cannot exclude that boundary. Independent applicability, memory and build checks still take precedence.
