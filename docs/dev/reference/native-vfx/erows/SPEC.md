# Emitter rotation rows: behavioural spec

Once a frame, near the end of a particle emitter's update (NintendoWare vfx3), the game rebuilds three rows of rotation
and scale from three animated angles, an animated offset row, and a second copy of the emitter's matrix. The update
does this at one of two places, depending on how the frame's update ends; both places do exactly the same thing with
the same inputs, so one kernel serves both. One call of the kernel is one occurrence of the step for one emitter.

This file says what the step computes, precisely enough for identical bytes. `INTERFACE.md` gives the C interface
(`vfx_erows.h`); `HARNESS.md` says how a candidate is checked against the game's own routine.

## 0. Conventions

**Numbers.** Little-endian. "u64" is an unsigned 64-bit integer; addresses are u64 and address arithmetic is 64-bit.
Every float is IEEE binary32; a hex number written beside a float is its bit pattern. Fields may be unaligned.

**Raw words.** A copy moves bits as they are: no float operation, no flush, no NaN change, whatever the bytes hold.

**Vectors.** A row is four floats, lanes 0 to 3 in memory order, written `[a, b, c, d]`. An operation on two rows is
done lane by lane on all four lanes, the left row's lane the first operand. A row times a scalar `s` multiplies every
lane by `s`, the lane as the first operand. `+0` is the bit pattern 0 (positive zero). Lane `k` of a 3-float vector
`AB` is written `AB.k` (k = 0, 1, 2).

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

**The Arm's rules for these operations.** The caller guarantees the float control: round to nearest even, default-NaN
mode off, no alternate handling, no traps; flush-to-zero on or off (`fz`). `erows_arm.h` implements each operation
exactly as stated here, for every input:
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

## 1. The data

### 1.1 The emitter record (`emitter`)

The fields the step uses, by offset from the record's start:

| Offset | Size | Meaning |
|---|---|---|
| `+0x530` | u64 | the address of the scale `SC` (3 floats) |
| `+0x538` | u64 | the address of the angle base `AB` (3 floats, degrees) |
| `+0x540` | u64 | the address of the angle rate `AR` (3 floats) |
| `+0x548` | 3 floats | the angle factor `AK` |
| `+0x558` | u64 | the address of the offset base `OB` (3 floats) |
| `+0x560` | u64 | the address of the offset rate `OR` (3 floats) |
| `+0x568` | 3 floats | the offset factor `OK` |
| `+0xa80` | 64 bytes | written: the rotation rows and the offset row (section 3) |
| `+0xac0` | 64 bytes | the emitter's matrix, four rows, read as raw bytes |
| `+0xb00` | 64 bytes | written: the copy of the matrix |

The step reads the record's bytes `+0x530` to `+0x573` (the four bytes at `+0x554` are not used) and `+0xac0` to
`+0xaff`, and writes `+0xa80` to `+0xabf` and `+0xb00` to `+0xb3f`. Nothing else of the record is read or written.

### 1.2 The vectors

`SC`, `AB`, `AR`, `OB`, `OR` are 12 bytes each (three floats) at the addresses held in the record. They can lie
anywhere in guest memory, the game's read-only data included.

### 1.3 Constants

From the game's read-only data, always read from guest memory (the check changes them):
- the sine coefficients `SN[0..4]`: 5 floats at the address held in the 8-byte cell `EROWS_SINE_CELL`; the cosine
  coefficients `CS[0..4]`: 5 floats at the address held in the 8-byte cell `EROWS_COSINE_CELL` (the two cells are
  adjacent: 16 bytes from `EROWS_SINE_CELL`);
- the rows `P` (2 floats at `EROWS_ROW_P`), `Q` (2 floats at `EROWS_ROW_Q`), `C` (4 floats at `EROWS_ROW_C`) and `D`
  (4 floats at `EROWS_ROW_D`). In the game's data they hold signs and zeros that make the rows of 2.3 a rotation; the
  computation multiplies by them like any other float.

Fixed values of the computation (bit patterns): `RAD` = `0x3c8efa35` (the float nearest pi / 180); `INV` =
`0x3e22f983` (nearest 1 / (2 pi)); `TAU` = `0x40c90fdb` (nearest 2 pi); `HALF` = `0x3fc90fdb` (nearest pi / 2); `PI`
= `0x40490fdb` (nearest pi); `ONE` = `0x3f800000` (1.0). Their negations are the same bits with the sign set.

## 2. The computation

### 2.1 Angles and offset

For `k` = 0, 1, 2:
- the angle in degrees `deg.k = fused(AB.k, AK.k, AR.k)` (the base plus the factor times the rate, one rounding);
- the angle in radians `ang.k = deg.k * RAD`;
- the offset `T.k = fused(OB.k, OK.k, OR.k)`.

### 2.2 Sine and cosine

For each angle `x = ang.k` (k = 0, 1, 2) the step computes `sin.k` and `cos.k` this way (it computes a fourth lane
from `x = +0` too; nothing of it is used):

1. Reduction to [-pi, pi]: `n = even(x * INV)`; `y = fused(x, -TAU, n)` (that is `x - TAU * n` with one rounding,
   the addend `x` first and the negated `TAU` as the first factor).
2. Reflection into [-pi/2, pi/2]: `g = (y > HALF)`; `y1 = g ? (PI - y) : y`. Then `l = (-HALF > y1)`;
   `y2 = l ? (-PI - y1) : y1`. The sign of the cosine is positive when neither `g` nor `l` holds, else negative.
   (Both differences are computed in every case; only the choice uses them.)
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

### 2.3 The rotation rows

With `sin0..sin2`, `cos0..cos2` from 2.2 (lane 3 of each row below is computed and stored like the others):
- `G0 = [cos2, sin2, sin1, +0] * [cos1, cos1, P.0, P.1]` (lane by lane, the first row's lane the first operand);
- `K = [sin1, sin1, cos1, +0] * [cos2, sin2, Q.0, Q.1]`;
- `J = [sin2, cos2, +0, +0]`;
- `G1 = (K * sin0) + ((J * cos0) * C)`: per lane `j`, `(K.j * sin0) + ((J.j * cos0) * C.j)`, the left sum operand
  first;
- `G2 = (K * cos0) + ((J * sin0) * D)`, the same way.

The scaled rows: `R0 = G0 * SC.0`, `R1 = G1 * SC.1`, `R2 = G2 * SC.2` (each lane times the scalar).

Zeros keep their signs through these products: for example lane 3 of `R0` is `(+0 * P.1) * SC.0`, a zero whose sign
follows `P.1` and `SC.0` (or a NaN when one of them is a NaN or an infinity).

## 3. The results

Every byte of the two written ranges is written:

| Record offset | Bytes | Contents |
|---|---|---|
| `+0xa80` | 16 | row `R0` |
| `+0xa90` | 16 | row `R1` |
| `+0xaa0` | 16 | row `R2` |
| `+0xab0` | 16 | `[T.0, T.1, T.2, +0]` |
| `+0xb00` | 64 | the 64 bytes at `+0xac0`, copied raw |

The float results are those of section 2 for the call's `fz`. Every input is read as it was when the call began: the
call is declined when a written range meets a range it reads (`INTERFACE.md`), so the order of the writes does not
matter.

## 4. The float status

The kernel reports no float status. Longshot runs the game with a lift that raises none of the Arm's cumulative status
flags, so a kernel is told every flag is already set, and its answer leaves the guest's status as it was. No decline in
this step depends on a flag. (For the record: the operations above raise Invalid, Overflow, Underflow, Inexact and
Input Denormal as the Arm defines them; the comparisons raise Invalid for a signalling NaN. The check counts where the
Arm's status differs from the answered run's on an information line.)

## 5. What is not part of the call

Before the step the update has already run the emitter's modules and, on one of its two ways, one more call of its
own; after it, the update reads the timer and calls the profiler hooks. Those are the game's code and run as they
are. The step's own temporaries are not results: the rest of the update sets everything it reads (`INTERFACE.md`). A
kernel computes the bytes of section 3 and nothing else.

## Required flush-to-zero decline

Under flush-to-zero the Arm gives signed zero for an exact result whose magnitude lies in [2^-126 - 2^-150, 2^-126). Main rounds that result to the signed smallest normal single. Decline before either guest write if any executed product or fused calculation reaches this interval. This includes the fused degrees and offsets, radians, trigonometric products and polynomial steps, and the construction and scaling of every row lane. The lower endpoint belongs to the class, as does an exact value arbitrarily close to the upper endpoint from below.
