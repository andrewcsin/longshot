# Crowd kernels: the C interface

The candidate is one file, `crowd_kernels.c`, implementing the three functions of `crowd_kernels.h` (this folder; it
is Longshot's `host/crowd_kernels.h` with the comments written by meaning). Plain C (gnu11), x86-64, SSE2 intrinsics
allowed, built with `-O2 -ffp-contract=off -fno-strict-aliasing` for both `-march=x86-64` and `-march=x86-64-v3`, no
C++ and no new build files. It must not write guest memory: it fills the output struct and the hook stores it.

Names of this interface are fixed by the hook (`host/oot_crowd.c`) and the harness: the function names carry the
routines' identifiers, the loop's state is passed as the routine's register file (the slot tables below give each
slot's meaning), and the three data addresses are macros in the header.

## Common rules

- `range(a, n)`: the host pointer of guest `[a, a + n)`, or NULL when not wholly mapped. Ask only on the path where the
  routine reads that range, in the order SPEC.md gives; asking reads nothing. NULL: decline `CROWD_RANGE`.
- `fz` = FPCR.FZ (flush to zero) of the call. The hook calls a kernel only when FPCR is 0 or FZ alone and FPSR.IXC is
  already set.
- The kernel must leave the x86 MXCSR as it found it (set its own value for the call, put the old one back).
- Return 1 with the output filled, or 0 with `*why` = a `CROWD_*` reason (then nothing may have been written anywhere
  the hook could see; the lifted routine runs).
- A file compiled with `#pragma STDC FENV_ACCESS ON` and MXCSR read and written with volatile asm keeps the compiler
  from moving or dropping float operations; signalling ordered compares must be inline asm (see SPEC.md 0, Compares).

## `crowd_capsule_820e2520(x, sp, fz, range, o, why)` and `crowd_agent_820e1d60(...)`

`x[k]` = argument `k` of the routine (SPEC.md sections 1 and 2 say what each carries), `sp` = the stack pointer at
entry (the stack argument is the 8-byte word at `sp`).

What the hook (`oot_crowd.c`) does with a done call's `CrowdOut`:
- checks every range to be written (`acc_w` 16 bytes at `acc_at`, `pen_w` 512 at `pen_at`, `table_w` 512 at
  `table_at`) is mapped and outside the image (else the call runs lifted, counted as `range`);
- stores, in this order: `acc`, `pen`, `table` (only those flagged written);
- sets the return register to the `w0` field, ORs `fpsr_or` into FPSR, sets N Z C V from `nzcv` (bit 3 N, 2 Z, 1 C, 0 V),
  and if `clear_v89` zeroes the upper 64 bits of vector registers 8 and 9;
- in check mode runs the lifted routine instead and compares accumulator, penalty table, score table, return value,
  FPSR and vector registers 8 / 9 (a difference is a MISMATCH); condition flags are counted apart.

Fields the kernel fills: `table_at`, `acc_at`, `pen_at` (addresses read from the cells, set when known), the three
`*_w` flags, `w0`, `nzcv`, `fpsr_or`, `path`, `clear_v89`, and the buffers written.

`path` (for the tests only):

| Routine | path | Way out |
|---|---|---|
| capsule | 1 | time pair's first word is zero |
| capsule | 0 | behind the capsule (outside the slab, or inside it but beyond an end, with the side negative) |
| capsule | 2 / 3 | outside the slab: thin capsule (segment crossing) / round capsule |
| capsule | 4 | inside the capsule beside the segment (accumulator + table, returns 1) |
| capsule | 5 / 6 | beyond an end: outside the end's sphere / inside it (accumulator + table, returns 1) |
| neighbour | 1 | the neighbour's weight is zero, or the share is zero |
| neighbour | 7 | apart (penalty table + score table) |
| neighbour | 8 | overlapping (accumulator + score table, returns 1) |

`nzcv`: capsule path 1 = Z C (0x6), path 0 = N (0x8), the rest Z C; neighbour always Z C.

## `crowd_choose_820e3140(x, v, fz, range, o, why)`

`x[32]` = the routine's integer registers at the loop's head, `v[32][2]` its vector registers (each 16 bytes, lane 0
first). The hook calls it at the loop's head; when it returns 1 the hook copies `o->v` over all 32 vector registers,
sets the six integer registers named in `CrowdLoop`, ORs `fpsr_or` into FPSR, sets Z and C (N and V clear) and jumps
to the loop's exit. Check mode instead lets the lifted loop run and compares every vector register, the six integer
registers and FPSR at the exit.

Integer state read (index into `x`):

| Index | Meaning |
|---|---|
| 24 | TIMES: the time-to-impact table's address (32 x 16 bytes) |
| 25 | PEN: the penalty table's address (32 x 16 bytes) |
| 26 | groups done (0 on the first entry; anything else: decline `CROWD_STATE`) |
| 27 | the address of the cell holding the thread's Havok monitor |
| 29 | F, the routine's frame address (the frame words of SPEC.md 3.1 are below it) |

Integer state written (`CrowdLoop` members, named after the registers the hook sets): `x0` the monitor value, `x8`
the scratch word, `x22` the stream value, `x24` TIMES + 512, `x25` PEN + 512, `x26` 32.

Vector slots (`v[k]`):

| Slot | Meaning | In / out |
|---|---|---|
| 0 | BETTER: the last group's "better than the best" mask | out |
| 1 | SCALED_U: the last decode's `STEP * byte_u` | out |
| 2 | SCORE: the last group's scores | out |
| 3 | URGENCY: the last group's urgency | out |
| 4 | THRESHOLD | in |
| 5 | AXIS_U | in |
| 6 | AXIS_W | in |
| 7 | W_FAR | in |
| 8 | INDEX: the group's index word per lane (u32) | in / out |
| 9 | RAW_BYTES: the last decode's 8 bytes (low half; upper half zero) | out |
| 10 | CAND_W: the current group's `w`; at the exit the group after the last | in / out |
| 11 | CAND_U: likewise for `u` | in / out |
| 12 | PENALTY: the last group's penalties | out |
| 13 | SCALE: the scale pair as `P4` | out |
| 14 | DESIRE_U: the desired-u pair as `P4` | out |
| 16 | REACH | in |
| 17 | BIAS | in |
| 18 | SHAPE | in |
| 19 | K_W | in |
| 20 | STEP (4 lanes) | in |
| 21 | BEST: the best score per lane | in / out |
| 22 | SIDE_U | in |
| 23 | W_NEAR | in |
| 24 | GAIN | in |
| 25 | SIDE_W | in |
| 26 | K_U | in |
| 27 | LANE_MASK (bits) | in |
| 28 | BEST_INDEX: the best score's index word per lane | in / out |
| 29 | OFFSET | in |
| 30 | INDEX_STEP (u32) | in |
| 31 | ZERO (must be all zero) | in |

Slot 15 and any slot not marked "out" are returned exactly as given.
