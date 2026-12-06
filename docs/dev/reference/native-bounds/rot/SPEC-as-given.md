# The transform history's rotation step: behavioural spec

Once per object and update, the game's transform history compares an object's previous transform with its latest one
and turns the change of its rotation into an angle and an axis. The step this kernel does is the middle of that: from
the rotation parts of the two transforms (two 3x3 matrices of binary32 floats) it makes two quaternions, the relative
rotation between them as a unit quaternion `q`, makes `q`'s scalar part `w` non-negative, and takes the rotation axis as
a unit vector. The code around it (reading the matrices, the arc cosine that gives the angle from `w`, the use of the
axis and angle) stays translated game code. This file says what the step computes precisely enough for identical bits,
when it must decline, and what it hands back to the code after it. `INTERFACE.md` gives the C interface, `HARNESS.md`
how a candidate is checked against the game's own code.

## 0. Conventions

**Numbers.** Every value of the step is an IEEE binary64 number (a `double`), handled exactly: every operation below is
one operation with its own rounding (round to nearest, ties to even), in the order written. No reassociation, no wider
intermediate, no fused multiply-add except where one is written.

**Operations.** `a + b`, `a - b`, `a * b`, `a / b`, `sqrt(a)` are the IEEE operations. `fma(a, b, c)` is the fused
multiply-add: the exact value of `a * b + c`, rounded once. `fma(-a, b, c)` is the same with `a`'s sign flipped first
(the exact value of `c - a * b`, rounded once). `-a` is `a` with its sign bit flipped (exact, never a flag).
`-(a * b)` is the product, rounded, then its sign flipped. Comparisons (`<`, `<=`, `>`) are exact comparisons of the
two values.

**Constants.** `0.25`, `-0.5`, `1.0`, `-1.0` are exact. `TINY` is `2^-52` (bit pattern `0x3cb0000000000000`). `eps` is
an input (section 1), read at run time.

## 1. Inputs

- `P`: the previous transform's rotation part, nine binary32 bit patterns `p00 p01 p02 p10 p11 p12 p20 p21 p22`.
- `L`: the latest transform's rotation part, `l00 .. l22` the same way.
- `eps`: a binary64 bit pattern (section 0).
- `fz`: whether flush-to-zero mode is on.

Every entry is first converted from binary32 to binary64 (an exact conversion of the value); below, `p_rc` and `l_rc`
mean the converted values. The index pattern `rc` is a name: `m_rc` of a matrix `M` is the `(3 r + c)`-th of its nine
entries. Nothing is read from or written to memory.

## 2. When the step answers, and when it must decline

The hook calls the kernel only in this float mode: round to nearest, the default-NaN mode off, no exception traps,
flush-to-zero on or off (`fz`), and the inexact flag IXC already set. In that mode the game's processor (Arm, AArch64)
raises these status flags for the operations of section 0 (each operation separately, including the 18 conversions and
the comparisons):

- **IOC** (invalid): an operand is a signalling NaN; `inf - inf` or `inf + (-inf)`; `0 * inf` (also as the product
  inside a fused multiply-add); a fused multiply-add whose exact product is an infinity and whose addend is the
  opposite infinity; `0 / 0`, `inf / inf`; the square root of a number below zero (`sqrt(-0)` is `-0`, no flag).
- **DZC** (divide by zero): a finite nonzero number divided by zero.
- **OFC** (overflow): the rounded result's magnitude exceeds the largest finite binary64.
- **UFC** (underflow): with `fz` off, the exact result is nonzero, of magnitude below `2^-1022` (tiny, judged before
  rounding), and the rounding is inexact. With `fz` on, any nonzero result tiny before rounding: it is replaced by a zero
  of its sign, and UFC is raised.
- **IDC** (input denormal, `fz` on only): an operand is a nonzero subnormal (of the operation's own format: binary32
  for the conversions, binary64 for the rest): it is replaced by a zero of its sign before the operation, and IDC is
  raised.
- **IXC** (inexact): always already set; it does not matter.

**The kernel must decline** (return 0) when, on the way the step takes through section 3:
1. any operation would raise IOC, DZC, OFC, UFC or IDC; or
2. a square root's result is a NaN (the game then takes another path: its own library square root and an error
   report); or
3. a length that section 3.4 or 3.5 compares with `eps` is `+inf` (the game then takes another path).

**Otherwise it answers** (returns 1). Then every operation of the step is the plain IEEE binary64 operation of section 0
with no flag but IXC; nothing is flushed. The flags register does not change, and the kernel reports no flags.

The kernel **may decline more** (for instance every call with a NaN or infinite entry, which the game's data does not
have): a decline is always correct, since the game's own code then does the step. But every decline costs speed, and
the check counts them: the number of calls answered must reach the number in `HARNESS.md`. Section 6 has notes on
tests that are cheap and decline little.

## 3. The step

### 3.1 The quaternion of a matrix

`Q(M)`, for a matrix `M` with converted entries `m_rc`, gives four numbers `(w, x, y, z)`:

```
d  = m00 + m11
t  = ((d + m22) + 1.0) * 0.25          (d + m22 first, then + 1.0, then * 0.25)
hx = fma(m11 + m22, -0.5, t)           (the sum m11 + m22 rounded first, then t - 0.5 * sum with one rounding)
hy = fma(m00 + m22, -0.5, t)
hz = fma(d, -0.5, t)
```

(`t` is `(1 + trace) / 4`; `hx`, `hy`, `hz` are the squares of the vector part's components as the trace method gives
them.) One of four cases is chosen by exact comparisons:

```
if t > hx:
    if t > hy:  case W if t > hz, else case Z
    else:       case Y if hy > hz, else case Z
else:
    if hx > hy: case X if hx > hz, else case Z
    else:       case Y if hy > hz, else case Z
```

Then, with `r` the square root of the chosen value and `k = 0.25 / r` (`0.25` the dividend):

| Case | `r` | w | x | y | z |
|---|---|---|---|---|---|
| W | `sqrt(t)` | `r` | `(m21 - m12) * k` | `(m02 - m20) * k` | `(m10 - m01) * k` |
| X | `sqrt(hx)` | `(m21 - m12) * k` | `r` | `(m01 + m10) * k` | `(m02 + m20) * k` |
| Y | `sqrt(hy)` | `(m02 - m20) * k` | `(m01 + m10) * k` | `r` | `(m12 + m21) * k` |
| Z | `sqrt(hz)` | `(m10 - m01) * k` | `(m02 + m20) * k` | `(m12 + m21) * k` | `r` |

Each difference or sum is rounded, then multiplied by `k` (the difference or sum the first operand). Only the square
root of the chosen value is taken.

`qP = (pw, px, py, pz) = Q(P)` and `qL = (lw, lx, ly, lz) = Q(L)`, in that order (all of `qP` first). Only the order of
the operations on one value matters for its bits; the only thing that crosses from one to the other is the decline
rule (section 2: every operation on the way counts, so both quaternions are always computed in full).

### 3.2 The inverse of `qL`

```
n = lx * lx
n = fma(lw, lw, n)
n = fma(ly, ly, n)
n = fma(lz, lz, n)
```

If `n <= TINY`: `(iw, ix, iy, iz) = (lw, -lx, -ly, -lz)` (no division).
Otherwise: `s = 1.0 / n`, `iw = lw * s`, `ix = -(lx * s)`, `iy = -(ly * s)`, `iz = -(lz * s)`.

(The conjugate divided by the squared norm: the inverse rotation.)

### 3.3 The relative rotation `q = qP * inverse`

Four chains, each evaluated in the order written (each `fma` rounds once; `u`, `v`, `g`, `h` are running values):

```
u = -(ix * px);   u = fma(pw, iw, u);   u = fma(-py, iy, u);   w = fma(-pz, iz, u)
v = px * iw;      v = fma(pw, ix, v);   v = fma(py, iz, v);    x = fma(-pz, iy, v)
g = -(iz * px);   g = fma(pw, iy, g);   g = fma(py, iw, g);    y = fma(pz, ix, g)
h = px * iy;      h = fma(pw, iz, h);   h = fma(-py, ix, h);   z = fma(pz, iw, h)
```

`q = (w, x, y, z)`.

### 3.4 Normalising `q`

```
n = x * x
n = fma(w, w, n)
n = fma(y, y, n)
n = fma(z, z, n)
len = sqrt(n)
```

If `len <= eps`: `q` stays as it is (`q_scaled = 0`).
Otherwise: if `len` is `+inf`, decline (section 2, rule 3). Else `s = 1.0 / len`, and `w = w * s`, `x = x * s`,
`y = y * s`, `z = z * s` (the component first); `q_scaled = 1`.

From here on `w, x, y, z` mean these values (scaled or not).

### 3.5 The sign and the axis

`negative = 1` if `w < 0`, else `0` (`-0` is not below zero).

```
a = y * y
a = fma(x, x, a)
a = fma(z, z, a)
axis_len = sqrt(a)
```

If `axis_len <= eps`: `axis = (+0, +0, +0)`, `axis_scaled = 0`.
Otherwise: if `axis_len` is `+inf`, decline (section 2, rule 3). Else `axis_inv = 1.0 / axis_len`, `axis_scaled = 1`, and

- `negative = 0`: `axis = (x * axis_inv, y * axis_inv, z * axis_inv)`;
- `negative = 1`: `axis = (axis_inv * (-x), axis_inv * (-y), axis_inv * (-z))` (the vector part negated first, so that
  the rotation `(-w, -x, -y, -z)`, the same rotation with a non-negative `w`, gives the axis).

### 3.6 The way on

- `negative = 0`: `ends = 2` if `w > 1.0`, else `ends = 1`.
- `negative = 1`: `ends = 2` if `w < -1.0`, else `ends = 1`.

With `ends = 1` the game goes on to the arc cosine of `|w|` (the rotation's angle is twice that); with `ends = 2` the
angle is 0. (`ends = 2` needs `|w|` above 1 after the scaling of section 3.4, which only rounding could give; the
check's cases have not been seen to reach it. The rule is the game's and holds as written.)

## 4. The flags

When the step answers, it raises no flag but IXC, which is already set (section 2). The kernel returns no flags.

## 5. Values handed back

The code after the step reads more than the axis. The kernel hands back, by meaning (the hook puts each where that code
finds it). There are four ways out: `negative` 0 or 1, each with `ends` 1 or 2. Every value is a binary64 bit pattern
except the four 0/1 or 1/2 facts.

| Field | Value |
|---|---|
| `w`, `x`, `y`, `z` | `q` after section 3.4 (scaled or not), before any sign change: the values section 3.5 starts from |
| `axis[0..2]` | the axis of section 3.5: `+0` in all three when `axis_scaled = 0` |
| `axis_len` | section 3.5's `axis_len` (always computed, also when the axis is zero) |
| `axis_inv` | `1.0 / axis_len`; looked at only when `axis_scaled = 1` |
| `q_scaled` | 1 when section 3.4 scaled `q`, else 0 |
| `axis_scaled` | 1 when section 3.5 scaled the axis, else 0 |
| `negative` | section 3.5's `negative` |
| `ends` | section 3.6's `ends`: 1 or 2 |

Each is a value the step above already computes, with exactly its bits; nothing extra is computed and no flag is
added. The other values the game's code has at the step's end (the converted entries, the constants, the stores the
step makes) are the hook's part: the kernel does not hand them back.

## 6. Exactness notes (not rules: consequences of sections 2 and 3, for a fast implementation)

- **Host arithmetic.** When the step answers, the host's binary64 arithmetic gives the bits: x86-64 SSE2 scalar
  `double` operations with the default MXCSR (round to nearest, no flush, no denormals-are-zero), and a hardware fused
  multiply-add (`__builtin_fma` / `fma()` compiled with FMA3, or `_mm_fmadd_sd`). The compiler must not fuse any other
  multiply and add (`-ffp-contract=on` is one of the builds the check makes): keep contraction off in the file itself
  (`#pragma STDC FP_CONTRACT OFF` and, for clang, `#pragma clang fp contract(off)`), or write every operation so that it
  cannot be contracted. Without a hardware fused multiply-add (`__FMA__` not defined, not AArch64) a build may decline
  every call (`INTERFACE.md`).
- **A sufficient test, operation by operation.** An operation raises none of IOC, DZC, OFC, UFC, IDC and is exact IEEE
  when: its operands are finite (no NaN, no infinity), with `fz` on none of them is a nonzero subnormal, a divisor is
  not zero, a square root's argument is not below zero, and its result is either a normal number of magnitude above
  `2^-1022` (finite) or a zero that is exact. A result of magnitude exactly `2^-1022` (the smallest normal) from a
  multiplication, division or fused multiply-add can be a tiny value that the rounding carried up to it: the Arm judges
  tininess before rounding, so it raises UFC there (and with `fz` on returns a zero): such a result needs a proof that
  it is exact, or a decline. (From an addition or subtraction it is always exact. A nonzero subnormal result with `fz`
  off is fine only when it is exact.) A zero result is exact for an addition or subtraction (an exact
  cancellation, or two zeros), for a product with a zero operand, for a quotient with a zero dividend, for a square root
  of a zero, and for a fused multiply-add when its product has a zero operand and the addend is zero, or when its exact
  value is zero. A host result of zero from a fused multiply-add can also be a nonzero tiny exact value rounded away
  (that raises UFC on the Arm). A simple proof that it is not: every one of the three operands is zero or of magnitude
  at least `2^-480`. Then the exact value `a * b + c` is a multiple of `2^-1064`; if it were nonzero, its magnitude would
  be at least `2^-1064`, above the smallest subnormal `2^-1074`, and the host result would not be zero. So a host zero
  is then an exact zero. A converted entry is fine when it is not a NaN and (with `fz` on) not a nonzero subnormal
  binary32; a comparison is fine when neither operand is a NaN.
- **The still object.** Most calls in the game come from objects that did not turn, or turned very little: `P` and `L`
  are equal or close, `q` is the identity `(1, 0, 0, 0)` or close to it, and in the exactly-equal case the vector part
  comes out as exact zeros from cancelling fused multiply-adds, so `axis_len` is 0 and the axis is zero. A test that
  declines every zero result from a fused multiply-add declines most of those calls: they must be answered.
- **Branches.** The case of section 3.1 and the ways of sections 3.2 to 3.6 depend on the data. For rotation matrices
  the four values `t, hx, hy, hz` add up to about 1, so the chosen one is at least about 0.25; the length in 3.2 and
  3.4 is about 1, so `n > TINY` and `q_scaled = 1`; `axis_scaled` is 1 for a turning object and 0 for a still one.
  Case W is the usual one for an object whose orientation is near the identity; the others occur for other
  orientations (the matrices are whole orientations, not the change between them).
