# The reverb kernel: the C interface

The candidate is one file, `reverb_kernel.c`, implementing the one function of `reverb_kernel.h` (this folder). Plain
C (gnu11), x86-64. Built with `-std=gnu11 -O2 -ffp-contract=off -fno-strict-aliasing -Wall -Wextra -Werror` for
`-march=x86-64-v3` (SSE4.1, AVX2 and FMA available: the build that matters for speed) and for plain `-march=x86-64`
(SSE2 only). SSE / AVX / FMA intrinsics are allowed where the build has them (`__SSE4_1__`, `__FMA__`, `__AVX__`); the
plain build may simply return `REVERB_UNSUPPORTED` for every call (the game's routine then runs), or do the work
another exact way. No other source file, no new build files, no C++. No global or static state that outlives a call:
several threads may call it at once (one effect object is never processed by two calls at once).

## The function

```
int reverb_process(const ReverbConstants *k, ReverbEffect *e, uintptr_t bias, int32_t *const io[6],
                   uint32_t channels, uint32_t count, uint32_t fz, uint32_t flags_set, uint32_t *raised);
```

| Argument | Meaning |
|---|---|
| `k` | the routine's constants (SPEC.md 10): read only |
| `e` | the effect object (host pointer, 8-byte aligned); its fields are SPEC.md's. Read; the state fields of SPEC.md 9 written |
| `bias` | a guest address `a` held in the object (the delay lines' `s1_line`, `s1_cells`, `s2_cells`, `s2_a_line`, `s2_b_line`) is at host address `bias + a` (64-bit unsigned arithmetic, wrapping) |
| `io` | the six sample buffers' host pointers (`REVERB_FRONT_LEFT` ... `REVERB_REAR_RIGHT`), `count` s32 samples each; only those of SPEC.md 2 are used (the others may be NULL and must not be touched) |
| `channels` | 2, 4 or 6 |
| `count` | the number of samples, `1 <= count <= 4096` |
| `fz` | 0 for gradual underflow, 1 for flush-to-zero |
| `flags_set` | the six cumulative exception bits, always `0x9f` |
| `raised` | on success write 0, including for a muted call. On decline preserve the entry word |

Returns `REVERB_DONE` (0) on success. On decline the kernel may stop at the first detected reason
and return its bit, or return the bitwise OR of multiple detected reasons. Either form triggers fallback.

## What the caller guarantees (the kernel need not check)

The hook validates the following before invoking the kernel.
- float control selects round to nearest with default NaN, traps and alternate handling disabled. Either value of FZ is supported regardless of incoming status;
- `e->on != 0`, `channels` is 2, 4 or 6, `1 <= count <= 4096`; inactive effects, unsupported channel counts and nonpositive counts are no-ops. A positive count over 4096 goes to the translated routine;
- every sample buffer in use is mapped for `count` samples;
- for each stage that is on: every line's length is at least 1 (and at most 2^24), its whole extent (length times the
  cell size) is mapped, and every place (write place, read place) lies in `[0, length)`;
- the object, the buffers and the lines in use do not overlap (SPEC.md 1);
- no other thread writes the object, the lines or the buffers during the call except the parameters (a parameter that
  changes during a call may be seen at any sample of it or only at the next call: both are accepted).

## What the kernel may assume and must keep

- It may read the parameters once per call (SPEC.md 1).
- It must read nothing outside: the object's fields from `+0x2a0` to `+0x610`, the constants, the sample buffers in use
  (`count` samples each), the extents of the lines of the stages that are on. In particular a stage 1 read index outside
  its line (SPEC.md 4.1 step 4) is declined, not read.
- It must write nothing outside the list of SPEC.md 9.
- Restore the host floating-point environment, including its status bits, on success and decline.

## Declining

Return zero on success after writing exactly the state and output samples in SPEC.md section 9.
A nonzero reason leaves every guest byte and the status result as they were at entry, including when
the reason is first detected at the last sample. The caller can immediately run the translated routine.

Use `REVERB_NONFINITE`, `REVERB_INVALID`, `REVERB_BOUNDARY` and `REVERB_OUTSIDE`
as specified in sections 7 and 8. `REVERB_STORAGE` denotes an inability to obtain temporary storage.
The plain build may return `REVERB_UNSUPPORTED`. Underflow, input-denormal, inexact and a clear
incoming status word all permit an answer. Neither float mode adds any bits to the guest's status.
