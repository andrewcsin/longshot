# Rotations of a skeletal animation: what the three kernels compute

Three routines of a skeletal animation library (NintendoWare g3d's data layout), each computed bit for bit as the game
computes it, or declined (nothing written). Section 1 is the arithmetic every kernel shares and the rule that decides
when a kernel may answer; sections 2 to 5 are the routines. Byte offsets are little-endian; "float" is IEEE-754 binary32.

## 1. The arithmetic and the acceptance rule

### 1.1 Operations

Every operation below is one binary32 operation rounded to nearest, ties to even:

- `a + b`, `a - b`, `a * b`: the sum, difference or product rounded once. A product and the sum that uses it are two
  roundings unless the text says "fused".
- `fused(a * b + c)` (also written `fused(c - a * b)`, `fused(a * b - c)`): the exact value of `a * b + c` (resp.
  `c - a * b`, `a * b - c`) rounded ONCE.
- Multiplying by exactly 1 or -1 and adding a number to itself (doubling) are exact.
- Signed zeros follow IEEE: `+0 + -0 = +0`, `-0 + -0 = -0`, `x - x = +0`, the sign of a zero product is the exclusive
  or of the signs. Where a formula adds a zero on purpose (the fourth float of a row, sections 2.4 and 4.3), that
  addition is part of the result: it turns a `-0` into `+0` in the cases IEEE says.

The kernels run on the host in its default float mode (round to nearest, no flush to zero, no denormals-are-zero). The
game runs with flush to zero on or off; the acceptance rule below makes both give the same bits, so the kernels never
look at the game's float mode.

### 1.2 The acceptance rule (when a kernel may answer)

A value is ACCEPTABLE when it is a zero of either sign, or finite with a magnitude of at least 2^-125 (biased exponent
2 or more). So no NaN, no infinity, no subnormal, nothing in [2^-126, 2^-125).

A call is DONE only when all of these hold, else it is DECLINED (the kernel returns 0 and writes nothing at all):
- every value listed as CHECKED for the routine (inputs read, and the result of every operation listed) is acceptable;
- every product `a * b` listed whose result is zero has a zero operand (a zero product of two nonzero factors
  underflowed);
- every fused result listed that is zero has an exact value `a * b + c` of zero (compute it in binary64: the product of
  two floats is exact there, and the sum is zero only if the exact sum is);
- the routine's own extra conditions (2.2).

The checks are all or nothing: the order in which a kernel tests them does not matter, but it must not write before it
knows the call is done. (Why: under this rule the game's routine raises no float status flag but "inexact", which the
caller already requires set, so a done call needs no status reported.)

Values that are always zero by construction (the fourth float of a vector that the text sets to zero) need no test.

### 1.3 Builds without the needed instructions

The kernels exist for x86-64 with SSE4.1 and FMA (both enabled at compile time, `__SSE4_1__` and `__FMA__` defined).
In a build where either is not enabled, every entry point declines every call (returns 0, writes nothing).

## 2. The additive blend, rotation as three angles (`anim_blend_euler`)

### 2.1 Data

The bone's animation RESULT, 48 bytes at `res`:

| offset | type | meaning |
|---|---|---|
| +0x00 | u32 | flags |
| +0x04, +0x08, +0x0c | float | scale x, y, z |
| +0x10, +0x14, +0x18 | float | translation x, y, z |
| +0x1c | | not read |
| +0x20, +0x24, +0x28 | float | rotation: three angles `a0`, `a1`, `a2` (radians) |
| +0x2c | float | not read by the angle path (the quaternion's fourth value, section 4) |

The bone's blended RECORD at `rec`, of which the routine reads and writes the first 0x48 bytes:

| offset | type | meaning |
|---|---|---|
| +0x00 | 4 floats | the scale sum (the fourth float carried along) |
| +0x10 | 4 floats | the translation sum |
| +0x20 | 4 floats | rotation row U sum |
| +0x30 | 4 floats | rotation row V sum |
| +0x40 | u32 | flag word |
| +0x44 | float | the weight sum |

The library's SINE TABLE at `sincos`: 256 entries of 16 bytes, entry `e` at `sincos + 16 e` holding four floats in this
order: `C[e]` (cosine at the entry), `S[e]` (sine at the entry), `dC[e]` (the cosine's step to the next entry), `dS[e]`
(the sine's step). The table is data the game owns: read whatever it holds.

The weight `w` is a float argument.

### 2.2 Cosine and sine of each angle

For each angle `a` (k = 0, 1, 2; `a = a_k`):
1. `t = a * K`, with the constant `K` = 683565248.0 (the float nearest 2^32 / 2 pi, bits 0x4e22f983).
2. If `|t| >= 2^63` (or `t` is NaN) the call is declined. Otherwise `n` = `t` truncated toward zero to a signed 64-bit
   integer.
3. The entry `e = (n >> 24) mod 256`, taking `n` as a 64-bit two's complement integer (bits 24 to 31 of `n`).
4. The fraction `f = (n mod 2^24) / 2^24`: the low 24 bits of `n` as an unsigned integer, times 2^-24 (exact).
5. `c_k = fused(dC[e] * f + C[e])`, `s_k = fused(dS[e] * f + S[e])`.

### 2.3 The two rotation rows

With `cos0, sin0` (from `a0`), `cos1, sin1` (from `a1`), `cos2, sin2` (from `a2`), seven products:

    pA = sin0 * sin1    pB = cos1 * cos2    pC = cos0 * cos2    pD = cos0 * sin2
    pE = cos1 * sin2    pF = sin0 * sin2    pG = cos2 * sin0

and four fused results:

    U1 = fused(pA * cos2 - pD)      U2 = fused(pC * sin1 + pF)
    V1 = fused(pA * sin2 + pC)      V2 = fused(pD * sin1 - pG)

Row `U = (pB, U1, U2, 0)`, row `V = (pE, V1, V2, 0)`.

### 2.4 The tail: adding the weighted result into the record (shared with section 3)

With `Sc = (scale x, scale y, scale z, 0)` and `Tr = (translation x, y, z, 0)` from the result, and the record's four
4-float vectors `R0` (+0x00), `R1` (+0x10), `R2` (+0x20), `R3` (+0x30), lane by lane (lanes 0 to 3):

    new R0[j] = R0[j] + (Sc[j] * w)
    new R1[j] = R1[j] + (Tr[j] * w)
    new R2[j] = R2[j] + (U[j]  * w)
    new R3[j] = R3[j] + (V[j]  * w)

Each line is a product rounded, then a sum rounded (not fused). Lane 3 is the record's own fourth float plus
`(+0 * w)`: a zero with the sign of `w`, which turns a record's `-0` into `+0` when `w` is positive or `+0`.

    new flag word   = old flag word | ~(result flags)       (32-bit bitwise or with the complement)
    new weight sum  = w + old weight sum

All 0x48 bytes are stored (the new R0, R1, R2, R3, flag word, weight sum). The result, the table and the record do not
overlap (the caller guarantees it).

### 2.5 CHECKED (the acceptance rule of 1.2 applies to each)

- inputs: the three angles; all four floats of each of the three table entries used (12 values); `w`; the three scale
  and three translation floats; all 16 record floats at +0x00 .. +0x3c; the old weight sum.
- products (also the zero-product rule): `a_k * K` (three); `pA` .. `pG`; every `Sc[j] * w`, `Tr[j] * w`, `U[j] * w`,
  `V[j] * w` for lanes 0 to 2.
- fused results (also the zero rule for fused results): `c_k`, `s_k` (six); `U1`, `U2`, `V1`, `V2`.
- sums: the 16 new record floats; the new weight sum.
- and the decline of 2.2 step 2.

The fraction `f` and the integer steps need no check.

## 3. The additive blend, rotation as a quaternion or three angles (`anim_blend_quat`)

If bits 4 and 5 of the result's byte 2 (`res[2] & 0x30`) are both clear, the call is exactly section 2.

Otherwise the rotation is the quaternion `(x, y, z, q)` at +0x20, +0x24, +0x28, +0x2c (`q` its real part). The sine
table is not read. With the doubled values `dx = x + x`, `dy = y + y`, `dz = z + z`, `dq = q + q`:

    products:  xx = x * dx   yy = y * dy   zz = z * dz
               yx = y * dx   zy = z * dy   zx = z * dx
               yq = y * dq   zq = z * dq   xq = x * dq
    t0 = 1 - yy             t1 = 1 - xx
    U = (t0 - zz,  yx - zq,  zx + yq,  0)
    V = (yx + zq,  t1 - zz,  zy - xq,  0)

(each `-` and `+` one rounded operation, in the order written: `(1 - yy) - zz`, not `1 - (yy + zz)`). Then the tail of
2.4 with these rows.

CHECKED: `x, y, z, q`; `dx, dy, dz, dq`; the nine products (also the zero-product rule); `t0`, `t1`; the six row values;
then everything section 2.5 lists for the tail (w, scale, translation, the 16 record floats, the old weight sum, the 12
tail products, the 16 sums, the new weight sum).

## 4. The rotation as three rows of a local matrix (`anim_rot_rows`)

Input: the result at `res` (section 2.1). Output: three rows of four floats (48 bytes) at `out`. The routine returns 1.
`out` may overlap `res`: everything is read before anything is written.

### 4.1 From a quaternion (bits 4-5 of `res[2]` not both clear)

The quaternion `(x, y, z, q)` at +0x20 .. +0x2c. Products, each then doubled (added to itself):

    XX = 2(x * x)   YY = 2(y * y)   ZZ = 2(z * z)
    YX = 2(y * x)   ZY = 2(z * y)   XZ = 2(x * z)
    ZQ = 2(z * q)   XQ = 2(x * q)   YQ = 2(y * q)

    D0 = 1 - (ZZ + YY)    D1 = 1 - (ZZ + XX)    D2 = 1 - (YY + XX)
    P0 = YX + ZQ          P1 = ZY + XQ          P2 = XZ + YQ
    M0 = YX - ZQ          M1 = ZY - XQ          M2 = XZ - YQ

    row 0 = (D0, P0, M2, +0)
    row 1 = (M0, D1, P1, +0)
    row 2 = (P2, M1, D2, +0)

CHECKED: `x, y, z, q`; the nine products before doubling (also the zero-product rule); the nine doubled values; the
three sums `ZZ + YY`, `ZZ + XX`, `YY + XX`; `D0, D1, D2`; `P0 .. P2`; `M0 .. M2`.

### 4.2 From three angles (bits 4-5 of `res[2]` both clear)

The angles `a0, a1, a2` at +0x20, +0x24, +0x28 (+0x2c not read). The library's polynomial coefficients: five floats
`SC[0..4]` at `sin_coef` and five `CC[0..4]` at `cos_coef` (data the game owns: read whatever they hold). Constants
(floats): `INV2PI` = 0.159154937 (bits 0x3e22f983), `TWOPI` = 6.28318548 (0x40c90fdb), `HALFPI` = 1.57079637
(0x3fc90fdb), `PI` = 3.14159274 (0x40490fdb).

For each angle `a` (k = 0, 1, 2):
1. `t = a * INV2PI`; `m = t` rounded to the nearest integer, ties to even (a float).
2. `r = fused(a - TWOPI * m)` (that is `fused((-TWOPI) * m + a)`).
3. `f1 = PI - r`. If `r > HALFPI`: `r = f1`, and the cosine below is negated.
4. `f2 = -PI - r` (with `r` after step 3). If `r < -HALFPI`: `r = f2`, and the cosine below is negated.
   (`f1` and `f2` are computed and CHECKED whether or not they are used.)
5. `q = r * r`.
6. Sine: `u1 = fused(SC[1] - q * SC[0])`, `u2 = fused(q * u1 - SC[2])`, `u3 = fused(q * u2 + SC[3])`,
   `u4 = fused(q * u3 - SC[4])`, `u5 = fused(q * u4 + 1)`, `s_k = r * u5`.
7. Cosine: `k1 = fused(CC[1] - q * CC[0])`, `k2 = fused(q * k1 - CC[2])`, `k3 = fused(q * k2 + CC[3])`,
   `k4 = fused(q * k3 - CC[4])`, `k5 = fused(q * k4 + 1)`; `c_k = k5`, or `-k5` if step 3 or 4 folded the angle.

### 4.3 The rows from the angles

With `(sin0, cos0)`, `(sin1, cos1)`, `(sin2, cos2)` (products rounded one at a time, in the order the brackets give):

    row 0 = ( cos1 * cos2,                 cos1 * sin2,                  -sin1,               +0 )
    row 1 = ( (sin1 * cos2) * sin0 - (sin2 * cos0),   (sin1 * sin2) * sin0 + cos2 * cos0,   cos1 * sin0 + Z(cos0),   Z(sin0) + Z(cos0) )
    row 2 = ( (sin1 * cos2) * cos0 + sin2 * sin0,     (sin1 * sin2) * cos0 - cos2 * sin0,   cos1 * cos0 + Z(sin0),   Z(cos0) + Z(sin0) )

where `Z(v)` is a zero with the sign of `v` (`+0 * v`), and each `+` / `-` between the bracketed terms is one rounded
operation whose operands are the rounded products (row 1, lane 0 is `((sin1*cos2)*sin0) - (sin2*cos0)`). The added zeros are
real operations: `cos1 * sin0 + Z(cos0)` is `+0` when `cos1 * sin0` is `-0` and `cos0` is positive.

CHECKED for the angle path: the three angles; all ten coefficients; per angle `t`, `m`, `r`, `f1`, `f2`, `q`, `u1 .. u5`,
`s_k`, `k1 .. k5` (products `t`, `q`, `s_k` also under the zero-product rule; `r` and the `u`, `k` under the fused
zero rule); the products of 4.3 (`cos1*cos2`, `cos1*sin2`, `sin1*cos2`, `sin1*sin2`, `sin2*cos0`, `cos2*cos0`, `cos1*sin0`, the four products
by `sin0` / `cos0` of `sin1*cos2` and `sin1*sin2`, `cos1*cos0`, `sin2*sin0`, `cos2*sin0`; zero-product rule); and the twelve row values.

## 5. Summary of what each entry point writes

| entry point | done | declined |
|---|---|---|
| `anim_blend_euler`, `anim_blend_quat` | `rec[0x00 .. 0x47]` (all of it) | nothing |
| `anim_rot_rows` | `out[0 .. 47]` | nothing |
