# Cloth damping loop: behavioural spec

The game registers a callback with Havok cloth that runs once a simulation step for each cloth, on a worker thread.
After its wind step, the callback runs a loop over the cloth's particles that damps each particle's velocity. For
every particle it does not skip, the loop computes two powers with the game's own power function (`pow` of single
floats: `pow(base, exponent)`), and both are almost always the same for every particle of a call. The kernel this
spec describes answers that loop from a particle whose two powers the game has just computed, on through the
following particles for as long as their two powers would be the same, and says how many particles it answered. The
game's own code then goes on from the next particle.

This file says what the loop computes, precisely enough for identical bits. `INTERFACE.md` gives the C interface,
`HARNESS.md` the check.

## 0. Conventions

**Arithmetic.** Every value is an IEEE binary32 float, rounded to nearest even. Every operation is one operation with
its own rounding, in the grouping written, except the fused multiply-add below, which rounds once. No reassociation,
no other fusing. `-x` flips the sign bit and nothing else (no rounding, no flush, a NaN keeps its payload).

**Operand order matters for NaNs.** For a two-operand operation `a op b` (add, subtract, multiply, divide): if either
operand is a NaN, the result is the first signalling NaN in the order `a`, `b`, made quiet (bit 22 set); if neither
is signalling, the first quiet NaN in that order, unchanged. An invalid operation on non-NaN operands (`inf - inf`,
`0 * inf`, `0 / 0`, `inf / inf`) gives the default NaN, bits `0x7fc00000` (positive, quiet, zero payload). A finite
non-zero value divided by zero is an infinity of the sign of the quotient.

**Fused multiply-add.** `fma(c; a, b)` is `c + a * b` with the exact product and a single rounding. NaNs: if `c` is
a quiet NaN and one of `a`, `b` is an infinity and the other a zero, the default NaN; otherwise the first signalling
NaN in the order `c`, `a`, `b`, made quiet, else the first quiet NaN in that order. Without NaN operands, `inf * 0`
and an infinite product meeting an infinity of the other sign give the default NaN. An exact zero result has the
usual sign: `+0` unless both the product and `c` are `-0`.

**Negated product.** `nmul(a, b)` is `-(a * b)`: the product rounded (and flushed, below), then its sign bit flipped,
for a NaN too.

**Flush to zero.** When the call's flush-to-zero setting is on, every operand of an operation (comparisons and the
maximum included) that is subnormal is read as a zero of its own sign first, and a result whose exact, unrounded
magnitude is non-zero and below `2^-126` becomes a zero of the result's sign. When it is off, subnormal operands and
results are used as they are (gradual underflow). Negation is never flushed.

**The lift's flush: a class the kernel leaves to the game's code.** Write `N = 2^-126`. Under flush to zero, an
operation whose exact value `v` satisfies `N - 2^-150 <= |v| < N` gives a zero of `v`'s sign by the rule above, while
the game's code as Longshot runs it rounds first, gets `N` of that sign (normal) and keeps it. The kernel must equal
the latter, so it computes none of these: under flush to zero, when a product, a negated product, a fused multiply-add
or a division (section 2) has its exact value in that interval, the particle it belongs to is in the class (section
3 says what the kernel does then). With flush to zero off both give `N`; outside the interval both agree. Sums and
differences of two singles never land there (their exact values are multiples of `2^-149`); the blend ratio never
does either (section 4).

**Comparisons.** `a > b`, `a < b` and `a == 0` read flushed operands; any NaN operand makes them false; `+0 == -0`.

**Maximum.** `max(a, b)`: flushed operands; a NaN operand gives the two-operand NaN rule above (`a` first); two zeros
give `+0` unless both are `-0`; otherwise the larger.

**EPS** is `2^-23` (bits `0x34000000`).

## 1. The data

A call works on four arrays of 16-byte records, record `i` of each 16 `i` bytes after the first one, and a settings
block. All floats are little-endian binary32.

| Record | Bytes | Meaning |
|---|---|---|
| velocity | +0, +4, +8, +12 | the velocity, four lanes `vel[0..3]`; all four are damped and stored |
| weight | +0, +8 | the particle's weight `w` (zero: the particle is skipped) and its radius `rho`; the other bytes are not read |
| position | +0, +4, +8 | the particle's position `(px, py, pz)`, relative to the anchor; +12 is not used |
| previous | +0, +4, +8 | its position at the previous step `(qx, qy, qz)`; +12 is not used |

| Settings bytes | Meaning |
|---|---|
| +28 | the damping `k` |
| +32, +36, +40 | a point `P = (Px, Py, Pz)` |
| +44, +48, +52 | a direction `D = (Dx, Dy, Dz)` |
| +68, +72, +76 | a pull `G = (Gx, Gy, Gz)` |

The call's own values, fixed for the whole loop: the anchor `A = (Ax, Ay, Az)`; `inv`, the reciprocal of the time step;
`ns`, the negated blend strength; `floor`, the smallest radius the blend uses (0.005 in the game); the mode (plain or
blend); the flush-to-zero setting; and, for the current particle, the two powers `pa` and `pb` the game's power
function has just returned.

## 2. A particle's terms

For a particle with records `vel`, `w`, `rho`, `p`, `q`:

**World position.** `X = Ax + px`, `Y = Ay + py`, `Z = Az + pz` (the anchor is the first operand).

**Blend factor `t`.** In plain mode `t = +0`. In blend mode:

| Step | Value |
|---|---|
| radius | `m = max(rho, floor)` |
| offsets | `ey = Py - Y`, `ex = Px - X`, `ez = Pz - Z` |
| first term | `s = ey * Dy` |
| second term | `s' = fma(s; Dx, ex)` |
| projection | `s'' = fma(s'; Dz, ez)` |
| ratio | `r = (m + s'') / (m + m)` |
| clamp | `t = +0` if `r < 0`; otherwise `t = 1` if `r > 1`; otherwise `t = r` (the bits of `r` as they are, a NaN included) |

**The power arguments.** `ga = 1 - k`, with `k` read from the settings at this particle's turn, and
`gb = fma(1; ns, t)`. The game raises both to the same exponent, fixed for the call: `pa = pow(ga, e)`,
`pb = pow(gb, e)`. The kernel never computes a power (section 3).

**The damping amount.** `d = fma(1; -pa, pb)`, that is `1 - pa * pb` with one rounding, where `-pa` is the negation
(a NaN `pa` enters with its sign flipped). The particle moves only when `d > EPS`; then, with `nd = -d`:

| Step | Value, per lane or per axis |
|---|---|
| previous world position | `QX = Ax + qx`, `QZ = Az + qz`, `QY = Ay + qy` (anchor first) |
| displacement | `ex = X - QX`, `ey = Y - QY`, `ez = Z - QZ` |
| scaled displacement | `ux = d * nmul(inv, ex)`, and the same for `y`, `z` (`d` first, then `inv` first inside) |
| damped velocity | `r[l] = vel[l] + (vel[l] * nd)` for lanes `l = 0..3` (`vel[l]` first in both) |
| correction | `cx = inv * (w * ux)`, the same for `y`, `z`; lane 3's correction is `+0` |
| first sum | `r[l] = r[l] + c[l]`, lanes 0 to 3, lane 3 adding `+0` |
| pull | `hx = d * nmul(Gx, w)`, the same for `y`, `z`; lane 3's is `+0` |
| second sum | `r[l] = r[l] + h[l]`, lanes 0 to 3, lane 3 adding `+0` |

The particle's velocity record becomes `r[0..3]` (16 bytes). A particle that does not move keeps its record as it
is (no store at all). Lane 3 is computed like the others: `((vel[3] + vel[3] * nd) + 0) + 0`, which turns a `-0`
into `+0` and flushes as any sum does.

## 3. The loop, and what the kernel answers

**The game's loop**, for each particle in order: if `w == 0` (the comparison above: a subnormal `w` under flush to
zero counts as zero, a NaN does not), nothing; otherwise it computes the terms of section 2 in this order: the world
position, the blend factor, `ga`, `pa`, `gb`, `pb`, then `d` and, if `d > EPS`, the new velocity.

**The game's power function is pure:** its result depends only on its two arguments and the float control, and it
changes nothing anyone reads. So a particle whose `ga` and `gb` have the same bits as an earlier particle's in the same
call gets that particle's `pa` and `pb` again, and the same `d`.

**The kernel** is called for the current particle (the first record of each array the call names), which the loop
did not skip, right after the game computed its `pa` and `pb`:

1. Compute `d` from the given `pa` and `pb`, and the current particle's world position, `t`, `ga0` and `gb0` as in
   section 2. Update its velocity if `d > EPS`. If `d` or any operation of the current particle is in the lift's
   flush class (section 0), decline instead (`GLUE_DAMPING_NARROW` in INTERFACE.md), having written nothing.
2. For each following particle `i = 1, 2, ...` up to the call's count: if `w == 0`, nothing (the particle is
   answered, as the game's loop would leave it). Otherwise compute its world position, `t`, `ga` and `gb`. If the bits
   of `ga` differ from `ga0`'s or those of `gb` from `gb0`'s, **stop**: the answer is `i` particles. Otherwise update
   its velocity with the same `d` if `d > EPS`. If any operation of particle `i` (its world position, `t`, `ga`, `gb`
   and, when it moves, its update) is in the lift's flush class, stop before it: the answer is `i` particles, and
   particle `i`'s record is not written.
3. Having gone through all of them, the answer is the count.

The kernel may also stop earlier, before any later particle `i >= 1`, for any reason of its own (a value it does not
handle, for example): the answer is then `i`, and the game's code computes particle `i` and the rest, its powers
included. Stopping is always exact. It may not stop inside a particle or after writing a record it then wants back.

In plain mode `t` is `+0` for every particle, so `gb` is `fma(1; ns, +0)` every time and `ga` is the same `1 - k`: one
call answers the whole loop. In blend mode `gb` follows `t`, and the kernel answers runs of particles whose factor
clamps to the same value (or every particle, when `ns` is a zero).

**What the kernel reads is constant during the call** as long as nothing it stores lands on something it reads:
INTERFACE.md makes the kernel decline when the velocity records overlap any of the other data, so `k`, `w` and the
rest keep their values for the whole call, and nothing else in the loop writes memory.

## 4. Edge cases, stated once

- `pa`, `pb`, `ns`, `inv`, the anchor and the data may be any bits: infinities, NaNs (signalling or quiet, either sign),
  subnormals, signed zeros. Each operation follows section 0; nothing is special-cased beyond it.
- `d` that is a NaN, or not above `EPS`: no particle of the run moves (the comparison is false).
- `t`: a NaN `r` is neither below 0 nor above 1, so `t` is that NaN. The ratio `r` is an ordinary result of a
  division: under flush to zero it is flushed by the rule of section 0 before the clamp sees it. `r` is in fact never
  subnormal: `m` is at least `floor`, a normal number, so the numerator `m + s''` is zero or at least about
  `2^-24 m` in magnitude, and `|r|` is zero, at least `2^-25`, infinite or a NaN.
- `w` is read for the skip test and again in the correction and the pull; it is the same value each time.
- A weight of `-0` skips the particle; a NaN weight does not.
- Equality of `ga`, `gb` is of their bits: `+0` and `-0` differ, two NaNs are equal only with the same bits.

## 5. Float status

A kernel reports none. Longshot's lift raises none of the Arm's cumulative status flags (Invalid, Divide-by-zero,
Overflow, Underflow, Inexact, Input-denormal), so the kernel is told every flag is set already and the guest's status
is left as it was. For the record: the loop's sums and products raise Inexact on most particles, Input-denormal and
Underflow where flush to zero meets subnormals, Invalid on signalling NaNs and invalid operations, Divide-by-zero in
the blend ratio when `m` is zero. None of them decides an answer here.
