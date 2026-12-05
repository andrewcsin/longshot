# Two routines of the effect and sound trigger code: what they compute

This file says what two routines of the game compute, exactly enough to reproduce every bit of their results. They
are independent of each other; both are pure computations: neither calls anything, takes a lock, or starts, stops or
queues a sound or an effect. The C interface is `fxt_kernels.h` with `INTERFACE.md`.

1. **The emitter axes**: an effect asset's matrix (three axes and a position) split into unit axes and lengths.
2. **The angle fraction**: the angle between a point, seen from a listener's frame, and one of that frame's axes,
   optionally widened by a spread factor, mapped to a fraction between two angle limits. It is one factor of a sound's
   volume (a cone).

## 0. Conventions (both routines)

- Floats are IEEE 754 binary32 (`float`). Their bits are what is compared; `+0` and `-0` are different results.
- Every arithmetic operation written below rounds its exact result once, to nearest with ties to even:
  `a + b`, `a - b`, `a * b`, `a / b`, `sqrt(x)`. `fma(a, b, c)` is the **fused** multiply-add: the exact value of
  `a*b + c` rounded once. `-x` flips the sign bit (exact). Brackets give the order; nothing else may be regrouped,
  contracted into a fused operation, or split. A value written once and used several times is computed once.
- Conversions: `u2f(n)` an unsigned 32-bit integer to float, rounded to nearest-even; `i2f(n)` a signed 32-bit integer
  to float (all used here are small, exact); `trunc_i(x)` and `trunc_u(x)` a float to a signed / unsigned 32-bit
  integer, rounding toward zero. Section 2.6 gives the input ranges required for an ordinary call. Section 3.3 covers
  other inputs.
- Integer arithmetic on angles is unsigned 32-bit and wraps modulo 2^32. The engine's angle unit: 2^32 is one turn,
  so `quarter = 2^30` and `half = 2^31`.
- **The float context.** The caller calls a kernel only with round-to-nearest, no default-NaN mode, and the status
  bit Inexact (IXC) already set; flush-to-zero may be on or off (given as `fz`). Inexact therefore never needs
  reporting. Every other status bit the routine raises (invalid operation, division by zero, overflow, underflow,
  input denormal) must be reported in `*fpsr` exactly as an Arm CPU raises it, or the call declined.
- **The ordinary domain** is defined per routine below. In it no value is a NaN, an infinity or a subnormal, no
  result is tiny (below 2^-126 in magnitude before or after rounding) and none overflows: so IEEE arithmetic gives
  the Arm CPU's bits, flush-to-zero changes nothing, and no status bit but Inexact is raised. A kernel MUST answer
  every call in the ordinary domain (except the cases section 2 says it must decline). Outside it, a kernel may decline
  any call (write nothing, return 0); it may also answer such a call if it gives the routine's exact bits and status
  bits by the Arm rules (section 3 has the ones that apply).

## 1. The emitter axes

**Input**: a matrix of four rows of four floats, row `i` at byte `16*i`, lane `k` of a row at byte `16*i + 4*k`.
Rows 0, 1, 2 are three axes, each with four lanes `a0, a1, a2, a3` (all four lanes count, the fourth too). Row 3 is a
position (four floats; it is only copied, its bits whatever they are).

**For each axis `i` = 0, 1, 2**, with its lanes `a0..a3`:

    sq0 = a0*a0,  sq1 = a1*a1,  sq2 = a2*a2,  sq3 = a3*a3
    L   = (sq2 + sq0) + (sq3 + sq1)          -- the squared length; this grouping, this order
    S   = sqrt(L)                             -- the length

- When `S > 0`: the reciprocal of the length is refined from the Arm reciprocal-square-root estimate of `L` (section
  3.1) by two Newton steps (section 3.2):

      e0 = rsqrt_estimate(L)
      t1 = rsqrt_step(e0, L*e0)     e1 = e0*t1
      t2 = rsqrt_step(e1, L*e1)     e2 = e1*t2

  and the unit axis is `u_k = a_k * e2` for each of the four lanes k = 0..3 (`-0` lanes stay `-0`).
- Otherwise (`S` is zero: the axis is all zeros of either sign): the unit axis is `(+0, +0, +0, +0)`. `S` is then `+0`.

**Output: 80 bytes**, in this order:

| Bytes | Contents |
|---|---|
| 0x00-0x0f | unit axis 0 (four floats) |
| 0x10-0x1f | unit axis 1 |
| 0x20-0x2f | unit axis 2 |
| 0x30-0x3f | row 3 of the input, unchanged |
| 0x40-0x4f | `S` of axis 0, `S` of axis 1, `S` of axis 2, then `+0` (four zero bytes) |

The matrix values are those at kernel entry. The caller supplies separate output storage and performs the plain
64-byte matrix copy into the object.

**The ordinary domain**: every lane of the three axes (12 floats) is `+-0` or has magnitude in `[2^-31, 2^31)`. Row 3
does not matter. In it every square is zero or in `[2^-62, 2^62)`, `L` is zero or in `[2^-62, 2^64)`, the estimate's
input is a positive normal number, and each Newton step's product `e*(L*e)` lies within a few percent of 1.

## 2. The angle fraction

**Inputs** (`FxtAngleCall`):
- `position`: a point `p = (px, py, pz)`.
- `matrix`: three rows of four floats; row `r` at byte `16*r` holds `m[r][0], m[r][1], m[r][2]` (a 3x3 part) and
  `m[r][3]` (a translation: `tx = m[0][3]`, `ty = m[1][3]`, `tz = m[2][3]`). The matrix maps the listener's frame to
  the world: `world = M * local + t`. The routine takes `p` into the listener's frame: `l = M^-1 * (p - t)`, computed
  as below.
- `table`: 129 rows of 8 bytes; row `r` holds `T[r]` (an unsigned 32-bit angle) at byte `8*r` and `slope[r]` (a
  float) at byte `8*r + 4`. It is the engine's arctangent table (`T[r]` is about the angle whose tangent is `r/128`).
  Read only the row the computation selects. Its values are caller data. The position, matrix and table may overlap,
  and each supplies its bytes as they stood at kernel entry.
- `near_limit`: a float (a small length).
- `spread`: a float `s`.
- `lo`, `hi`: two angle limits (unsigned 32-bit).
- `axis`, `side_axis`: two axis numbers.

**Must decline** (the routine's result then depends on data that are not among its inputs):
- `axis > 2` or `side_axis > 2` (as unsigned 32-bit numbers);
- the determinant `det` of 2.1 is zero (`+0` or `-0`).

### 2.1 The inverse of the 3x3 part

Name the entries `a = m[0][0], b = m[0][1], c = m[0][2], d = m[1][0], e = m[1][1], f = m[1][2], g = m[2][0],
h = m[2][1], i = m[2][2]`.

    C0  = fma(e, i, -(f*h))
    C1  = fma(f, g, -(i*d))
    C2  = fma(d, h, -(e*g))
    det = fma(c, C2, fma(a, C0, b*C1))
    inv = 1 / det

The inverse's nine entries, `r_jk` (row j, column k):

    r00 =    C0 * inv
    r01 = -( fma(b, i, -(c*h)) * inv )
    r02 =    fma(b, f, -(c*e)) * inv
    r10 = -( fma(d, i, -(f*g)) * inv )
    r11 =    fma(a, i, -(c*g)) * inv
    r12 = -( fma(a, f, -(c*d)) * inv )
    r20 =    C2 * inv
    r21 = -( fma(a, h, -(b*g)) * inv )
    r22 =    fma(a, e, -(b*d)) * inv

(`-(x*y)` is the rounded product with its sign flipped; `-( X * inv )` likewise. `f*g` is the same value as `g*f`.)

The translation of the inverse map:

    u0 = fma(-r02, tz, fma(-r00, tx, -(ty*r01)))
    u1 = fma(-r12, tz, fma(-r10, tx, -(ty*r11)))
    u2 = fma(-r22, tz, fma(-r20, tx, -(ty*r21)))

### 2.2 The point in the listener's frame

    l0 = u0 + fma(r02, pz, fma(r00, px, r01*py))
    l1 = u1 + fma(r12, pz, fma(r10, px, r11*py))
    l2 = u2 + fma(r22, pz, fma(r20, px, r21*py))

### 2.3 The angle against the axis

Let `n = (n0, n1, n2)` be the unit vector of axis number `axis`: `(1, 0, 0)`, `(0, 1, 0)` or `(0, 0, 1)` (zeros are
`+0`). With `l = (l0, l1, l2)`:

    x   = fma(l2, n2, fma(l0, n0, l1*n1))     -- the component along the axis
    cx  = fma(l1, n2, -(n1*l2))               -- the cross product l x n
    cy  = fma(l2, n0, -(n2*l0))
    cz  = fma(l0, n1, -(n0*l1))
    yy  = fma(cz, cz, fma(cx, cx, cy*cy))     -- its squared length
    y   = sqrt(yy)                            -- the distance from the axis

The angle `A` (unsigned 32-bit) is the angle between `l` and the axis, `atan2(y, x)` in the engine's unit, taken from
the table:

- If `yy == 0` and `x == 0` (either zero sign): `A = 0`.
- Otherwise choose the case, a ratio `rho` in `[0, 1]` and a base, in this order of tests:

  | Case | Condition | `rho` | `A` from `R = T[row]` and `P` (below) |
  |---|---|---|---|
  | behind, near the axis | `x < 0` and `y <= -x` | `y / (-x)` | `(half - R) - P` |
  | behind, far from it | `x < 0` and `y > -x` | `(-x) / y` | `(R + quarter) + P` |
  | in front, far | `x >= 0` (not `< 0`; `-0` counts here) and `x < y` | `x / y` | `(quarter - R) - P` |
  | in front, near | `x >= 0` and `x >= y` | `y / x` | `R + P` |

  `-x` is the sign-flipped `x`. In the table: `tt = rho * 128` (exact), `row = trunc_i(tt)` (0..128),
  `frac = tt - i2f(row)`, `part = slope[row] * frac`, `P = trunc_u(part)`, `R = T[row]`; all angle sums and
  differences wrap modulo 2^32.
- Then the fold: if `A > half`, `A = 0 - A` (modulo 2^32).

### 2.4 The spread

If `s < 1` and `side_axis != axis`, the angle is widened:

    third  = 3 - axis - side_axis                 -- the third axis number
    sa     = l[side_axis],  if sa < 0 then sa = -sa   -- (a -0 stays -0)
    sb     = l[third],      if sb < 0 then sb = -sb
    hh     = fma(sb, sb, sa*sa)
    hl     = sqrt(hh)
    ratio  = +0                  if hl <= near_limit
           = sa * (1 / hl)       otherwise          -- the reciprocal rounded, then the product
    D      = fma(1 - s, 1 - ratio, s)

- If `D == 0` (either sign): **the answer is `+0`**, whatever the angle and the limits; stop.
- Else `Q = u2f(A) / D`; if `Q > 2^31` then `Q = 2^31` (the float 0x4f000000); `A = trunc_u(Q)`.
  (In the ordinary domain `Q` must not be negative: see the domain below.)

Otherwise (`s` is not below 1, or the two axis numbers are equal) `A` stays as it is.

### 2.5 The answer

- `A <= lo` (unsigned): the answer is `+0`.
- otherwise `A >= hi`: the answer is `1.0` (0x3f800000).
- otherwise: the answer is `u2f(A - lo) / u2f(hi - lo)`.

### 2.6 The ordinary domain of the angle fraction

`axis` and `side_axis` are 0..2, `det` is not zero, and every float read (the three of `position`, all twelve of
`matrix`, `s`, `near_limit`, `slope[row]`) and every float result named in 2.1 to 2.4 (each rounded operation,
`inv`, `Q` too) is `+-0` or has magnitude in `[2^-63, 2^63)`. The following conditions also apply on paths that use
these quantities:

- A table lookup requires `tt` in `[-2^31, 2^31)`, `row` in 0..128 and `0 <= part < 2^32`. The last condition
  applies to the rounded product of the selected slope and `frac`. The slope's magnitude alone cannot guarantee it.
- The spread requires nonnegative `Q` (`-0` qualifies). After the cap its unsigned conversion input is in `[0, 2^31]`.

A call outside these ranges may decline under section 0. An answered call uses the conversion rules below.

Callers pass `s` in `[0, 1]` (1 when there is no spread), limits with `lo < hi <= 2^31`, axis numbers 0..2, and a
matrix that is a rotation (possibly scaled) with a translation of a few thousand units.

## 3. Arm rules used (from the Arm architecture's definitions, not from the game)

### 3.1 The reciprocal-square-root estimate of a positive normal float `L`

With `L`'s biased exponent `E` (8 bits) and its 23 fraction bits `F`:
- the index: if `E` is even, `n = 256 + (F >> 15)` (the top eight fraction bits under a leading 1, in `[256, 511]`);
  if `E` is odd, `n = 128 + (F >> 16)` (the top seven fraction bits under `01`, in `[128, 255]`);
- the estimate of `n`: if `n < 256`, `a = 2*n + 1`; else `a = 2*((n >> 1) << 1) + 2` (that is `((n with its last bit
  cleared) + 1) * 2`). Then `b` is the largest integer in `[512, 1023]` with `a * b * b < 2^28` (start at `b = 512`
  and increase while `a * (b+1)^2 < 2^28`), and `r = (b + 1) / 2` (integer division), in `[256, 511]`;
- the result: sign 0, biased exponent `(380 - E) / 2` (integer division), fraction = the low eight bits of `r` in
  fraction bits 22..15, the other fraction bits 0.

(An input that is zero, negative, a NaN, an infinity or subnormal does not occur in the ordinary domain.)

### 3.2 The reciprocal-square-root step

`rsqrt_step(a, b)` is `(3 - a*b) / 2` computed exactly and rounded **once** (fused). The operands are a float and a
float; neither is infinite or zero in the ordinary domain.

### 3.3 Other rules, for kernels that go beyond the ordinary domain (optional)

- Flush-to-zero (`fz` = 1): a subnormal input operand is read as zero of the same sign and raises input-denormal
  (IDC, 0x80); a result that is tiny before rounding becomes zero of the same sign and raises underflow (UFC, 0x08) and
  not inexact. With `fz` = 0 a tiny result raises UFC only when it is also inexact; tininess is judged before
  rounding (an exact value below 2^-126 that rounds up to 2^-126 is tiny).
- NaNs: a signaling NaN operand raises invalid operation (IOC, 0x01) and is returned quieted; with two NaN operands the
  first operand's NaN is returned (signaling NaNs before quiet ones); `fma(a, b, c)` checks `c` first. The square root
  of a negative number is the default NaN (0x7fc00000) with IOC.
- For a finite input, truncate toward zero first. If the resulting integer fits, return it. In particular,
  `trunc_u(x)` is zero for `-1 < x < 0`, with Inexact and no Invalid from the conversion. An integer outside its
  destination range saturates to the nearer endpoint and raises Invalid (IOC) in place of Inexact. For an unsigned
  result the endpoints are 0 and `2^32 - 1`. An answered call reports IOC if any conversion saturates.

None of this occurs in the ordinary domain.
