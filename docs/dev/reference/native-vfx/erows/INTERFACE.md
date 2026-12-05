# Emitter rotation rows: the C interface

The candidate is one file, `vfx_erows.c`, implementing the one function of `vfx_erows.h` (this folder):

```c
int vfx_erows(const ErowsCall *call, enum ErowsReason *reason);
```

Plain C (gnu11), x86-64. SSE2 intrinsics always; SSE4.1, AVX2 and FMA3 behind the compiler's own macros
(`__SSE4_1__`, `__AVX2__`, `__FMA__`). The file is built with
`-std=gnu11 -O2 -ffp-contract=off -fno-strict-aliasing -Wall -Wextra -Werror` twice, for `-march=x86-64-v3` (AVX2,
FMA3) and for plain `-march=x86-64` (SSE2 only), and must be exact in both. No C++, no other source files, no build
files. It may include `vfx_erows.h`, `erows_arm.h` (this folder: use it freely, do not change it), the standard C
headers and the intrinsics headers. No `-ffast-math`-style shortcuts, no `long double`.

## The call

One call answers one occurrence of the step of SPEC.md for one emitter. The game reaches the step at two places in its
update; both pass the same inputs and expect the same results, and the kernel cannot tell them apart. `ErowsCall`
carries the inputs by meaning:

| Field | Meaning |
|---|---|
| `emitter` | guest address of the emitter record (SPEC.md 1.1) |
| `fz` | 1 when the call runs with flush-to-zero on, else 0 |
| `read_range` | resolves a readable guest interval to a host pointer, or NULL when it is refused |
| `write_range` | resolves a writable guest interval to a host pointer, or NULL when it is refused; it refuses any byte of the game image |

Each resolver takes a 64-bit address and a 64-bit byte count. Asking has no guest side effect and may be repeated,
but costs a little: ask for each interval once. Within one interval a resolver returned, host and guest addresses
differ by one constant; two intervals may come from different mappings, so never reach one interval's bytes through
another's pointer. Keep address arithmetic at full 64-bit width: guest memory sits at 64 GiB and just below 2^39.
Ranges may be unaligned. Each call has the emitter's written ranges to itself for its duration.

**Reads.** All guest memory is read through `read_range` and the pointer it returned. The required readable intervals
are exactly these:

| Interval | Bytes |
|---|---|
| the record's fields, `emitter + 0x530` | 0x44 |
| the record's matrix, `emitter + 0xac0` | 0x40 |
| each of the five vectors `SC`, `AB`, `AR`, `OB`, `OR`, at the address the record holds | 12 each |
| the two coefficient cells, `EROWS_SINE_CELL` | 16 |
| each coefficient table, at the address its cell holds | 20 each |
| the rows `EROWS_ROW_P`, `EROWS_ROW_Q`, `EROWS_ROW_C`, `EROWS_ROW_D` | 8, 8, 16, 16 |

Ask for no other interval and no longer one: the check refuses single bytes next to these, and a call whose required
intervals all resolve must not decline for a range. The constants of SPEC.md 1.3 are read through `read_range` on every
call, at the header's addresses, never from a copy the kernel keeps.

**Writes.** The required writable intervals are `emitter + 0xa80` (0x40 bytes) and `emitter + 0xb00` (0x40 bytes),
each resolved through `write_range`. The kernel writes exactly the bytes of SPEC.md section 3 and nothing else.

**Separation.** A written interval must not meet any interval of the reads table (the five vectors, the two cells, the
two tables, the four rows; the record's own fields and matrix lie apart from the written ranges by layout). Two
intervals meet when they share a byte; adjacent intervals do not meet. When they meet, decline with `EROWS_ALIAS`.

Apply every check before changing guest data: a declined call leaves every guest byte as it was on entry.

## The answer

Return **1** and set `*reason` to `EROWS_DONE` after the call has made exactly the writes of SPEC.md section 3.

Return **0** with every guest byte untouched and `*reason` set as follows. When several conditions hold, any one that
applies is sufficient.

| Reason | When |
|---|---|
| `EROWS_RANGE` | a required readable interval was refused |
| `EROWS_STORE` | a required writable interval was refused |
| `EROWS_ALIAS` | a written interval meets an interval the call reads |
| `EROWS_FZ_ROUNDUP` | Under FZ a product or fused degree, polynomial, offset or row operation has exact magnitude in [2^-126 - 2^-150, 2^-126). Decline before either write. |

A conservative guard may also use this reason under FZ when a product or fused operation has a nonzero operand or rounded result of magnitude at most 2^-63. Other eligible calls must answer, including NaNs, infinities and subnormals when this arithmetic guard does not apply.

**Float control.** `call->fz` is FPCR.FZ for this call. The caller calls the kernel only when the guest's float
control is at its default (round to nearest, default NaN off, no alternate handling, no traps) apart from
flush-to-zero.

**Float status: none.** Longshot's lift raises none of the Arm's cumulative status flags, so, as in Longshot's cloth
kernel, a kernel is told every one of them is already set and reports none: there is no status argument or result,
and the guest's status stays as it was. No decline depends on a flag (SPEC.md 4).

**The host's float environment.** The kernel is entered with the x86 MXCSR at round to nearest, flush-to-zero and
denormals-are-zero off, all exceptions masked. Its control bits must be as found on return (the sticky status bits
may change). x86 arithmetic is IEEE's, not the Arm's: where they can differ (NaN operands, subnormal operands or
results under flush-to-zero, a fused operation without FMA3) a kernel computes the Arm's result (`erows_arm.h` gives
each operation exactly) or proves the case cannot occur.

**Threads.** The game runs the update on several worker threads: no writable globals shared between calls
(`_Thread_local` scratch is fine).

There is no register result: the step returns no value, and the game's update sets every register and flag it reads
afterwards (the porter's notes cover this).
