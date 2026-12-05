# The contact set-up of the physics solver: behavioural spec

One routine of the game's rigid-body solver (Havok physics), called once per contact manifold of a body pair before
the solver's iterations: from the manifold (up to four contact points, a normal, the points' distances) and the two
bodies it builds one **solver record** (a header, one row pair per contact point, optionally four tangent row pairs
for friction, optionally extra records), and it updates the pair's **cache** (three rows of four floats). This file
says what it computes, precisely enough for identical bits; `INTERFACE.md` gives the C interface; `HARNESS.md` says how
a candidate is checked against the game's own routine.

## 0. Conventions

**Arithmetic.** A float is IEEE binary32, a double IEEE binary64, round to nearest even. Every operation written here
is one IEEE operation with its own rounding: no fused multiply-add, no reassociation, no reciprocal estimates.
Grouping is exactly as written: `(a + b) + c` is two additions in that order; `a * b * c` does not occur. Operand order
inside one addition or multiplication does not change a result here (NaNs never reach an answer: 1.3).

**Conversions.** `dbl(f)` widens a float to a double (exact). `flt(x)` narrows a double to a float (round to nearest).
`int(f)` is the float `f` converted to a signed 32-bit integer by truncation toward zero, **saturating**: values at or
above `2^31` give `2^31 - 1`, values below `-2^31` give `-2^31` (the Arm's rule).

**Byte order.** Every multi-byte value in guest memory is little-endian. "The high 16 bits of a float" are bits 31 to
16 of its binary32 encoding.

**Pairs.** Several inputs are pairs of two floats `(p.a, p.b)`: `p.a` is the float at the pair's offset, `p.b` the
float 4 bytes after it (the pair `SCALE` at `S+0x10` is the floats at `S+0x10` and `S+0x14`). Where a pair meets the four contact slots, slot `i`
uses `p.a` for even `i` and `p.b` for odd `i`; written `p[i]`.

**Minimum and maximum** are the Arm's: `min(a, b)` is the smaller value, `max(a, b)` the larger; of two zeros of
different signs `min` gives `-0` and `max` gives `+0`, whichever operand comes first.

**Masks.** "`c ? a : +0`" gives the bits of `+0` where `c` is false. "the exponent field of `x` is zero" is a test on
the bits (`x` is a zero or subnormal). Negation `-x` flips the sign bit.

**Slots.** The manifold always holds four contact slots `i = 0..3`; its point count `n` (1 to 4) says how many are
real. Every per-slot formula below is computed for **all four slots** (slots at and above `n` still reach the cache,
section 5); only the record's rows and the friction centroid use the first `n`.

## 1. The inputs, the class of values, and what is declined

### 1.1 The arguments (by meaning; `INTERFACE.md` gives the fields)

- `one_body`: 1 when only body A moves (then nothing of body B's motion or rotation enters, section 3, 4, 6).
- `S`, the solver step's constants: floats `S+0x10` pair `SCALE`; `S+0x58` `THR`; `S+0x60` pair `SOFT`; `S+0x70`
  pair `RATE`; `S+0x80` `F80`; `S+0x88` `F88`; `S+0x8c` `F8C`; `S+0xe0` pair `ERP`; `S+0xe8` pair `DAMP`.
- `M`, the manifold: three point offsets `o_1, o_2, o_3` (four floats each) at `M+0x00`, `M+0x10`, `M+0x20`; the four
  distances `dist_i` (floats) at `M+0x30`; the base point `PB = (PB.x, PB.y, PB.z)` (three doubles) at `M+0x40`; the
  point count `n` (signed 32-bit) at `M+0x58`; the normal `N = (nx, ny, nz)` (floats) at `M+0x60` (the float at
  `M+0x6c` is not used); bytes `M+0x94`, `M+0x96`, `M+0x99`, `M+0x9a`; an 8-byte word `REF` at `M+0xa0` (the address
  of a contact property record, or 0); 8 bytes at `M+0xa8`; 64 bytes at `M+0xd0`.
  The contact points are the base point (slot 0) and the base point plus each offset (slots 1 to 3).
- `P`, the body pair: body A's centre `cA` (three doubles) at `P+0x10`, body B's `cB` at `P+0x28`; body A's offset
  `oA` (four floats) at `P+0x40`, body B's `oB` at `P+0x50`; body A's rotation rows `RA_0, RA_1, RA_2` (four floats
  each) at `P+0x60`, `P+0x70`, `P+0x80`, body B's `RB_0..RB_2` at `P+0x90`, `P+0xa0`, `P+0xb0`; floats `P+0xc0` pair
  `CLAMP`, `P+0xc8` pair `SLOP`, `P+0xd0` `IMP` (the largest impulse; normally the largest float), `P+0xd8` `MU` (the
  friction), `P+0xe0` `SPIN`; byte `P+0xd4`; 32-bit word `P+0xdc` `NOTWIST`; 64-bit word `P+0xe8` `PFLAGS`; 16-bit
  word `P+0xf0` `PKIND`; 8-byte word `P+0xf8` `WORLD` (an address); bytes `P+0x108`, `P+0x10a`, `P+0x10b` `LOCK`.
  Matrix entry `RA_k[j]` is lane `j` of row `k`.
- `T`, the masses: body A's `IA` (four floats: the inverse inertia's three diagonal terms, then the inverse mass) at
  `T+0x00`, body B's `IB` at `T+0x10`; the cache's address `J` (8 bytes) at `T+0x20`.
- The cache, three rows of four floats: `C0` at `J+0x10`, `C1` at `J+0x20`, `C2` at `J+0x30` (read and written).
- `body_a`, `body_b`: two 8-byte words each, a body's address and its motion's address. A body's word at `+0x58`
  (32 bits) is its id. A motion holds the angular velocity `w = (w.x, w.y, w.z)` at `+0x28`, `+0x2c`, `+0x30` and its
  linear velocity `v` with `v.x` at `+0x38`, `v.y` at `+0x3c`, `v.z` at `+0x34`; four floats `q` at `+0x48`; a 32-bit
  word at `+0x58` (its id).
- `s` (`impulse_sum`), and the six stack arguments: `record_flag`, `extras`, `friction`, `flag_12` (bytes),
  `block_size` (32 bits), `out` (the record's address). The call's fields carry their values: a kernel does not read
  them from the stack.
- `solver_bits` (0 to 3).

### 1.2 Memory

The routine reads the inputs above, follows `T+0x20` to the cache, `body_a` / `body_b` to the bodies and their
motions, `WORLD` to `MODS`, the little-endian 64-bit value at `WORLD+0x990`, and (with friction and `NOTWIST` not 0) `REF` to the byte at
`REF+0x2c`. A kernel may read these whole spans (the routine reads within them): `S+0x10 .. S+0xf0`,
`M .. M+0x110`, `P+0x10 .. P+0x110`, `T .. T+0x28`, `J+0x10 .. J+0x40`, `body_a .. +0x10`, `body_b .. +0x10`, each
body's `+0x58 .. +0x5c`, each motion's `+0x28 .. +0x5c`, `WORLD+0x990 .. +0x998`, `REF+0x2c` (one byte). A range
the call reads that is not mapped: decline `range`. The stack arguments `stack .. stack+0x30` are read by the routine
before it writes anything; a kernel has them as fields and needs neither to read that span nor to have it mapped.

It writes (section 9): the record `out .. out + L` (with a few bytes inside it not written), the cache rows `C0` and
`C1`, `C2` with friction, and on one path the byte at `REF+0x2c`. Each must be accepted by the store resolver:
else decline `store`.

### 1.3 The class of values: when a call is declined `value`

A float or double is **in class** when it is `+0`, `-0`, or of magnitude in `[2^-63, 2^63)`.

- Every operand of every arithmetic operation this spec lists for the call's path (addition, subtraction,
  multiplication, division, square root, minimum, maximum, and `dbl`, `flt`, `int`) must be in class, else decline
  `value`. Values that are only copied, and lanes this spec does not list, are not checked.
- The operands of a comparison must not be NaN or subnormal (else decline `value`); `+0` and `-0` compare equal. The
  comparisons are: `IMP` against a constant (2.1), the two tests of 2.2, and the zero test of the offsets (8.1).
- Exceptions, written where they occur: a division whose divisor is zero (its quotient is masked to `+0`; the numerator
  must still be in class), the box's outward move of a zero bound (7.2), and the integer step that makes `h` (6.4).

Why this is enough: products of in-class values are zero or at least `2^-126`, quotients too, sums and differences are
zero or at least `2^-86` (floats) / `2^-115` (doubles), nothing overflows, and no NaN or infinity is ever an operand.
So no value of a done call is subnormal, and **flush to zero (`fz`) changes no bit**: a done call computes the same at
FPCR 0 and at FZ.

### 1.4 Overlaps: when a call is declined `alias`

The written ranges are: the record's bytes `out .. out + L` (section 9 gives `L`), the cache `J+0x10 .. J+0x30` (and
`.. J+0x40` with friction), and the byte `REF+0x2c` when it is written. Decline `alias` when a written range overlaps
another written range, or a range read in 1.2 other than itself (the cache with the cache, the byte with the byte),
and when any range read or written overlaps the routine's own stack frame `stack - 0x1e0 .. stack`. A written range
over the stack arguments `stack .. stack+0x30` may be answered (the routine reads them before any store) or declined
`alias`.

### 1.5 The other declines

- `count`: `n` is not 1, 2, 3 or 4.
- `modifier`: `MODS AND PFLAGS`, both 64-bit, is not zero (the world's contact modifiers then run on the pair; the routine calls
  them through a table, and what they do is not part of this spec).

## 2. The header's flags and the lever arms

### 2.1 The record's flag word `FLAGS` (16 bits), bytes 0 and 1 of the record

The OR of: `record_flag AND 1` (bit 0); `friction` (the whole byte); bit 1 when bit 5 of byte `M+0x99` is set; bit 2
always; bit 6 when `PKIND AND 0x390` is not 0; bit 7 when `one_body`; bit 8 when `IMP < 1.8375e19` (the float with
bits `0x5f7f0000`; ordered comparison, 1.3); bit 10 when byte `M+0x94` is not 0; byte `P+0x108` shifted left by 11;
bit 12 when `flag_12 AND 1`; bit 13 from 2.2. Bits above 15 are dropped.

### 2.2 The resting test (only when `one_body` and bit 0 of `PKIND` is set)

With `q` body A's motion's four floats at `+0x48` (lanes `q.0 .. q.3`):
- when bit 6 of byte `M+0x9a` is set: bit 13 when `THR * THR < (q.1 * q.1) + ((q.2 * q.2) + (q.3 * q.3))`;
- else: bit 13 when `THR < -((nz * q.1) + ((nx * q.2) + (ny * q.3)))`.

### 2.3 Lever arms

In doubles, then narrowed: `rA = (flt(PB.x - (cA.x + dbl(oA.x))), flt(PB.y - (cA.y + dbl(oA.y))),
flt(PB.z - (cA.z + dbl(oA.z))))`, and `rB` the same with `cB` and `oB` (two bodies only).
Per slot, `aA_0 = rA` and `aA_i = o_i + rA` for `i = 1, 2, 3` (the componentwise sum, x, y, z); `aB_i` the same from
`rB`.

## 3. The normal rows

Per slot `i` (all four):

- `c_i = aA_i x N`: `c.x = (aA.y * nz) - (aA.z * ny)`, `c.y = (aA.z * nx) - (aA.x * nz)`,
  `c.z = (aA.x * ny) - (aA.y * nx)`.
- A's angular row `u_i = RA c_i`: for `k = 0, 1, 2`: `u_i[k] = (c.z * RA_k[2]) + ((c.x * RA_k[0]) + (c.y * RA_k[1]))`.
- Two bodies: `e_i = N x aB_i`: `e.x = (aB.z * ny) - (aB.y * nz)`, `e.y = (aB.x * nz) - (aB.z * nx)`,
  `e.z = (aB.y * nx) - (aB.x * ny)`; B's angular row `g_i = RB e_i`: `g_i[k] = (e.z * RB_k[2]) + ((e.x * RB_k[0]) +
  (e.y * RB_k[1]))`.
- The inertia terms, for `k = 0, 1, 2`: `K_i[k] = (u_i[k] * u_i[k]) * IA[k]`; two bodies:
  `K_i[k] = ((u_i[k] * u_i[k]) * IA[k]) + ((g_i[k] * g_i[k]) * IB[k])`.
- The mass sum `m = IA[3]`, two bodies `m = IA[3] + IB[3]`; the denominator `den_i = m + ((K_i[0] + K_i[1]) + K_i[2])`.
- The effective mass `eff_i = (the exponent field of den_i is zero) ? +0 : SCALE[i] / den_i`.
- **Locked axes**, after the terms above and before everything below. When `LOCK AND 7` is 0, nothing is masked.
  When `LOCK AND 7` is not 0, each component is masked by its own test, in all four slots:

  | Component | Becomes `+0` when (and `LOCK AND 7` is not 0) |
  |---|---|
  | `u_i[0]` | `LOCK AND 9` is not 0 |
  | `u_i[1]` | `LOCK AND 0x12` is not 0 |
  | `u_i[2]` | `LOCK AND 0x24` is not 0 |

  So a `LOCK` with none of bits 0 to 2 set (say `0x30`) masks nothing. B's rows are not masked.

The record's header also takes, per slot, the **separation** `sep_i = dist_i + ((aA_i.z * nz) + ((aA_i.x * nx) +
(aA_i.y * ny)))` and the **normal in A's frame** `nA[k] = (RA_k[2] * nz) + ((RA_k[0] * nx) + (RA_k[1] * ny))`
(`k = 0, 1, 2`).

## 4. Velocities

- A's angular part per slot: `angA_i = ((u_i[0] * wA.x) + (u_i[1] * wA.y)) + (u_i[2] * wA.z)` (with the masked
  `u`); two bodies: `angB_i = ((g_i[0] * wB.x) + (g_i[1] * wB.y)) + (g_i[2] * wB.z)` and `ang_i = angA_i + angB_i`;
  one body: `ang_i = angA_i`.
- The relative linear velocity `rv = vA - vB` per component (two bodies), `rv = vA` (one body).
- The normal velocity `vn = (nz * rv.z) + ((nx * rv.x) + (ny * rv.y))` (only when byte `M+0x96` is 0).

## 5. The cache rows C0 and C1, the bias

With `lim_i = SOFT[i] * CLAMP[i]`:

- When byte `M+0x96` is not 0: `C1'_i = C1_i` and `bias_i = max(min(dist_i * SLOP[i], lim_i), +0)`.
- When it is 0: `C1'_i = C1_i + (RATE[i] * (ang_i + vn))` and `bias_i = min(SLOP[i] * C0_i, lim_i)`.

Then, per slot (all four):

| Value | Formula |
|---|---|
| `A` | `dist_i - C0_i` |
| `mc` | `min(C1'_i, +0) - A` |
| `gate` | `(mc > (lim_i + (bias_i * 2))) ? mc : +0` |
| `keep` | `((dist_i + lim_i) > C1'_i)` and `(C0_i >= -2^-23)` |
| `newC0_i` | `keep ? C0_i : min(max((bias_i + C0_i) - gate, dist_i - bias_i), -2^-23)` |
| `newC1_i` | `keep ? dist_i : ((A - bias_i) + gate)` |

`newC0` and `newC1` are the cache's new `C0` and `C1` (section 8 may change them again). The record's **bias** per slot:
`b_i = (-ERP[i]) * newC1_i`.

## 6. Friction (only when the `friction` byte is not 0)

### 6.1 The centroid

- `inv_n = 1.0 / n`: the binary32 division of 1 by `n` (`n` converted to a float exactly), round to nearest (it
  rounds for `n = 3`).
- The offset sum `os = ((+0 + o_1) + o_2) + ...` over the first `n - 1` offsets (`+0` when `n = 1`), componentwise
  x, y, z; the mean offset `mo = os * inv_n`.
- The mean distance `dm = (((+0 + dist_0) + dist_1) + ...) * inv_n` over the first `n` distances.
- In doubles: `G = PB + dbl(mo)` componentwise.
- `gc = (flt(G.x - PB.x), flt(G.y - PB.y), flt(G.z - PB.z))`;
  `gA = (flt(G.x - (cA.x + dbl(oA.x))), flt(G.y - (cA.y + dbl(oA.y))), flt(G.z - (cA.z + dbl(oA.z))))`; two bodies:
  `gB` the same with `cB` and `oB`.
- The friction point's arm `fa = gA + (N * dm)` componentwise (`(nx * dm) + gA.x`, ...).

### 6.2 The tangents

- `sxy = (ny * ny) + (nx * nx)` and `sxz = (nz * nz) + (nx * nx)`. When `sxy > sxz`: the unnormalised tangent
  `Tn = (-ny, nx, +0)` and `L = sxy`; else `Tn = (-nz, +0, nx)` and `L = sxz`. (The `+0` lanes are bits of `+0`;
  `-ny` flips the sign bit.)
- `il = (the exponent field of L is zero) ? +0 : 1.0 / sqrt(L)` (square root, then division).
- `Bn = N x Tn`: `Bn.x = (ny * Tn.z) - (nz * Tn.y)`, `Bn.y = (nz * Tn.x) - (nx * Tn.z)`, `Bn.z = (nx * Tn.y) - (ny * Tn.x)`.
- The tangents: `t1 = Tn * il` and `t2 = il * Bn`, componentwise.

### 6.3 The tangent rows

- A's world angular velocity: `WA[j] = ((RA_0[j] * wA.x) + (RA_1[j] * wA.y)) + (RA_2[j] * wA.z)`, `j = 0, 1, 2`;
  two bodies `WB` the same with `RB` and `wB`.
- `fxt1 = fa x t1` and `fxt2 = fa x t2` (for `p x q`: `(p.y * q.z) - (p.z * q.y)`, `(p.z * q.x) - (p.x * q.z)`,
  `(p.x * q.y) - (p.y * q.x)`).
- A's tangent rows: `AT1[k] = (RA_k[2] * fxt1.z) + ((RA_k[0] * fxt1.x) + (RA_k[1] * fxt1.y))`, `AT2` the same with `fxt2`.
- The velocity of the friction point: `VA = vA + (WA x gA)` componentwise (`v.x + (WA x gA).x`, ...); two bodies:
  `VB = vB + (WB x gB)` and `dV = VA - VB`; one body `dV = VA`.
- Two bodies, B's rows: `y1 = t1 x gB`, `y2 = t2 x gB`; `BT1[k] = (RB_k[2] * y1.z) + ((RB_k[0] * y1.x) +
  (RB_k[1] * y1.y))`, `BT2` the same with `y2`; and the normal in B's frame of `-N`, written with `zn = (0 - nx,
  0 - ny, 0 - nz)` (subtractions, so a zero gives `+0`): `nB[k] = (RB_k[2] * zn.z) + ((RB_k[0] * zn.x) +
  (RB_k[1] * zn.y))`.

### 6.4 The scale `h`

`gg = ((gc.z * gc.z) + ((gc.x * gc.x) + (gc.y * gc.y))) + 2^-46`. Then, on the bit patterns as 32-bit integers,
`bits(h) = 0x1fbb4000 + (bits(gg) >> 1)` (an arithmetic shift; the sum wraps): an integer estimate of `sqrt(gg)`. `h`
is a float and an operand below (in class, 1.3).

### 6.5 The 2 x 2 tangent mass

For `k = 0, 1, 2` (one body: only the A terms):

| Term | A's part, plus B's (two bodies) |
|---|---|
| `P1[k]` | `((AT1[k] * AT1[k]) * IA[k]) + ((BT1[k] * BT1[k]) * IB[k])` |
| `P2[k]` | `((AT2[k] * AT2[k]) * IA[k]) + ((BT2[k] * BT2[k]) * IB[k])` |
| `PC[k]` | `((AT1[k] * AT2[k]) * IA[k]) + ((BT1[k] * BT2[k]) * IB[k])` |
| `PN[k]` | `((nA[k] * nA[k]) * IA[k]) + ((nB[k] * nB[k]) * IB[k])` |

`k11 = m + (P1[2] + (P1[0] + P1[1]))`, `k22 = m + (P2[2] + (P2[0] + P2[1]))`, `k12 = +0 + (PC[2] + (PC[0] + PC[1]))`,
`kN = +0 + (PN[2] + (PN[0] + PN[1]))` (with `m` of section 3).
`det = (k11 * k22) - (k12 * k12)`. Quotients, each `+0` when its divisor's exponent field is zero:
`qa = SCALE.a / det`, `qb = SCALE.b / det`, `qN = SCALE.b / ((h * h) * kN)`.

### 6.6 The friction coefficient

`MU' = MU * (((F88 * s) * F8C) * F80)` when bit 5 of `friction` is clear; `MU' = MU` when it is set.

### 6.7 The third cache row C2

- When `NOTWIST` is not 0: `newC2 = (+0, +0, +0, +0)`, the damped projections `dp1 = dp2 = +0` (the bits of `+0`,
  whatever the sign of `DAMP`); and when `REF` is not 0 the byte at `REF+0x2c` is written with bit 3 cleared.
- Else: the twist `wn = (nz * DW.z) + ((nx * DW.x) + (ny * DW.y))` with `DW = WA - WB` (two bodies) or `WA`;
  the velocity row `vr = (dV.x, dV.y, dV.z, wn)`; for lanes `j = 0..3`: `cc_j = (C2_j + (RATE[j] * vr_j)) * SPIN`
  (lane `j` takes `RATE.a` for even `j`); the projections `p1 = (t1.z * cc_2) + ((t1.x * cc_0) + (t1.y * cc_1))`,
  `p2` the same with `t2`, `pn = (nz * cc_2) + ((nx * cc_0) + (ny * cc_1))`; `newC2 = (cc_0 - (nx * pn),
  cc_1 - (ny * pn), cc_2 - (nz * pn), cc_3)`; the damped projections `dp1 = DAMP.a * p1`, `dp2 = DAMP.b * p2`.

## 7. The extra records (only when the `extras` byte is not 0)

### 7.1 Layout

The extras block `X` starts after the rows (section 9). `X+0`: the 8 bytes of `PFLAGS`; `X+8`: the `extras` byte;
`X+9 .. X+15` are not written. Then a record for each of these bits of `extras` that is set, in this order, each at
`X + 16 +` the sizes of the earlier records present:

| Bit | Size | Bytes |
|---|---|---|
| 0 | 16 | zero |
| 1 | 16 | zero |
| 2 | 32 | a copy of `M+0xd0 .. M+0xf0` |
| 3 | 32 | a copy of `M+0xf0 .. M+0x110` |
| 4 | 32 | the box (7.2) |

and, when `extras >= 0x20` (any of bits 5 to 7 set), an 8-byte copy of `M+0xa8 .. M+0xb0` at `X + 16 +` the sizes of the records of bits 0 to
4 present.

### 7.2 The box (bit 4)

In doubles. The points: `pt_0 = (PB.x, PB.y, PB.z, +0.0)`, `pt_i = (PB.x + dbl(o_i.x), PB.y + dbl(o_i.y),
PB.z + dbl(o_i.z), dbl(o_i.w) + 0.0)` for `i = 1 .. n - 1`, with `o_i.w` the offset's fourth float.

- Start `lo = (D, D, D, D)` and `hi = (-D, -D, -D, -D)` with `D` the largest double. For each point in order
  `pt_0 .. pt_(n-1)` and each lane: `lo = (lo < pt) ? lo : pt`; `hi = (hi <= pt) ? pt : hi` (so of equal values,
  zeros of either sign included, the point's is taken).
- The deepest distance `dx` by `n`: `dist_0`; `max(dist_0, dist_1)`; `max(dist_2, max(dist_0, dist_1))`;
  `max(max(dist_0, dist_1), max(dist_2, dist_3))` (the Arm maximum, section 0).
- `ex = (dbl(dx * nx), dbl(dx * ny), dbl(dx * nz), dbl(dx * nz))`. Per lane `k`: `hi'_k = (hi_k <= hi_k + ex_k) ?
  (hi_k + ex_k) : hi_k` and `lo'_k = (lo_k < lo_k + ex_k) ? lo_k : (lo_k + ex_k)`.
- Each bound is moved outward on its bit pattern (a 64-bit integer) by `2^28` and narrowed: a lower bound `lo'`
  gets `+2^28` when `lo' <= 0` and `-2^28` when `lo' > 0`; an upper bound gets `+2^28` when `hi' >= 0` and `-2^28`
  when `hi' < 0`; then `flt` of the moved pattern. A zero bound gives a zero of its own sign (the moved pattern is a
  subnormal double that narrows to zero, with or without flush to zero).
- The record: the four lower bounds (floats, lanes 0 to 3), then the four upper bounds.

The comparisons here are of in-class doubles (1.3: every point coordinate and sum is an operand).

## 8. The body offsets

### 8.1 The test

A lane of `oA` or `oB` is NaN or subnormal: decline `value`. When every lane of both is a zero (of either sign),
nothing more is done. Else:

### 8.2 The cache correction

- `delta = (((oA.x - oB.x) * nx) + ((oA.y - oB.y) * ny)) + ((oA.z - oB.z) * nz)`.
- Per slot: `X_i = (newC1_i + newC0_i) - delta`; `Y_i = max(X_i, CLAMP[i] * (-SOFT[i]))`.
- The cache: `C1 = Y`, `C0 = X - Y` (these replace `newC1` and `newC0`).
- The record's rows (section 9): for each slot `i < n`, the B row's fourth float becomes `(0 - Y_i) * ERP[i]`.

## 9. What the call writes

`out` is the record. Its length `L = 0x40 + 0x20 n`, plus `0x80` with friction, plus, when `extras` is not 0, the
extras block: `16 +` the sizes of the records of bits 0 to 4 present `+ 8` when `extras >= 0x20`. Every byte in it is written except bytes `0x36`, `0x37` and the extras block's
bytes `9 .. 15`.

**The header** (`0x40` bytes):

| Offset | Bytes | Value |
|---|---|---|
| `0x00` | 2 | `FLAGS` (2.1) |
| `0x02` | 1 | `((byte M+0x9a >> 2) AND 2) OR (byte P+0x10a << 2)`, the low 8 bits |
| `0x03` | 1 | `(block_size >> 4)`, the low 8 bits |
| `0x04` | 1 | `n`, the low 8 bits |
| `0x05` | 1 | the `extras` byte |
| `0x06` | 1 | `((byte M+0x94 AND 7) << 5) OR (solver_bits << 3) OR low`, where `low = 4` when byte `P+0x10a` is not 0, else `n AND 7` |
| `0x07` | 1 | byte `P+0xd4` |
| `0x08`, `0x0c` | 4 each | body A's id, body B's id |
| `0x10` | 16 | `nx, ny, nz` (copied) and `IMP` (copied) |
| `0x20` | 8 | `REF` (copied) |
| `0x28`, `0x2c` | 4 each | motion A's id, motion B's id; an id of `0x7fffffff` is written as 0 |
| `0x30`, `0x32`, `0x34` | 2 each | for `k = 0, 1, 2`: the high 16 bits of `int(1966080000.0 * nA[k]) + 2^31` (a 32-bit sum that wraps) |
| `0x38` | 8 | for each slot `i = 0..3`: the high 16 bits of the float `sep_i` |

(The motion's and body's ids are read whatever `one_body` is.)

**The rows**: for each slot `i < n`, 32 bytes at `0x40 + 0x20 i`: A's row `(u_i[0], u_i[1], u_i[2], eff_i)`, then
B's row `(g_i[0], g_i[1], g_i[2], b_i)` (two bodies) or `(+0, +0, +0, b_i)` (one body); section 8 may replace `b_i`.

**The friction rows** (with friction), `0x80` bytes at `F = 0x40 + 0x20 n`, eight rows of four floats:

| At `F +` | Row (one body: the B parts are `+0`) |
|---|---|
| `0x00` | `t1.x, t1.y, t1.z`, then `dp1` |
| `0x10` | `AT1[0..2]`, then `k22 * qb` |
| `0x20` | `BT1[0..2]`, then `-(k12 * qa)` |
| `0x30` | `t2.x, t2.y, t2.z`, then `dp2` |
| `0x40` | `AT2[0..2]`, then `k11 * qa` |
| `0x50` | `BT2[0..2]`, then `MU'` |
| `0x60` | `h * nA[0], h * nA[1], h * nA[2]`, then `qN` |
| `0x70` | `h * nB[0], h * nB[1], h * nB[2]`, then `(DAMP.a * h) * newC2_3` |

(With `NOTWIST` not 0 the last lanes of rows `0x00` and `0x30` are `+0`, while the last lane of row `0x70` is still
computed, `(DAMP.a * h) * +0`, whose sign is that of `DAMP.a * h`.)

**The extras block** (7.1) at `F + 0x80` with friction, at `F` without.

**The cache**: `C0` and `C1` (sections 5 and 8; 32 bytes at `J+0x10`), and with friction `C2 = newC2` (16 bytes at
`J+0x30`). **The byte** `REF+0x2c` on the path of 6.7.

Nothing else: the routine's frame below `stack` is dead at the return, and the routine returns no value.
