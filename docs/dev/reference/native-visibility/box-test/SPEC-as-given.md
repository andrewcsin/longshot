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
- *Rounding (FPRound):* an exact nonzero result of magnitude below `2^-126` (tiny, judged BEFORE rounding) is, with
  `fz` = 1, a zero of its sign with Underflow (UFC); with `fz` = 0 it is rounded to the nearest subnormal, with UFC
  when that rounding is inexact. A result past the largest float after rounding is an infinity of its sign with
  Overflow (OFC).
- Inexact (IXC) is raised by every inexact result, but the caller only calls a kernel when IXC is already set in the
  guest's float status, so it need not be reported.

**Status bits** (the guest's float status register): IOC bit 0, DZC bit 1, OFC bit 2, UFC bit 3, IXC bit 4, IDC bit 7.
The routine's status result is the OR of the bits raised by every operation it performs on the way it takes (an
operation not performed raises nothing). Their order does not matter (the bits are sticky), only which operations are
performed and on which operands. Section 3 says exactly which are performed.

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
32-byte plane block are not read.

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

```
q_k = P[k] * C[k]          for k = 0, 1, 2, 3   (four multiplications, lane 3 included)
a   = q_2 + q_0
b   = q_3 + q_1
s   = a + b
t   = s + d
```

Each line is one rounded operation per result, in exactly this grouping (it decides the bits of `t`, and so its sign
and which status bits are raised): lanes 2 and 0 are summed first, lanes 3 and 1 second, then those two sums, then the
distance. The multiplications and additions follow section 0 (flush with IDC, IOC, UFC, OFC).

3.3 **The plane's verdict.** If `t > 0` (the quiet comparison; a NaN `t` is not greater), the whole box lies on the
plane's positive (outer) side: the answer is **0** and the routine ends; no later plane is read or computed.

Otherwise (`t <= 0`, including `t = -0`, `+0`, or `t` a NaN): if `i` was the last plane (`i = n - 1`), the answer is
**1** and the routine ends; else go on with plane `i + 1`.

So: the answer is 0 when the volume's box is tested and the model's box misses it, or when some plane among the first
`n` has `t > 0` (then the planes after the first such one are not computed); otherwise 1. Every operation of every
plane up to and including the one that ends the routine is performed, all four lanes of 3.1 and 3.2 included, and
raises its status bits.

## 4. What a kernel returns

- The answer (0 or 1).
- The status bits: the OR of what every performed operation raised: the comparisons of section 2 (IOC, IDC), the
  comparisons of 3.1 (IOC, IDC), the multiplications and additions of 3.2 (IOC, OFC, UFC, IDC; IXC need not be
  reported). The quiet comparison of 3.3 raises nothing.
- Which memory the routine reads, for the range rule of `INTERFACE.md`: the box word (+0xe4, 4 bytes); when it is
  nonzero `Vmin` and `Vmax` (+0x00, 32 bytes) and the model's box; the count (+0xe0, 4 bytes); and, when the planes are
  tested, the model's box and, for each plane `i` it computes, the 20 bytes from +0x20 + 32 i (`P_i` and `d_i`).

**Worked example** (`fz` = 0, box word 0, `n` = 1). `P_0 = (0.6, -0.8, 0, 0)`, `d_0 = -10`, `Bmin = (1, 2, 3, 0)`,
`Bmax = (4, 5, 6, 0)`. `g = (true, false, true, true)`, so `C = (1, 5, 3, 0)`; `q = (0x3f19999a, 0xc0800000, +0, +0)`
(0.6 times 1; -0.8 times 5 rounds to exactly -4); `a = q_2 + q_0 = 0x3f19999a`, `b = q_3 + q_1 = 0xc0800000`,
`s = a + b = 0xc059999a` (-3.4000001), `t = s + -10 = 0xc1566666` (-13.4). `t > 0` is false and plane 0 was the last:
the answer is 1; status: IXC only (nothing to report).
