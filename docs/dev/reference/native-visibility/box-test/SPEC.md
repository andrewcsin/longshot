# The box-against-view test: behavioural spec

One routine of the game's render calculation: for each model the visibility job asks whether the model's world box can
be seen through the current view's culling volume (a box around the view's reach and up to a few planes, normally the
six planes of the camera's view frustum). This file says what the routine computes, precisely enough for the identical
answer and identical float status flags. `INTERFACE.md` gives the C interface (`visibility_kernels.h`), `HARNESS.md` how
a candidate is checked against the game's own routine.

What a caller of the routine can observe, and so all a kernel has to produce: its return value (0 or 1) and the float
status bits it raises. It writes no memory.

## 0. Conventions

**Numbers.** Every float is IEEE binary32. `0x...` values written next to a float are its bit pattern.

**Vectors.** A vector is four floats, lanes 0 to 3 in memory order (`x, y, z, w`). Every lane takes part in this
routine: lane 3 is compared, multiplied and added like the others (section 3), so its value changes the answer.

**One operation = one Arm single-precision operation.** Addition and multiplication: the exact result rounded once to
binary32, round to nearest even. No fused operations. Grouping is exactly as written: `(a + b) + c` is two additions in
that order. The float control the routine runs under (guaranteed by the caller): round to nearest, default-NaN mode off,
no alternate handling, no traps; flush-to-zero on or off (`fz`).

**The Arm rules for an operation** (the Arm manual's FPAdd, FPMul, FPCompare, FPRound):
- *Flush to zero on input* (`fz` = 1 only): every operand that is a nonzero subnormal is replaced by a zero of its sign
  before anything else, and raises Input Denormal (IDC). This holds for every operation: the comparisons too.
- *NaN operands:* if an operand is a signalling NaN (exponent all ones, fraction nonzero, bit 22 clear), the result is
  that NaN with bit 22 set, and Invalid (IOC) is raised; otherwise a quiet NaN operand is passed on. Which of two NaN
  operands is passed on does not matter here: no float this routine computes is stored or returned, only compared.
- *Invalid:* `inf + -inf` (either order), `0 * inf` (either order): a NaN, IOC.
- Infinities and zeros as IEEE: a product's sign is the XOR of the signs; a sum of two zeros is `+0` unless both are
  `-0`; an exact cancellation `x + (-x)` gives `+0`.
- A nonzero exact result is tiny when its magnitude **before rounding** is below `2^-126`.
  With `fz = 1`, deliver zero with the exact result's sign and raise Underflow (UFC). With `fz = 0`, round to the
  nearest binary32 value, ties to even, and raise UFC if that rounding is inexact. The rounded result can be a
  signed zero, a subnormal, or the minimum normal of the same sign. A tiny result that rounds up in magnitude to
  `2^-126` therefore raises UFC in both modes. Only `fz = 0` delivers that minimum normal.
- Overflow (OFC) accompanies a result whose rounded exponent exceeds the largest finite exponent. The result is
  infinity of the same sign. The kernel returns bit 4 clear. The hook's FPSR policy is in [INTERFACE.md](INTERFACE.md).

**The flush boundary class (declined).** Longshot's lift, which the translated code runs, does not flush as the Arm
does at one boundary. The Arm decides flush-to-zero on the exact value, before rounding (the rule above); the lift
rounds first and flushes only a result that is subnormal once rounded. They differ for an operation, under `fz` = 1,
whose exact value is nonzero with a magnitude in `[2^-126 - 2^-150, 2^-126)`: below the smallest normal, but rounding
(to nearest, ties to even) up to it. There the Arm's result is a zero of the value's sign and the lift's is `2^-126`
of that sign. With `fz` = 0 both give `2^-126`. In this routine only a product of 3.2 can meet the class: its two
factors are zeros or normal floats after the flush, and two normal floats whose product is this small exist (for
example `2^-126` times `1 - 2^-24`, exactly the interval's lower end). A sum of two floats cannot (its exact value is a
multiple of `2^-149`, and the interval holds none), and a comparison does not round. Since `t`'s sign decides the
answer, such a product can change it (a lone product of `+0` against `+2^-126` decides `t > 0` when the rest of `t` is
zero). A call in which a product of a plane the routine computes (section 3, every plane up to the one that ends the
routine) meets the class under `fz` = 1 is not answered: the kernel declines it (INTERFACE.md, `VIS_BOX_BOUNDARY`) and
the translated code gives the lift's answer.

**Status bits** (the guest's float status register): IOC bit 0, DZC bit 1, OFC bit 2, UFC bit 3, IXC bit 4, IDC bit 7.
The kernel reports exactly the OR of IOC, OFC, UFC and IDC raised along the path taken. No operation here raises DZC.
All other bits in the reported word are zero. Flags accumulate across the performed operations. An early exit
excludes all flags that a later operation would have raised.

**Comparisons.** Two kinds occur.
- *Signalling ordered comparisons* (`a > b` in 2, `p >= 0` in 3.1): operands flushed first as above (IDC); if either
  operand is a NaN, quiet or signalling, the comparison is false and raises IOC; otherwise the IEEE comparison, with
  `+0 == -0` (so `-0 >= 0` is true, and with `fz` = 1 a negative subnormal flushed to `-0` is `>= 0`). No other flag.
- *The quiet comparison* (`t > 0` in 3.3): a NaN gives "unordered", which is not greater; a signalling NaN would raise
  IOC and a subnormal with `fz` = 1 would be flushed with IDC, but `t` is the result of an addition, so it is never a
  signalling NaN and, with `fz` = 1, never subnormal: this comparison raises nothing.

## 1. The data

Guest memory, little-endian. Offsets are from the start of each object. "i32" and "u32" are signed and unsigned 32-bit
integers, "f32" a float, "vec" four floats (16 bytes).

1.1 **The culling volume** (the routine's 1st argument):

| Offset | Type | Meaning |
|---|---|---|
| +0x00 | vec | the volume box's minimum corner `Vmin` |
| +0x10 | vec | the volume box's maximum corner `Vmax` |
| +0x20 + 32 i | vec | plane `i`'s normal `P_i` (four lanes) |
| +0x30 + 32 i | f32 | plane `i`'s distance `d_i` |
| +0xe0 | i32 | the plane count `n` |
| +0xe4 | u32 | the box word: nonzero when the volume's box is to be tested |

The volume has room for six planes (`i` = 0 to 5). The routine reads plane `i` for every `i` below the count, with no
limit: with a count above 6 it reads on past +0xe0 into whatever follows (plane 6's normal lies over the count and the
box word themselves: lanes 0 and 1 of `P_6` are those two integers' bits read as floats). Bytes +0x34 to +0x3f of each
32-byte plane block are not read. Use unsigned 64-bit byte offsets throughout. For each plane reached, its read
range is `[0x20 + 32*i, 0x34 + 32*i)`, with the product and both sums in that width even for the largest count.

1.2 **The model's box** (2nd argument): `Bmin` (vec) at +0x00 and `Bmax` (vec) at +0x10, its minimum and maximum
corners (lane 3 included: it is whatever the caller put there).

Nothing else is read, and nothing is written.

## 2. The volume's box

If the box word is nonzero:

1. For each lane `k` = 0 to 3 (all four are always compared): `Vmin[k] > Bmax[k]`, a signalling ordered comparison.
   If it is true for at least one lane, the answer is **0** (the model lies wholly beyond the volume's box on that axis)
   and the routine ends: nothing of step 2 or section 3 is performed.
2. Otherwise, for each lane `k` = 0 to 3 (all four): `Bmin[k] > Vmax[k]`. If true for at least one lane, the answer is
   **0** and the routine ends.

If the box word is zero, neither step is performed (no flag, no read of `Vmin`, `Vmax`; the model's box is read only in
section 3).

## 3. The planes

Read the count `n` (signed). If `n < 1`, the answer is **1** and the routine ends (no plane is read).

Otherwise, for `i` = 0, 1, 2, ... (one plane after the other, in that order), with `P = P_i` and `d = d_i`:

3.1 **The corner on the plane's negative side.** For each lane `k` = 0 to 3: `g_k = (P[k] >= 0)`, a signalling ordered
comparison against zero (so a NaN lane gives false and IOC; with `fz` = 1 a subnormal lane is flushed first, with IDC,
and then compares as a zero: true). The corner `C[k]` is `Bmin[k]` when `g_k` is true and `Bmax[k]` when it is false:
the box's value itself, bit for bit (no operation, no flush, no flag in the choice).

3.2 **The plane's value at that corner.**

For each lane, `q_k = P[k] * C[k]`. The plane value is `t = ((q_2 + q_0) + (q_3 + q_1)) + d`.
Round each of the four products separately, each pair sum separately, then the sum of the pairs and the final sum
with the distance. This grouping determines both the sign of `t` and the status bits under the rules in section 0.
Under `fz` = 1, a product whose exact value lies in the flush boundary class (section 0) ends the call with a decline
(`VIS_BOX_BOUNDARY`), whatever the rest of the plane gives.

3.3 **The plane's verdict.** If `t > 0` (the quiet comparison; a NaN `t` is not greater), the whole box lies on the
plane's positive (outer) side: the answer is **0** and the routine ends; no later plane is read or computed.

Otherwise (`t <= 0`, including `t = -0`, `+0`, or `t` a NaN): if `i` was the last plane (`i = n - 1`), the answer is
**1** and the routine ends; else go on with plane `i + 1`.

So: the answer is 0 when the volume's box is tested and the model's box misses it, or when some plane among the first
`n` has `t > 0` (then the planes after the first such one are not computed); otherwise 1. Every operation of every
plane up to and including the one that ends the routine is performed, all four lanes of 3.1 and 3.2 included, and
raises its status bits.

## 4. What a kernel returns

- The answer (0 or 1); or, under `fz` = 1, the `VIS_BOX_BOUNDARY` decline when a product of a computed plane meets
  the flush boundary class (section 0).
- The status word includes IOC and IDC from the comparisons in sections 2 and 3.1, plus IOC, OFC, UFC and IDC from
  the arithmetic in 3.2, whenever the performed operations raise them. Bit 4 is clear. The quiet comparison in 3.3
  raises nothing.
- Which memory the routine reads, in its order, for the range rule of `INTERFACE.md`: the box word (+0xe4, 4 bytes);
  when it is nonzero, the two corners step 1 of section 2 compares, `Vmin` (+0x00, 16 bytes) and the model's `Bmax`
  (+0x10, 16 bytes), and then, only when step 1 keeps the box, the two step 2 compares, the model's `Bmin` (+0x00,
  16 bytes) and `Vmax` (+0x10, 16 bytes); the count (+0xe0, 4 bytes), only when the box word is zero or section 2 keeps
  the box; when the count is 1 or more, the model's box (32 bytes); and, for each plane `i` it computes (the first, and
  each one after a plane with `t <= 0`), the 20 bytes from +0x20 + 32 i (`P_i` and `d_i`). Nothing else: a culled
  step reads no later corner and not the count, and a count below 1 reads no plane and nothing of the model's box in
  section 3.

**Worked example** (`fz` = 0, box word 0, `n` = 1). `P_0 = (0.6, -0.8, 0, 0)`, `d_0 = -10`, `Bmin = (1, 2, 3, 0)`,
`Bmax = (4, 5, 6, 0)`. The selected corner is `(1, 5, 3, 0)`. The two pair sums are the binary32 value of `0.6` and
exactly `-4`. Their rounded sum plus the distance is negative. This last plane admits the box, so the answer is 1.
Only Inexact is raised and the reported status word is zero.
