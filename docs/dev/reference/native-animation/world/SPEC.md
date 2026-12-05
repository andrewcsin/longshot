# The bones' world matrices from their parents: what the routine computes

One routine of a skeletal animation library (NintendoWare g3d's data layout) that turns a skeleton's local records into
world matrices: for each bone of a range, in order, its world matrix from its parent's world matrix and its own local
record (rotation rows, translation, scale and flag bits), with an optional compensation for the parent's scale. It is a
leaf: it calls nothing, takes no lock, returns no value, and writes nothing but the world matrices of the bones it is
given. The kernel computes the same bytes, bit for bit, or declines (INTERFACE.md).

Byte offsets are little-endian; "float" is IEEE-754 binary32; a "lane" is one float of a 4-float vector, lanes 0 to 3
also called x, y, z, w.

## 0. The float arithmetic

Every operation below is one rounded operation of the Arm architecture's single-precision arithmetic, with the float
control the call runs under: round to nearest (ties to even), no default-NaN mode, and flush-to-zero on or off (`fz`).
These are the Arm architecture's rules for single-precision arithmetic, not choices of the routine.

### 0.1 The four operations

- **product** `a × b`: the exact product rounded once.
- **fused** `fused(a × b + c)`: the exact value of `a × b + c` rounded ONCE (no rounding of the product). `c` is the
  addend, `a` the first factor, `b` the second.
- **sum** `a + b`: the exact sum rounded once.
- **quotient** `1 / a`: the exact quotient of 1.0 by `a` rounded once.

An exact zero result of a sum or a fused operation is `+0`, except when both terms are zeros of the same sign (then
that zero): `-0 + -0 = -0`, `(+0 × -x) + -0 = -0`. A product's zero has the sign of the two factors' signs combined.

### 0.2 Flush-to-zero (`fz` = 1)

- An operand (each factor, addend or term, and the divisor) that is subnormal is read as a zero of its own sign, before
  anything else is decided. The flag word and the indices are not floats: never flushed.
- A result whose exact value, before rounding, is nonzero with a magnitude below 2^-126 is a zero of that value's sign.
  (So a value that would round up to 2^-126 is still flushed.) Results at or above 2^-126 round as usual.
- A value that is only copied (section 2.4, the parent's last column in 2.3) is copied as its bits, subnormal or not.

With `fz` = 0 subnormal operands and results are IEEE's gradual underflow.

### 0.3 NaNs and infinities

- A NaN result that comes from a NaN operand is that operand made quiet (bit 22 set, every other bit kept). Which
  operand: the first signalling NaN in the operand order, else the first quiet NaN in that order. The order is
  (first, second) for a product, a sum and a quotient (for the quotient: 1.0, then the divisor), and (addend, first
  factor, second factor) for a fused operation.
- The DEFAULT NaN is `0x7fc00000` (positive, quiet, no payload). It is the result of `0 × ∞`; of `∞ - ∞` in a sum; of
  `0 / 0` and `∞ / ∞` (not reached here: the dividend is 1.0); and of a fused operation whose factors are `0` and `∞` (in
  either order), whatever its addend, a quiet NaN addend included; only a signalling NaN addend takes precedence over
  this (the result is then that addend made quiet). A fused operation whose product is an infinity and whose addend is
  the opposite infinity also gives the default NaN.
- `1 / ±0` is `±∞`; `1 / ±∞` is `±0`. Overflow: when the exact value, rounded to nearest (ties to even) as if
  the exponent had no upper limit, has a magnitude of 2^128 or more, the result is an infinity of its sign; an exact
  value that rounds to the largest float (magnitude `0x7f7fffff`'s value) stays that float.

### 0.4 Status flags

The Arm would raise these cumulative status flags (FPSR): invalid operation (a signalling NaN operand, `0 × ∞`,
`∞ - ∞`); divide by zero (`1 / ±0`, a flushed divisor included); overflow and inexact; underflow (a flushed or tiny
result); input denormal (an operand flushed under `fz`). The routine's results do not depend on them, and the kernel
reports none (INTERFACE.md, "Float status"). The routine has no saturating operation: the saturation flag (QC) is
never changed.

### 0.5 The flush boundary class (declined)

Longshot's lift does not flush as the Arm does at one boundary. The Arm decides flush-to-zero on the exact value,
before rounding (0.2); the lift rounds first and flushes only a result that is subnormal once rounded. They differ for
an operation, under `fz` = 1, whose exact value is nonzero with a magnitude in [2^-126 - 2^-150, 2^-126): that is,
below the smallest normal but rounding (to nearest, ties to even) up to it. There the Arm's result is a zero of the
value's sign and the lift's is 2^-126 of that sign. With `fz` = 0 both give 2^-126.

In this routine the class can be met by a product and by a fused step: a product of section 2 (the first product of a
chain, 2.3's `U` columns and `T'`, the scale step) or either fused step of a chain. It cannot be met by a sum of two
floats (its exact value is a multiple of 2^-149, and the class holds none) nor by a quotient `1 / a` (no float `a`
puts `1 / a` in the class: `|a|` would lie in (2^126, 2^126 / (1 - 2^-24)], which holds no float). A call in which any
operation the routine performs (sections 2.1 to 2.5, in the order of 2.6) meets the class under `fz` = 1 is not
answered: the kernel declines it (INTERFACE.md, `ANIM_WORLD_NARROW`), and the translated code stores the lift's
values. Copies are not operations and never meet the class.

## 1. The data

All of it is in guest memory; every address is a 64-bit guest address; every computation of an address is 64-bit,
wrapping (modulo 2^64). There is no alignment requirement on any address: every field is read as little-endian bytes.

### 1.1 Layouts

| Record | Offset | Type | Meaning |
|---|---|---|---|
| pose object (at `pose`) | +0x00 | u64 | `skeleton`: the skeleton's address |
| | +0x18 | u64 | `local`: the address of local record 0 |
| | +0x20 | u64 | `world`: the address of world matrix 0 |
| skeleton | +0x10 | u64 | `bones`: the address of bone record 0 |
| bone record `i` (at `bones + 0x58 i`) | +0x22 | u16 | the parent's index `p` (0 to 65535, zero-extended) |
| local record `i` (at `local + 0x60 i`) | +0x00 | u32 | the flag word `flags` |
| | +0x10 | 4 floats | the scale `sc` (lanes 0 to 2 are used as multipliers; lane 3 never) |
| | +0x20, +0x30, +0x40 | 4 floats each | the rotation rows `R0`, `R1`, `R2` (lanes x, y, z used; lane w never read as a value) |
| | +0x50 | 4 floats | the translation `T` |
| world matrix `i` (at `world + 64 i`) | +0, +16, +32, +48 | 4 floats each | its four columns `M0`, `M1`, `M2`, `M3` |

The other bytes of the records are not read. `i` here is a signed 32-bit index (section 2), sign-extended to 64 bits
before it is multiplied by the record size, `p` an unsigned 16-bit one, so a parent's records may lie anywhere up to 65535 records past the arrays' starts. The kit's `anim_world.h`
names these offsets.

### 1.2 The flag word

| Name | Bits | Meaning when set |
|---|---|---|
| COMPENSATE | 23 | the bone undoes its parent's scale |
| UNIT_SCALE | 24 and 25, BOTH set | the bone's scale is one: no scale step |
| IDENTITY | 26 and 27, BOTH set | the bone has no rotation and no translation of its own |

"Has UNIT_SCALE" means both bits 24 and 25 are set; one of them alone counts as not having it. The same for IDENTITY.
The other bits of the word are ignored.

## 2. The call

Inputs: `pose`, and two signed 32-bit indices `first` and `end`. When
`first >= end` (signed) the routine reads and writes nothing. Otherwise it handles the bones `i = first, first + 1,
..., end - 1`, one after the other, each completely before the next, by the steps below. The count is `end - first`.

For bone `i`: `p` is its parent's index (from bone record `i`); `flags`, `sc`, `R0` to `R2` and `T` come from its
local record `i`; its parent's world matrix `P` (columns `P0` to `P3`) is world matrix `p`, read whole before anything
of bone `i` is written (also when `p = i`); the result `O` (columns `O0` to `O3`) is stored as world matrix `i`.

Bone `i` takes exactly one of three cases, then maybe the scale step:

1. **compensated** when `flags` has COMPENSATE and the parent's flag word (local record `p`, read only when `flags`
   has COMPENSATE) does not have UNIT_SCALE: section 2.3;
2. else **copied** when `flags` has IDENTITY: section 2.4;
3. else **product**: section 2.2.

Then, in every case, when `flags` does not have UNIT_SCALE: the **scale step**, section 2.5.

### 2.1 The column chain

The chain of three columns `X`, `Y`, `Z` (4 lanes each) with a vector `v` (only its lanes x, y, z are read) is, lane
by lane (`j` = 0 to 3):

    chain(X, Y, Z, v)[j] = fused( Z[j] × v.z  +  fused( Y[j] × v.y  +  ( X[j] × v.x ) ) )

that is: first the product `X[j] × v.x` (rounded), then the fused operation adding `Y[j] × v.y` to it (one rounding),
then the fused operation adding `Z[j] × v.z` to that (one rounding). In each product the column's lane is the first
factor and the component of `v` the second; in each fused operation the running value is the addend, the column's
lane the first factor, the component of `v` the second.

### 2.2 Product

    O0 = chain(P0, P1, P2, R0)      O1 = chain(P0, P1, P2, R1)      O2 = chain(P0, P1, P2, R2)
    O3[j] = chain(P0, P1, P2, T)[j] + P3[j]        (a sum: the chain's value first, the parent's lane second)

`R0` to `R2` and `T` give only their lanes x, y, z; their lanes w are not read as values.

### 2.3 Compensated

`ps` is the parent's scale (4 floats at local record `p` + 0x10).

    qx = 1 / ps.x      qy = 1 / ps.y      qz = 1 / ps.z          (three quotients)
    U0[j] = P0[j] × qx      U1[j] = P1[j] × qy      U2[j] = P2[j] × qz      for j = 0 to 3
                                                       (products, all four lanes: the parent's lane first)

- When `flags` has IDENTITY: `O = (U0, U1, U2, P3)`, with `P3` copied as its bits.
- Otherwise:

      T'[j] = T[j] × ps[j]   for j = 0, 1, 2 (x, y, z)     (products: T's lane first)
      O0 = chain(U0, U1, U2, R0)      O1 = chain(U0, U1, U2, R1)      O2 = chain(U0, U1, U2, R2)
      O3[j] = P3[j] + chain(U0, U1, U2, T')[j]     (a sum: the PARENT's lane first, the chain's value second)

  Lane w of `T` and of `ps` is not used on this path. Note the order of the two terms of `O3` is the reverse of 2.2's; it decides which NaN is kept when both are NaNs.

### 2.4 Copied

`O = P`: the 64 bytes of world matrix `p` copied as they are (nothing rounded or flushed; any bit pattern, NaNs and
subnormals included, is copied unchanged). When `p = i` the copy is bone `i`'s own matrix as it was when the bone
started; the scale step (2.5) still follows when `flags` does not have UNIT_SCALE.

### 2.5 The scale step

When `flags` does not have UNIT_SCALE, the result of 2.2, 2.3 or 2.4 is then scaled by the bone's own scale `sc`:

    O0[j] = O0[j] × sc.x      O1[j] = O1[j] × sc.y      O2[j] = O2[j] × sc.z      (products: the column's lane first)

`O3` is not changed. This applies to a copied matrix too (its columns are then rounded and, under `fz`, flushed as any
product's operands and results are).

### 2.6 Order between bones

Bones are done in index order and each one's matrix is stored, scale step included, before the next bone starts. So:

- a parent with an index in `[first, i)` is read as this call has already written it;
- a parent with an index in `(i, end)`, or outside `[first, end)`, is read as it was when the call began;
- a bone that is its own parent reads its own matrix as it was when the call began.

### 2.7 When the call's writes meet its other reads

What the call reads besides world matrices is: the pose object's three address words, the skeleton's bone-record
address word, the parent indices of the bone records `first` to `end - 1`, and the flag words, scales, rotation rows
and translations of the local records of those bones and of their parents (each field as a whole: 4 bytes for a flag
word, 16 for each vector). When the matrices the call writes overlap any of these, the result depends on the order of
single accesses, which this specification does not give: the kernel declines such calls (INTERFACE.md, "Declines").
Otherwise sections 2.1 to 2.6 are the whole result.

## 3. What a call leaves

The routine writes exactly the world matrices of bones `first` to `end - 1`: the `64 × (end - first)` bytes from
`world + 64 × first`. It writes no other memory and returns no value. A call with `first >= end` writes nothing.

## 4. Where the bits depend on the order (summary)

- Each output lane of 2.2 and of 2.3's product columns is one rounded product followed by two fused operations, the
  `x` term first, then `y`, then `z`. Computing `z` before `y`, rounding a product before its fused addition, or
  summing the three products some other way changes the last bits.
- The translation column adds the parent's last column after the chain: `chain + P3` in 2.2, `P3 + chain` in 2.3.
- 2.3 divides 1.0 by each of the parent's scale's components and multiplies by that quotient; it never divides a
  column by the scale directly. `T'` is a rounded product of the translation and the parent's scale, used as the
  chain's vector.
- The scale step multiplies after the case's result is complete (2.5), by the bone's own scale.
- Under `fz`, flushing applies to every operand and every result of every operation, including the zero lanes and the
  values copied in before the scale step; values that are only copied keep their bits until an operation reads them.
