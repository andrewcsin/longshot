# Particle emitter update: behavioural spec

One step of the game's particle effects (NintendoWare vfx3), run once a frame for each emitter that draws: it hands
the frame's particle data to its buffers and fills the emitter's draw constants. In order, it publishes one word,
copies the changed ranges of up to three particle arrays into this frame's slot of their buffers, keeps per-slot
"marks" of which particles changed, and, when the emitter draws with them, fills a 0x1d0-byte block of draw constants
for the slot: two copies of the emitter set's matrices, a rotation-and-scale built from three animated angles, the set's
matrix times those rows, and a few colours and words. After that the routine calls the emitter's modules through their
tables; that part stays the game's code and is not specified here (section 4).

This file says what the call computes, precisely enough for identical bytes. `INTERFACE.md` gives the C interface
(`vfx_pemit.h`); `HARNESS.md` says how a candidate is checked against the game's own routine.

## 0. Conventions

**Numbers.** Little-endian. "i32", "u32", "u64" are signed and unsigned integers; integer arithmetic on addresses is
64-bit and wraps. Every float is IEEE binary32; a hex number written beside a float is its bit pattern.

**Raw words.** Many block entries are copies of 4-byte words read from memory. A copy moves the bits as they are: no
float operation, no flush, no NaN change, whatever the word holds.

**Vectors.** A row is four floats, lanes 0 to 3 in memory order, written `[a, b, c, d]`. An operation on rows is done
lane by lane on all four lanes; a row times a scalar `s` multiplies every lane by the same `s`, the lane as the first
operand. `+0` below is the bit pattern 0 (positive zero).

**One operation = one Arm single-precision operation**, with the operands in the order written (the first operand is
the left one; it decides which NaN comes out). The operations used:

| Written | Operation | The Arm's definition |
|---|---|---|
| `a + b`, `a - b`, `a * b` | sum, difference, product, each rounded once | FPAdd, FPSub, FPMul |
| `fused(a, b, c)` | `a + b * c` with ONE rounding; `a` is the addend, `b` the first factor | FPMulAdd(a, b, c) |
| `even(a)` | the integer nearest `a`, ties to even, as a float (sign kept: `even(-0.3)` is `-0`) | FPRoundInt |
| `a > b` | true or false | FPCompareGT |
| `-a` | the sign bit flipped (also of a NaN; no flush, no rounding) | FPNeg |

Grouping is exactly as written. Nothing else is fused: `a + b * c` without `fused` is a product, rounded, then a sum.

**The Arm's rules for these operations** (the float control the routine runs under, guaranteed by the caller: round to
nearest even, default-NaN mode off, no alternate handling, no traps; flush-to-zero on or off, `fz`). `pemit_arm.h`
implements each operation exactly as stated here, for every input:
- *Flush to zero on input* (`fz` = 1 only): every operand of every operation but `-a` that is a nonzero subnormal reads
  as a zero of its sign, before anything else (comparisons and `even` included).
- *NaNs, two operands:* if an operand is a signalling NaN (exponent all ones, fraction nonzero, fraction bit 22 clear),
  the result is the first such operand with bit 22 set; else, if an operand is a quiet NaN, the first such operand as
  it is.
- *NaNs, `fused(a, b, c)`:* the first signalling NaN in the order `a`, `b`, `c`, quieted; else, if `a` is a quiet NaN
  and the product is an infinity times a zero (either order), the default NaN `0x7fc00000`; else the first quiet NaN in
  the order `a`, `b`, `c`.
- *Invalid:* infinity minus infinity (a sum of opposite infinities), zero times infinity, and in `fused` an infinite
  addend with an infinite product of the other sign: the default NaN `0x7fc00000`.
- Infinities and zeros as IEEE: a product's sign is the XOR of the signs; a sum of two zeros is `+0` unless both are
  `-0`; an exact cancellation gives `+0`. In `fused`, an addend zero and a product zero of the same sign give that
  zero; of opposite signs, `+0`.
- *Rounding:* the exact result rounded once to binary32, to nearest even. A nonzero exact result of magnitude below
  `2^-126` (tiny, judged BEFORE rounding) is, with `fz` = 1, a zero of its sign; with `fz` = 0, the nearest subnormal.
  A result past the largest float after rounding is an infinity of its sign.
- *`even(a)`:* a NaN gives the NaN (a signalling one quieted); infinities and zeros are themselves.
- *`a > b`:* false when either operand is a NaN; `+0` and `-0` are equal.

**0.3 The float status.** The lift leaves the Arm's ordinary cumulative floating-point exception flags alone. The
kernel treats them as already set and leaves the guest status as it was. Invalid, Overflow, Underflow, Inexact and
Input Denormal can rise on the Arm. The check counts those differences separately. The saturation flag (FPSR.QC)
is preserved by the lift and must agree. This update has no saturating arithmetic and leaves it unchanged.

**0.4 Flush-to-zero at the normal boundary.** Under flush-to-zero the Arm flushes an exact finite result with
magnitude in `[2^-126 - 2^-150, 2^-126)` to signed zero. The lift rounds this interval to the smallest normal
before flushing, so a call with such an intermediate must decline with `PEMIT_VALUE`, even if subsequent
arithmetic would make the outputs agree. This applies throughout the draw calculation, including fused angle or
offset formation, products and fused steps in the draw rows and set transform. The sums of two binary32
operands can only be multiples of `2^-149`, so a sum cannot land in that interval. Rounding to an integer and
comparison cannot produce a tiny nonzero floating-point result. With gradual underflow, compute the usual
binary32 result.

## 1. The data

### 1.1 The emitter record (`emitter`)

The fields the call reads, by offset from the record's start. Flags are bytes compared with 1; addresses are u64.

| Offset | Size | Meaning |
|---|---|---|
| `+0x20` | i32 | the marks mode: the marks path (2.2) runs when it is 1 |
| `+0xd0` | i32 | the element count of the third array (2.3) |
| `+0xd4`, `+0xd8` | 4 + 4 | two words, copied into the block |
| `+0xdc`, `+0xe0`, `+0xe4` | 4 each | three colour words, copied into the block |
| `+0xe8` | 4 | the published word |
| `+0x108` | u64 | where the published word goes (0: nowhere) |
| `+0x110` | 3 x i32 | the lowest marks, one a slot |
| `+0x11c` | 3 x i32 | the highest marks, one a slot |
| `+0x128` | u64 | the first array's source |
| `+0x140`, `+0x144` | u32, u32 | the first array's dirty range: first byte, end byte |
| `+0x1b8` | byte | the first array's flag |
| `+0x1c0`, `+0x1d8` | u64, u64 | the first array's buffer: bytes a slot, base |
| `+0x1f8` | u64 | the second array's source |
| `+0x200` | u64 | the second array's whole length in bytes |
| `+0x208` | u64 | the second array's element size in bytes |
| `+0x218`, `+0x21c` | i32, i32 | the new lowest and highest mark |
| `+0x220` | i32 | the second array's copy mode: whole when at most 1, marked range otherwise |
| `+0x288` | byte | the second array's flag |
| `+0x290`, `+0x2a8` | u64, u64 | the second array's buffer: bytes a slot, base |
| `+0x2c8` | u64 | the third array's source |
| `+0x2e0` | byte | the third array's flag |
| `+0x2e8`, `+0x300` | u64, u64 | the third array's buffer: bytes a slot, base |
| `+0x4f0` | byte | the draw-constants flag |
| `+0x508`, `+0x520` | u64, u64 | the block's base and its bytes a slot |
| `+0x530` | u64 | the address of the scale `SC` (3 floats) |
| `+0x538`, `+0x540` | u64, u64 | the addresses of the angle base `AB` and the angle rate `AR` (3 floats each) |
| `+0x548` | 3 floats | the angle factor `AK` |
| `+0x558`, `+0x560` | u64, u64 | the addresses of the offset base `OB` and the offset rate `OR` (3 floats each) |
| `+0x568` | 3 floats | the offset factor `OK` |

The fields read all lie in the record's first `0x574` bytes (a kernel may read the record as its first `0x578` bytes).
The marks are the only fields of the record the call writes.

### 1.2 The particle system (`system`)

| Offset | Size | Meaning |
|---|---|---|
| `+0x568` | i32 | the mark count (read on the marks path only) |
| `+0xea0` | 16 bytes read, 12 used | three colour words, copied into the block |

### 1.3 The emitter set (`set`)

| Offset | Size | Meaning |
|---|---|---|
| `+0x70` | 4 rows | the set's matrix: rows `M0`, `M1`, `M2`, `M3` (4 floats each) |
| `+0x270` | 4 rows | a second matrix, copied (rows `N0`..`N3`) |
| `+0x2b0` | 16 bytes read, 12 used | three words, copied |
| `+0x300` | 16 bytes read, 12 used | three words, copied |
| `+0x320` | 16 bytes | four words, copied |
| `+0x330` | 16 bytes read, 12 used | three words, copied |

### 1.4 Memory: reads, writes, overlaps

A call reads, on the paths it takes (2 and 3 say which): the emitter record; the mark count; the three arrays' source
ranges of the copies it makes; and for the draw constants the system's `+0xea0` (16 bytes), the set's `+0x70` (64),
`+0x270` (80), `+0x300` (16) and `+0x320` (32 bytes), the five vectors `SC`, `AB`, `AR`, `OB`, `OR` (12 bytes each),
the two coefficient cells and the two coefficient tables (20 bytes each), and the four constant rows (1.5).

It writes: the published word (4 bytes), the copies' destination ranges, the marks (24 bytes of the record), the block
(`0x1d0` bytes). A copy of zero bytes reads and writes nothing.

Use half-open byte ranges. The routine uses its own stack frame (`frame`, `0x150` bytes) for temporaries. Decline
with `PEMIT_ALIAS` if any input or output touches this frame, if two outputs overlap, or if an output overlaps an
input. This includes a copy onto its own source. There are two exceptions to the output-input rule.

- The marks result may overlap the emitter record from which the marks are computed (2.2). The marks result
  must still be disjoint from every independent input, including active copy sources.
- The published word may intersect the source of one active copy when the intersecting bytes are used only as
  that copy's payload. No byte of the word may touch a second active copy source, a non-copy input or another
  output. Any intersection with the one source is allowed, including when only part of the word is copied. A word
  wholly outside a dirty interval has no overlap with that interval. A disabled or empty copy has no active source.

In play the time word lives in the first channel's storage, inside the first copy's dirty interval. The publication
changes the payload only. It leaves the copy's addresses, length and all inputs to the rest of the calculation
independent. Compute the plan from the entry data, validate every active read and write, publish the word, and read
the copy's payload when applying the plan. The same rule applies if the one reader is a later copy.

Every written range, including the marks, must be accepted by `store` (mapped and outside the game image), else
`PEMIT_STORE`. Every read range must be accepted by `range`, else `PEMIT_RANGE`. A decline leaves all guest
memory untouched. If the marks overlap another input, the updates before the marked copy and the reset after it
can be observed separately, so the combined final marks result is insufficient. If a copy overlaps its own source,
the copy routine's internal access order may matter. Those cases stay on the lifted path.

### 1.5 Constants

From the game's read-only data, always read from guest memory (the check changes them):
- the sine coefficients `SN[0..4]`: 5 floats at the address held in the 8-byte cell `PEMIT_SINE_CELL`; the cosine
  coefficients `CS[0..4]`: 5 floats at the address held in `PEMIT_COSINE_CELL`;
- the rows `P` (2 floats at `PEMIT_ROW_P`), `Q` (2 floats at `PEMIT_ROW_Q`), `C` (4 floats at `PEMIT_ROW_C`) and `D`
  (4 floats at `PEMIT_ROW_D`). In the game's data they hold signs and zeros that make the rows of 3.4 a rotation.

Fixed values of the computation (bit patterns): `RAD` = `0x3c8efa35` (the float nearest pi / 180); `INV` =
`0x3e22f983` (nearest 1 / (2 pi)); `TAU` = `0x40c90fdb` (nearest 2 pi); `HALF` = `0x3fc90fdb` (nearest pi / 2); `PI` =
`0x40490fdb` (nearest pi); `ONE` = `0x3f800000` (1.0). Their negations are the same bits with the sign set.

## 2. The buffer update

`slot` is the call's slot, a signed 32-bit integer, sign-extended to 64 bits wherever it multiplies an address.
Field names below are those of 1.1. The steps run in this order; a step's condition is read when it is reached.

### 2.1 The published word and the first array

When the first array's flag is 1:
- if the word's address is not 0, the 4 bytes at `+0xe8` are stored there (a raw word);
- with `first` and `end` the dirty range (u32): when `end > first` (unsigned), copy `end - first` bytes from
  `source1 + first` to `base1 + bytes1 * slot + first` (`first` zero-extended).

### 2.2 The marks and the second array

When the marks mode is 1 and the second array's flag is 1:
- read the mark count `n` (i32). The marks are three entries a side, so the call is declined (`SLOT`) when `n > 3`
  or `slot` is outside 0..2.
- for each `i` from 0 to `n - 1` (none when `n < 1`): the lowest mark `i` becomes the smaller of the new lowest
  mark and it (signed); the highest mark `i` becomes the larger of it and the new highest mark (signed).
- the destination base is `base2 + bytes2 * slot`. When the copy mode is at most 1 (signed): copy the whole
  length (`+0x200`, u64) from `source2` to the base. Otherwise, with `lo` and `hi` the slot's lowest and highest
  marks after the update: when `hi >= lo` (signed), with `size` the element size, `off = size * lo` (`lo`
  sign-extended, 64-bit product) and `count = (hi - lo + 1)` computed in 32 bits and zero-extended, copy
  `size * count` bytes from `source2 + off` to the base plus `off`. When `hi < lo`, no copy.
- the slot's lowest mark becomes `0x7fffffff` and its highest mark `-1`.

The marks written are the six i32 at `+0x110` as these steps leave them (unchanged entries included).

### 2.3 The third array

When the third array's flag is 1 and its element count `k` (i32) is at least 1: copy `16 * k` bytes from
`source3` to `base3 + bytes3 * slot`.

### 2.4 The draw constants

When the draw-constants flag is 1: the block at `block base + block bytes * slot` is filled as section 3 says.

The caller stores the results in the order word, first copy, final marks, second copy, third copy, block. The marks
can be published as a single result because their intermediate values only determine the second copy's range.
Each copy reads its payload at this point in that order. If it intersects the word, it copies the newly published
bytes at the intersection and the entry bytes everywhere else.

## 3. The draw constants

### 3.1 Inputs

`AB`, `AR`, `OB`, `OR`, `SC` are the 3-float vectors at the addresses in the record; `AK` and `OK` the record's
3-float factors; `M0`..`M3` the set's matrix rows; `SN`, `CS`, `P`, `Q`, `C`, `D` the constants of 1.5. Lane `k` of a
3-vector is written `AB.k` (k = 0, 1, 2).

### 3.2 Angles and offset

For `k` = 0, 1, 2:
- the angle in degrees `deg.k = fused(AB.k, AK.k, AR.k)` (the base plus the factor times the rate, one rounding);
- the angle in radians `ang.k = deg.k * RAD`;
- the offset `T.k = fused(OB.k, OK.k, OR.k)`.

### 3.3 Sine and cosine

For each angle `x = ang.k` (k = 0, 1, 2) the routine computes `sin.k` and `cos.k` this way (it computes a fourth lane
from `x = +0` too; nothing of it is used):

1. Reduction to [-pi, pi]: `n = even(x * INV)`; `y = fused(x, -TAU, n)` (that is `x - TAU * n` with one rounding,
   the addend `x` first and the negated `TAU` as the first factor).
2. Reflection into [-pi/2, pi/2]: `g = (y > HALF)`; `y1 = g ? (PI - y) : y`. Then `l = (-HALF > y1)`;
   `y2 = l ? (-PI - y1) : y1`. The sign of the cosine is positive when neither `g` nor `l` holds, else negative.
   (Both differences are computed in every case; only the select uses them.)
3. `z = y2 * y2`.
4. The sine polynomial, each step one `fused`:
   - `p = fused(SN[1], -z, SN[0])`
   - `p = fused(-SN[2], z, p)`
   - `p = fused(SN[3], z, p)`
   - `p = fused(-SN[4], z, p)`
   - `p = fused(ONE, z, p)`
   - `sin.k = y2 * p`
5. The cosine polynomial, the same shape with `CS`:
   - `c = fused(CS[1], -z, CS[0])`, then `fused(-CS[2], z, c)`, `fused(CS[3], z, c)`, `fused(-CS[4], z, c)`,
     `fused(ONE, z, c)`;
   - `cos.k = c` when the sign is positive, else `-c` (the sign bit flipped).

The negations `-z`, `-SN[2]`, `-SN[4]`, `-CS[2]`, `-CS[4]` flip sign bits only (a NaN keeps its payload with the other
sign). With NaN inputs the comparisons are false, so the sign is positive.

### 3.4 The rotation rows

With `sin0..sin2`, `cos0..cos2` from 3.3 (lane 3 of each row below is computed and stored like the others):
- `G0 = [cos2, sin2, sin1, +0] * [cos1, cos1, P.0, P.1]` (lane by lane, the first row's lane the first operand);
- `U0 = [cos1, cos1, sin1, +0] * [cos2, sin2, P.0, P.1]` (the same products with the first two lanes' operands
  the other way round: they differ only in which NaN comes out);
- `K = [sin1, sin1, cos1, +0] * [cos2, sin2, Q.0, Q.1]`;
- `J = [sin2, cos2, +0, +0]`;
- `G1 = (K * sin0) + ((J * cos0) * C)`: per lane `j`, `(K.j * sin0) + ((J.j * cos0) * C.j)`, the left sum operand
  first;
- `G2 = (K * cos0) + ((J * sin0) * D)`, the same way.

The scaled rows: `R0 = G0 * SC.0`, `R1 = G1 * SC.1`, `R2 = G2 * SC.2` (each lane times the scalar).

### 3.5 The rows through the set's matrix

For a row `r`: `X(r) = fused(fused(M0 * r.0, M1, r.1), M2, r.2)`, per lane `j`:
`fused(fused(M0.j * r.0, M1.j, r.1), M2.j, r.2)` (the first product rounded, then two fused steps with the matrix lane
as the first factor). Lane 3 included.

`E0 = X(R0)`, `E1 = X(R1)`, `E2 = X(R2)`, and `E3` has lanes 0 to 2 `M3.j + X(T).j` (with `T` as `[T.0, T.1, T.2]`;
the matrix row the first operand) and lane 3 `ONE`.

### 3.6 The block

Every byte of the `0x1d0` is written:

| Block offset | Bytes | Contents |
|---|---|---|
| `+0x00` | 64 | rows `E0`, `E1`, `E2`, `E3` |
| `+0x40` | 64 | the set's rows `M0`..`M3` copied, with the word at `+0x7c` replaced by `ONE` |
| `+0x80` | 64 | the set's rows `N0`..`N3` copied, with the word at `+0xbc` replaced by `ONE` |
| `+0xc0` | 64 | rows `R0`, `R1`, `R2`, then `[T.0, T.1, T.2, ONE]` |
| `+0x100` | 64 | rows `U0`, `G1`, `G2`, then `[T.0, T.1, T.2, ONE]` |
| `+0x140` | 12 + 4 | the set's 3 words at `+0x2b0`; the record's word `+0xe4` |
| `+0x150` | 12 + 4 | the scale `SC` (raw words); the record's word `+0xdc` |
| `+0x160` | 12 + 4 | the set's 3 words at `+0x300`; the record's word `+0xe0` |
| `+0x170` | 16 | the set's 4 words at `+0x320` |
| `+0x180` | 32 | eight `ONE` |
| `+0x1a0` | 8 + 8 | the record's words `+0xd4`, `+0xd8`; 8 zero bytes |
| `+0x1b0` | 12 + 4 | the set's 3 words at `+0x330`; 4 zero bytes |
| `+0x1c0` | 12 + 4 | the system's 3 words at `+0xea0`; 4 zero bytes |

The block's float results are those of 3.2 to 3.5 for the call's `fz`; everything else is a raw copy.

## 4. What is not part of the call

After the block, the routine builds a small context on its frame and calls the emitter's modules through their
tables, then a system callback; those calls are the game's code and run as they are (the kernel answers the part
before them). The routine's frame temporaries, its registers and its condition flags are not results: the rest of
the routine sets everything it reads (`INTERFACE.md`). A kernel computes the bytes of section 2 and 3 and nothing else.

## Required flush-to-zero decline

With flush-to-zero enabled, decline the whole call if the exact magnitude of any degree or offset fused calculation, trigonometric product or polynomial fused step, scaled or unscaled rotation-row product, or set-matrix product or fused accumulation is in [2^-126 - 2^-150, 2^-126). The lower endpoint rounds to the smallest normal single under ties-to-even. The Arm flushes before rounding here and main rounds first. Either sign requires an untouched decline, even if a later operation hides the difference.
