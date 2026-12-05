# Bone records to matrices: what the kernel computes

One routine of the game's skeletal animation library (NintendoWare g3d's layout, by its data): it turns a pose's
blended bone records into local bone records, each holding a 3x4 rotation matrix, the bone's scale and translation and
its transform flags. This file says what it computes, precisely enough for identical bytes; `INTERFACE.md` gives the C
interface (the entry point, which argument carries what, when a call is declined); `HARNESS.md` says how a candidate is
checked against the game's own routine.

Every value is a little-endian read or write of its width at its byte address; no address (`pose`, `records`, `out`)
has any alignment. "Float" is IEEE-754 binary32. A *lane* is one float of a 16-byte row of four floats,
lanes 0 to 3 at +0, +4, +8, +12. `-0` is the negative zero; `+0` the positive one (all bits clear).

## 1. The data

### 1.1 The pose header (at `pose`)

| Offset | Type | Meaning |
|---|---|---|
| +0x00 | u64 | `records`: the guest address of input record 0 |
| +0x0a | u16 | `count`: the number of records |
| +0x0c | u8 | `mode`: bits 1 and 2 choose the way (below); the other bits mean nothing here |

Bytes +0x08, +0x09 and +0x0d on are not read.

- `mode & 6` nonzero: the **quaternion way** (section 4): the rotation is a quaternion.
- `mode & 6` zero: the **two-row way** (section 3): the rotation is given by two blended matrix rows. **This is the
  way the game takes**: its animation blend leaves rows, not quaternions, so nearly every call in play is a two-row
  call. A kernel that does only the quaternion way does nothing in play.

### 1.2 An input record (80 bytes, record `i` at `records + 80 i`)

| Offset | Meaning |
|---|---|
| +0x00 | `scale`: 16 bytes (four floats), moved as bits |
| +0x10 | `translation`: 16 bytes (four floats), moved as bits |
| +0x20 | the two-row way: `u`, the first row sum (four floats `u[0..3]`); the quaternion way: the quaternion `(x, y, z, w)` |
| +0x30 | the two-row way: `a`, the second row sum (four floats `a[0..3]`); not read by the quaternion way |
| +0x40 | `flags`: a 32-bit word (its bits 23 to 27 are the bone's transform flags) |
| +0x44 | `weight`: the blend's weight sum (a float) |
| +0x48 | 8 bytes not read |

In play, `u` and `a` are sums of weighted rotation-matrix rows (their lane 3 a zero), and `weight` is the sum of the
weights; a record with a weight near zero was not blended this frame.

### 1.3 An output record (96 bytes, record `i` at `out + 96 i`)

| Offset | Meaning |
|---|---|
| +0x00 | a 32-bit header word (bits 23 to 27 written, the others kept) |
| +0x04 | 12 bytes never written |
| +0x10 | the scale (16 bytes) |
| +0x20, +0x30, +0x40 | the matrix rows 0, 1, 2 (four floats each) |
| +0x50 | the translation (16 bytes) |

## 2. The routine

For `i` from 0 while `i < count`, record by record in order (input record `i`, output record `i`):

1. **Skip test.** If `|weight| < T`, with `T` the float of bits `0x3727c5ac` (1e-5 rounded to binary32), the record is
   *skipped*: nothing is read but the weight and nothing is written; its output record keeps every byte. The test is an
   ordinary ordered comparison: a NaN weight is **not** skipped (the record is computed), an infinite one is not
   skipped, a zero or subnormal one is (with flush-to-zero on or off: the result is the same either way, and the
   weight never decides a decline).
2. **Moves** (a record not skipped, both ways). Bit for bit, no float operation, nothing flushed:
   - the header word: bits 23 to 27 become the complement of bits 23 to 27 of the input's `flags`; the word's other 27
     bits keep the output record's old bits. That is `new = (old AND NOT m) OR ((NOT flags) AND m)` with the mask
     `m = 0x0f800000`;
   - output +0x10 .. +0x1f = input +0x00 .. +0x0f (the scale);
   - output +0x50 .. +0x5f = input +0x10 .. +0x1f (the translation, all four lanes; the two-row way may then set lane
     3 to `+0`, section 3).
3. **The matrix**, by the way (sections 3 and 4).

`count` is the u16 at `pose + 0x0a`, read with the header (an answered call has its output records apart from the
header, so the count cannot change during the call). With `count = 0` nothing is read but the header and nothing is
written. The routine returns no value.

## 3. The two-row way (`mode & 6` zero)

The rows `a` (input +0x30) and `u` (input +0x20), all four lanes of each. In words: the second row is normalised;
the third axis is the normalised cross product of the first row with the second; the first axis is rebuilt as the
cross product of those two. The output matrix has these three axes as its columns:
`row j = (e[j], n[j], m[j], +0)` for `j = 0, 1, 2`, with `n` the normalised `a`, `m` the normalised third axis and `e`
the rebuilt first axis.

Every step, in order, each operation rounded once (round to nearest, ties to even) unless it says *fused*:

| Step | Value | How |
|---|---|---|
| 3.1 | `pa[k]`, k = 0..3 | `a[k] * a[k]`: four products, lane 3 included |
| 3.2 | `sa` | `(pa[2] + pa[0]) + (pa[3] + pa[1])`: the two inner sums first, then their sum |
| 3.3 | (test) | if `sa == 0` (a NaN is not equal to 0), the record stops here: its moves are done, its rows (+0x20 .. +0x4f) keep their old bytes and +0x50 keeps all 16 copied bytes |
| 3.4 | `g[k]` | the products `g = (u[1] * a[2], u[2] * a[0], u[0] * a[1], u[3] * a[3])` |
| 3.5 | `c[k]` | fused: `c[0] = fused(g[0] - a[1] * u[2])`, `c[1] = fused(g[1] - a[2] * u[0])`, `c[2] = fused(g[2] - a[0] * u[1])`, `c[3] = fused(g[3] - a[3] * u[3])`: the exact value of `g[k]` minus the exact product, rounded once |
| 3.6 | `pc[k]` | `c[k] * c[k]`, lane 3 included |
| 3.7 | `sc` | `(pc[2] + pc[0]) + (pc[3] + pc[1])` |
| 3.8 | (test) | if `sc == 0`, the record stops here, as at 3.3 |
| 3.9 | `la`, `lc` | `la = sqrt(sa)`, `lc = sqrt(sc)`: correctly rounded square roots |
| 3.10 | `ia`, `ic` | `ia = 1 / la`, `ic = 1 / lc`: correctly rounded divisions |
| 3.11 | `n[k]`, `m[k]` | `n[k] = a[k] * ia`, `m[k] = c[k] * ic` (products, not divisions) |
| 3.12 | `h[k]` | the products `h = (n[1] * m[2], n[2] * m[0], n[0] * m[1])` |
| 3.13 | `e[k]` | fused: `e[0] = fused(h[0] - m[1] * n[2])`, `e[1] = fused(h[1] - m[2] * n[0])`, `e[2] = fused(h[2] - m[0] * n[1])` |
| 3.14 | (stores) | output +0x20 = `(e[0], n[0], m[0], +0)`, +0x30 = `(e[1], n[1], m[1], +0)`, +0x40 = `(e[2], n[2], m[2], +0)`; output +0x5c (the translation's lane 3) = `+0` |

Notes:
- `c[0..2]` is the cross product `u x a`. `c[3]` is the rounded product `g[3]` minus the same product taken exactly:
  the amount its rounding added (exactly zero when that product is exact, as it is in play, where both lanes are
  zeros); it still enters `sc` through `pc[3]`. `a[3]` enters `sa` through `pa[3]`.
- Grouping of the sums is exactly as written: `(pa[2] + pa[0])` and `(pa[3] + pa[1])` first, each rounded, then their
  sum. Within one addition or multiplication the operand order changes nothing here (a NaN is never answered, section
  5).
- The fused steps are true fused multiply-adds: one rounding of the exact `g - p * q`. A product rounded first and then
  subtracted gives different bits.
- Lane 3 of `n` and of `m` (and a fourth lane of `h` and `e`, were one computed) is not stored and decides nothing.
- Signed zeros follow IEEE: `x - x` is `+0`; `+0 * -1` is `-0`; a fused result that is exactly zero is `+0` unless
  both `g` and `-(p * q)` are `-0` (then `-0`).
- A record whose `sa` or `sc` is a NaN is outside what a kernel answers: it is a value decline (section 5).

## 4. The quaternion way (`mode & 6` nonzero)

The quaternion `(x, y, z, w)` at input +0x20 (lanes 0 to 3). Each value below is one rounded operation, in the order
listed; "doubled" means the value added to itself (one rounded addition).

| Value | Lanes 0, 1, 2 |
|---|---|
| `A` | the products `(y * x, z * y, x * z)`, then doubled |
| `B` | the products `(y * y, x * x, x * x)`, then doubled |
| `C` | the products `(z * z, z * z, y * y)`, then doubled |
| `S` | `C + B`, lane by lane (C's lane first) |
| `D` | `1 - S`, lane by lane |
| `W` | the products `(z * w, x * w, y * w)`, then doubled |
| `P` | `A + W`, lane by lane |
| `M` | `A - W`, lane by lane |

Stores: output +0x20 = `(D[0], P[0], M[2], +0)`, +0x30 = `(M[0], D[1], P[1], +0)`, +0x40 = `(P[2], M[1], D[2], +0)`.
The translation (+0x50) keeps all 16 copied bytes. Every record that is not skipped gets its three rows (there is no
zero test on this way). The second row slot (input +0x30) is not read.

## 5. The Arm's float rules, and the class a kernel answers

The game runs these operations with round to nearest, default NaN off, and flush-to-zero either on or off (the call's
`fz`). For values that are zeros, normal numbers or infinities, and results that are not NaNs, every operation above
gives the same bits on the Arm as IEEE-754 arithmetic on the host with flush-to-zero off. Two Arm rules differ:

- **Flush to zero** (`fz` = 1): an operand that is subnormal is read as a zero of its sign; a result whose exact value
  (before rounding) is nonzero and below `2^-126` in magnitude becomes a zero of its sign. This holds for every
  arithmetic operation: products, sums, the fused steps (their operands flushed, the exact product kept, the final
  result flushed), square roots, divisions, and the zero tests 3.3 and 3.8 (a subnormal sum compares equal to 0). The
  moves of section 2 are not arithmetic and flush nothing.
- **NaNs**: a result is a NaN when an operand is one or the operation is invalid (`inf - inf`, `0 * inf`, the square
  root of a negative number). The Arm keeps the first signalling NaN operand (made quiet), else the first quiet NaN
  operand, in operand order; an invalid operation without a NaN operand gives the default NaN (bits `0x7fc00000`).
  A fused step `fused(g - p * q)` (as written in sections 3.5 and 3.13, `p` the factor right after the minus) is the
  addend `g` plus the product of `-p` and `q`: its operand order is `g`, then `-p`, then `q`; a NaN taken from `p`
  comes out with its sign bit turned, one taken from `g` or `q` keeps its sign; and a quiet NaN `g` with a product of
  zero and infinity gives the default NaN. An ordinary difference `x - y` (section 4's `1 - S` and `A - W`) has
  operand order `x`, then `y`, and turns no sign: a NaN taken from `y` keeps its sign. The host's rules differ.

What a kernel may decline, for its values (INTERFACE.md gives the reason, `value`): a computed record (one that is not
skipped and reaches a step) in which a value that decides stored bytes is a NaN, or, with `fz` = 1, a value that is
nonzero with a magnitude below `2^-125`. Nothing else is a value decline: not the weight (a NaN weight's record is
computed, section 2), not the moved bits (scale, translation, header word: stored as read, NaN or subnormal, flushed
or not). "A value that decides stored bytes" means, on the two-row way: `a[0..3]`, and
if the record goes past 3.3, `u[0..3]`, `g`, `c`, `pc`, the two inner sums and `sa`, `sc`, and if it goes past 3.8,
`la`, `lc`, `ia`, `ic`, lanes 0 to 2 of `n` and `m`, `h`, `e`; on the quaternion way: `x`, `y`, `z`, `w` and lanes 0 to
2 of every product, doubled value, `S`, `D`, `P` and `M`. Outside those declines the answer must be exact.

Why the rule is enough: with every operand and result zero or at least `2^-125` in magnitude, nothing is flushed (a
host result of zero has an exact value of at most `2^-150`, which flush-to-zero also makes a zero of the same sign, and
a host result of at least `2^-125` has an exact value above `2^-126`); with no NaN, no NaN rule applies. Then the host's
IEEE results are the Arm's bits, `fz` on or off. A kernel may answer more (by applying the two rules itself) as long as
it stays exact.

## 6. The float status

A kernel reports no float status. Longshot runs the game with a lift that raises none of the Arm's cumulative status
flags, so the host raises none either: a kernel is told every flag is set already, and its answer leaves the guest's
status as it was. The routine's operations raise Inexact on most records, Invalid for a signalling NaN weight in the
skip test or a NaN reaching an operation, Overflow and Underflow at the extremes, Input-denormal for a flushed operand;
none of these decides a decline beyond section 5's value rule.
