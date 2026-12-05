# Particle gravity and air resistance

One call updates four binary32 values in a gravity module. The first is the fraction of velocity retained over this time interval. The other three are the gravity increment in particle coordinates. A local direction is used directly. A world direction passes through two inverse bases, with an origin correction in each space. The two corrections and the determinant's fourth term matter even when their real-number simplifications would be zero.

## Inputs and publication

All offsets count bytes. All records, addresses and words are little-endian. An address occupies eight bytes. A triple occupies twelve bytes, with components in horizontal, vertical and depth order, denoted x, y, z.

| Owner | Offset | Contents |
|---|---:|---|
| Module | 0x30, 0x38, 0x40 | Addresses of a direction triple, a scalar gravity strength, and a scalar air resistance |
| Module | 0x48 | Unsigned coordinate-space byte. Exactly 1 selects world space. Every other value selects local space |
| Module | 0x98 | Air multiplier, one float |
| Module | 0x9c | Gravity increment, three floats |
| Update context | 0x08, 0x10 | Addresses of the emitter set and the emitter |
| Set | 0x70 | Three consecutive rows of four floats forming the supplied basis |
| Emitter | 0x530, 0x538, 0x540 | Addresses of three triples giving axis scales, base angles in degrees, and angular rates |
| Emitter | 0x548 | Three float factors for the angular rates, one per axis |
| Origin object | 0x30 | Four floats, of which the first three give the world origin |

The time argument is a binary32 value. Space-independent inputs are the time, module fields, and the pointed-to resistance, strength and direction. Only world space reads the context, set, emitter, origin and rotation data. The origin object's address is in the eight-byte cell `GRAVITY_ORIGIN_CELL`. The sine and cosine cells in the header each hold the address of five binary32 coefficients. Degree factors belong to the emitter and need not equal the call's time.

Publication order matters for aliases. Read the air input and evaluate the power. Take the direction and strength addresses from the module. Publish the air multiplier before reading the pointed-to strength, the pointed-to direction, the space byte and the world data. Publish the increment after those inputs have been consumed. The interface allows an untouched decline for overlapping reads. In particular, an air input pointing at the previous multiplier has already been consumed by the time the multiplier changes.

## Numerical conventions

Unless a rule says otherwise, each displayed binary operator takes binary32 operands and rounds its exact result once to binary32, nearest with ties to even. Parentheses and the written operand order are significant. Products on either side of an ordinary sum round separately. `F(addend, first, second)` computes the exact sum of the addend and the product of the two factors and rounds once. Unary minus flips the sign bit, even on a zero or a NaN. Copies, selections, sign flips and byte permutations preserve all other bits. Operations on rows apply independently to each component. A scalar following a row applies to every component.

* With flush-to-zero enabled, a subnormal arithmetic input becomes a zero of its own sign. A nonzero exact result smaller in magnitude than the least normal becomes a zero of its own sign **before rounding**. With flushing disabled, gradual underflow applies. These rules also apply to comparisons and conversions at their respective precisions.
* For a binary operation, take the first signalling NaN in operand order and quiet it by setting fraction bit 22. Otherwise take the first quiet NaN. Preserve sign and payload. For subtraction this priority uses the original operands. For a fused operation use addend, first factor, second factor in that order. In the absence of a signalling NaN, a quiet NaN addend and an infinite factor times zero give the default NaN. Invalid arithmetic without a NaN operand also gives the default positive quiet NaN, bits `0x7fc00000`.
* The sign of a zero product or quotient is the exclusive-or of the operand signs. An exact cancellation of unlike signs gives positive zero. Two like-signed zeros retain that sign when added. The same sum rule applies to the addend and the signed product of a fused operation.
* Ordered comparisons with a NaN are false. The reduction's nearest-integer function returns a binary32 integer, ties even, retaining the sign on a zero result. It preserves infinities and quiets a signalling NaN.
* Arm's cumulative status can record invalid operation for a signalling NaN, an ordered greater-than comparison with any NaN, conflicting infinities, zero times infinity, or an invalid quotient. Zero equality signals only for a signalling NaN. A finite nonzero quantity divided by zero raises division-by-zero. Finite overflow raises overflow and inexact. A rounded inexact result raises inexact, and a tiny inexact result with gradual underflow also raises underflow. Flushing a subnormal operand raises input-denormal. Flushing a tiny result raises underflow without adding inexact for that flush. The nearest-integer reduction raises no inexact merely for discarding a fraction. Exception enables are clear. Longshot keeps these cumulative bits as they were at entry, so no cumulative status update accompanies the four words.

## Air multiplier

Let `a` be resistance and `t` time. This operation uses the library's particular binary32 power function. A correctly rounded mathematical power or a platform's usual power function can differ by a bit.

* For the exact bit pattern of positive one as time, return the original resistance word, including an unchanged signalling NaN or a subnormal under flushing. For negative one, use one divided by the resistance under the float rules above.
* The ordinary finite power uses Arm optimized-routines release 23.01's binary32 power with the fast integer-rounding configuration. Its log and exponential polynomial evaluations use fused binary64 products and sums. The intermediate scaled logarithm is multiplied by the time in binary64. The exponential's range reduction rounds to the nearest integer with halfway values **away from zero**. The final conversion rounds once to binary32. The separately linked `gravity_library_power(a,t)` supplies that calculation, including its licensed coefficients. The caller validates the power data in the image. A nonzero negative finite base uses the magnitude and an odd-integer sign for integral time. Nonintegral time with that base produces invalid and the default NaN.
* For zero time the result is one, except that a signalling NaN base gives the quieted NaN. For positive-one resistance the result for a NaN time is one except for a signalling NaN time. For infinite time and unit-magnitude resistance the result is one. Otherwise for infinite time and a non-NaN base, use positive infinity for growth and positive zero for decay, with growth meaning magnitude above one at positive time or below one at negative time. For a NaN time outside the exceptions, or a NaN base with infinite time, the result follows the sum of base and time. For finite nonzero time and a zero, infinite or NaN base, form the base squared, flip that result's sign if the original base has its sign bit set and time is an odd integer, and take its reciprocal if time is negative. The special time values in the first bullet take precedence.
* Library classification uses the input bits. Ordinary finite subnormal bases are normalized with a binary32 multiplication by two to the power 23 before the logarithm, with an exponent adjustment of minus 23. Subnormal time is subject to the input flush when converted to binary64. A kernel may decline any subnormal input, tiny power, overflow, NaN or exceptional power that it cannot reproduce with the selected float control. In particular, the supplied helper uses the host environment. Its exceptional NaN choice and tiny results must be checked before using them. A sufficient ordinary domain uses finite normal operands, zero or normal results, and excludes a result near either end of the normal range. Both time shortcuts can be evaluated independently of that helper.

## Rotation and scale

The world-space basis built from the emitter has rows `A, B, C`. The following computations define all four components of those rows. Retain the fourth component of the supplied set basis as well.

For each of the three axes, the angle in radians is `F(base, factor, rate) * radians`, where `radians` is the nearest binary32 to π/180. The other constants here are the nearest binary32 values to 1/(2π), 2π, π and π/2, each rounded independently from the mathematical value.

For an angle `angle`, let `turns` be the nearest-even integer of `angle * invTau`, then let `wrapped = F(angle, -tau, turns)`. If `wrapped > halfPi`, the first folded value is `pi - wrapped`, otherwise it is `wrapped`. If `-halfPi > firstFold`, the final argument is `-pi - firstFold`, otherwise it is `firstFold`. Both candidate differences are evaluated. Reflect the cosine sign exactly when at least one comparison was true.

Let `u` be the folded argument and `z = u * u`. For either live five-word coefficient vector `k`, the polynomial factor is the following nested expression, ordered from the innermost fused sum outwards.

    F(1, z, F(-k[4], z, F(k[3], z, F(-k[2], z, F(k[1], -z, k[0])))))

Sine is `u * factor(sineCoefficients)`. Cosine is `factor(cosineCoefficients)`, with its sign bit flipped for reflection. The fourth angle is positive zero and its trigonometric results do not enter the basis. Denote the three sines by `sx, sy, sz`, and the cosines by `cx, cy, cz`. Here the letters refer to axes, not scale.

`P,Q` are pairs of binary32 at the header's corresponding rotation addresses. `U,V` are four-component rows at `GRAVITY_ROTATION_C` and `GRAVITY_ROTATION_D`. They supply signed basis coefficients. An implementation specializing for the ordinary rotation may require `P=(-1,+0)`, `Q=(1,+0)`, `U=(-1,1,+0,+0)`, `V=(1,-1,+0,+0)` exactly and decline a change. The emitter's three scales are `scale.x, scale.y, scale.z`.

| Quantity | Componentwise value |
|---|---|
| Tilt | `(sy,sy,cy,+0) * (cz,sz,Q.x,Q.y)` |
| Side | `(sz,cz,+0,+0)` |
| A | `((cy,cy,sy,+0) * (cz,sz,P.x,P.y)) * scale.x` |
| B | `((Tilt * sx) + ((Side * cx) * U)) * scale.y` |
| C | `((Tilt * cx) + ((Side * sx) * V)) * scale.z` |

## Inverse basis and origin

Apply this definition twice. The first inverse uses the three supplied set rows in memory order. The second uses the three rotation-scale rows above.

`next(row)` and `previous(row)` are the two cyclic permutations of the spatial components, carrying the fourth component along. For ordinary data their component indices are (1,2,0,3) and (2,0,1,3), respectively. Their layout in guest data is a byte-selection map. Each low/high pair of eight bytes in the header forms one 16-byte map, CYCLE for next and REVERSE for previous. Output byte number j comes from the byte of the input row indexed by map[j], or is zero if that index is at least 16. Thus the ordinary maps select all four bytes of each named component in increasing byte order. A changed map permits a constant-data decline. The formulas using the maps also define its effect.

**Determinant.** For rows `A,B,C` form the four-component row

    terms = ((A * next(B)) * previous(C)) - ((A * previous(B)) * next(C))

The scalar determinant is `(terms.x + terms.y) + (terms.z + terms.w)`. The fourth difference includes two separately evaluated triple products. Even an identical term on both sides cannot simply be removed when exceptional values are possible.

**Reciprocal.** Start with the Arm binary32 reciprocal estimate of the determinant. For a finite nonzero magnitude written `m × 2^e`, with `1 ≤ m < 2`, let `j = floor(256 m)` and `k = floor((floor(524288 / (2j+1)) + 1) / 2)`. The magnitude of the estimate is `k × 2^(-e-9)`, with the determinant's sign. Special cases take precedence. Flush the input first. Quiet a NaN, map an infinity to signed zero, map either zero to its signed infinity (division-by-zero). A nonzero magnitude below two to the power minus 128 yields signed infinity (overflow and inexact). With flushing on, a finite magnitude at least two to the power 126 yields signed zero (underflow). The quantization of an ordinary estimate itself raises no inexact.

For an estimate `r` define `correction(r,d) = F(2,-r,d)`, except that a zero and an infinity as factors give exactly two, irrespective of sign. Apply `r ← r * correction(r,determinant)` twice, with the product rounded on each application. The second result is the reciprocal factor. These products and corrections are evaluated even for a zero determinant. Zero detection uses floating equality with either sign of zero, after input flushing.

**Cofactors.** Take spatial columns of the three rows, padded by a positive zero. For example `X=(A.x,B.x,C.x,+0)`. Define `Y` and `Z` the same way using their own components. Use the table to form three inverse rows. For each row, form the first product rounded, then the fused difference `F(product, -firstNegativeFactor, secondNegativeFactor)`. Finally multiply **reciprocal factor first** by this fused difference.

| Inverse row | First product | First negative factor | Second negative factor |
|---|---|---|---|
| Across x | `next(Y) * previous(Z)` | `previous(Y)` | `next(Z)` |
| Across y | `next(Z) * previous(X)` | `previous(Z)` | `next(X)` |
| Across z | `previous(Y) * next(X)` | `previous(X)` | `next(Y)` |

Call the three resulting unmasked rows `I,J,K`. Each basis also has a bias row. For the **set** basis the bias is `F(F(I * (-0), -0, J), -0, K)`, where all three signed zeros shown are negative zero. For the **rotation-scale** basis, let `origin` be the global origin triple. The bias is `F(F((-I) * origin.x, -J, origin.y), -K, origin.z)`. Compute each bias with the unmasked rows. If that basis's determinant compared equal to zero, replace all bits of its three rows and its bias by zero. Otherwise keep them. Each basis makes this decision independently.

## Gravity increment

For the masked rows and bias of one inverse, the action on a triple `p` is the row

    transform(p) = F(F(I * p.x, J, p.y), K, p.z) + bias

Only its first three components enter the next transform or final result. In world space the effective direction is the rotation-scale transform of the set transform of the direction triple. In local space the effective direction is the original triple. The scale factor is `time * (strength * hundredth)`, where `hundredth` is the nearest binary32 to the real number 1/100. Store `scaleFactor * effectiveDirection` in x, y, z order, the scalar as first multiplication operand in each component. There is no fourth output component.


## Required flush-to-zero decline

With flush-to-zero enabled, decline the whole call if the exact magnitude of any trigonometric product or fused step, basis or determinant product, reciprocal refinement, cofactor or inverse-row operation, fused bias or transform, strength/time or component product, or the power's final narrowing to binary32 is in [2^-126 - 2^-150, 2^-126). The lower endpoint rounds to the smallest normal single under ties-to-even. The Arm flushes before rounding here and main rounds first. Either sign requires an untouched decline, even if a later operation hides the difference.
