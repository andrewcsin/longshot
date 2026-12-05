# A new particle's initial velocity

An emission module combines the shape's direction, outward motion from the vertical axis, independent diffusion on three axes, and a directed jet. The jet can spread over a cone and can be expressed in world coordinates. A final random percentage scales the combined velocity. Publication advances the particle generator, writes the velocity through the module's output binding and returns the integer **one** to continue emission.

## Guest data

Offsets count bytes. Addresses and integers are little-endian. Pointers, stream stride and binding displacement are unsigned 64-bit words. A vector triple is three consecutive binary32 values, in x, y, z order. A row has four components.

| Owner | Offset | Meaning |
|---|---|---|
| Module | 0x30, 0x38, 0x40, 0x48 | Pointers to specified direction (triple), all-direction speed, horizontal radial speed, diffusion amplitudes (triple) |
| Module | 0x50, 0x58, 0x60, 0x68 | Pointers to directed speed and cone angle in degrees, inline coordinate-space byte, pointer to random percentage |
| Module | 0x70 | Output binding. Displacement at binding + 8, unsigned 32-bit type at binding + 0x14 |
| Particle context | 0, 8, 0x28 | Signed 32-bit particle index, stream descriptor pointer, particle record pointer |
| Particle record | 0, 0x0c, 0x18 | Position triple, shape direction triple, three previously generated diffusion samples |
| Emission arguments | 8, 0x10, 0x18 | Set, emitter and generator pointers |
| Set | 0x70, 0x3a0, 0x3a4 | Three consecutive rows of four floats, all-direction speed scale, directed speed scale |
| Emitter | 0x530, 0x538, 0x540, 0x548 | Pointers to the scale, base-angle and angular-rate triples, then three inline rate factors |
| Generator | 0, 8 | Method table pointer, four consecutive unsigned 32-bit state words |
| Stream descriptor | 0, 0x10, 0x20, 0x24 | Data pointer, byte stride, signed 32-bit lowest and highest dirty indices |

The origin cell in the header contains a pointer to an object with a row at +0x30. The sine and cosine cells each contain a pointer to five binary32 coefficients. Read the live coefficients in increasing address order. The host supplies a validity bit for the fixed basis constants. A change to those constants requires a decline on world or cone calls. Changes to the coefficient values and origin are ordinary inputs.

## Arithmetic

Numbers and ordinary operators below denote binary32, round to nearest, ties to even. Round each ordinary product, sum, difference, quotient and square root separately. `F(a,b,c)` rounds the exact value of `a + b*c` once. Parentheses and operand order matter. A row times a scalar uses the shown order componentwise. A bare zero denotes positive zero. Negation flips the sign bit of its operand, even for zero or a NaN.

With flushing enabled, each subnormal arithmetic or comparison input becomes zero of its own sign. A nonzero exact result of magnitude below the least normal becomes zero of its own sign before rounding. With flushing disabled, gradual underflow applies. Copying a value, selecting one, and flipping its sign leave subnormal bits intact.

For a binary operation use the first signalling NaN, quieted by setting fraction bit 22. Otherwise use the first quiet NaN. Preserve its remaining bits, including sign. Subtraction tests its operands as supplied. For a fused expression, use addend, first factor, second factor in that order **after** the explicit sign changes in the formula. A quiet NaN addend combined with zero times infinity yields the default positive quiet NaN. Invalid arithmetic with no NaN operand also yields that default, bits `0x7fc00000`. For zero products and quotients take the exclusive-or of operand signs. For exact cancellation use positive zero, except that the sum of two negative zeros yields negative zero. Apply this rule to the addend and signed product of a fused expression as well.

A NaN compares unequal to everything. Ordered comparisons with it are false. A square root preserves either zero, quiets a NaN, returns positive infinity for positive infinity and gives the default NaN for a negative nonzero argument. The two nearest-integer operations below retain the sign on a zero result and raise no inexact for discarding a fraction.

Arm status can record invalid for a signalling NaN, conflicting infinities, zero times infinity, zero divided by zero, infinity divided by infinity, or a negative nonzero square root. A quiet scalar comparison signals invalid only for a signalling NaN. The world reflection comparisons and the quaternion threshold comparison signal invalid for either kind of NaN. Finite nonzero divided by zero raises division-by-zero. Finite overflow raises overflow and inexact. An inexact rounded result raises inexact, and tiny inexact results with gradual underflow also raise underflow. Flushing a subnormal input raises input-denormal. Flushing a tiny result raises underflow without adding inexact for that flush. Discarded lanes can raise these flags. Longshot treats all six cumulative bits as already set during the computation. It publishes no change to guest status.

## Random draws

The supported generator has the table `VELOCITY_GENERATOR_TABLE`. Its unsigned-unit method at byte offset 0x20 must match `VELOCITY_UNIT_METHOD`. When signed draws are required, its method at 0x28 must also match `VELOCITY_SIGNED_METHOD`. Unknown dispatch requires an untouched decline.

A draw uses the TinyMT32 transition and tempering with 32-bit unsigned words, logical shifts, bitwise exclusive-or (⊕), and addition modulo two to the power 32. For old state `(a,b,c,d)`, let the mix be `m=(a AND 2147483647) ⊕ b ⊕ c` and its scramble be `x=m ⊕ (m << 1)`. Define `y=d ⊕ (d >> 1) ⊕ x`. The new state is

    ( b, c ⊕ oddMaskOne, x ⊕ (y << 10) ⊕ oddMaskTwo, y )

Both masks are zero for even y. For odd y they are the standard TinyMT32 parameters 2406486510 and 4235788063 respectively. In the new state form `t = first + (third >> 8)`. The output word is `t ⊕ fourth`, with a further exclusive-or of 932445695 if t is odd. A unit draw takes the upper 24 bits of this word and scales by two to the power minus 24, exactly. A signed draw takes one unit draw and computes `F(-1,unit,2)` exactly. Evaluate draws in the order specified below. State advances even when every numerical velocity parameter is zero.

## Shape and diffusion

Read the position's x and z bits, shape direction and diffusion samples from the particle record before the first draw. Let `speed = allDirection * setAllScale`. The initial velocity is `(shape.x * speed, speed * shape.y, speed * shape.z)`.

When the radial speed compares unequal to zero, take the horizontal vector `(position.x,0,position.z,0)`. Its squared length is `(z*z + x*x) + (0 + 0)`. If that length is at most two to the power minus 23, replace x and z with two consecutive signed draws, x first, recompute the squared length and reread the radial speed. An unordered length uses the original position. Multiply the horizontal vector by the refined inverse square root of its squared length. If the length compares equal to zero, replace all four resulting words with positive zero before multiplying by the radial speed. Add the horizontal contribution to velocity x and z, existing component first. Leave velocity y alone.

For each axis i, the new component is `F(velocity[i], F(-1,sample[i],2), diffusionAmplitude[i])`. The samples come from the particle record and consume no generator draws here.

For the pointed-to specified direction `d=(x,y,z,0)`, compute `length=(z*z + x*x) + (0 + y*y)`. A length comparing equal to zero keeps d's original bits. Otherwise multiply d by its refined inverse square root, component first. A space byte equal to one converts this direction by the two transforms below. Every other byte uses the normalized local direction directly.

### Refined inverse square root

For a positive finite magnitude write it as `(1 + fraction / 2^23) × 2^(e-127)` with integer fraction in [0,2^23). This normalization also covers positive subnormals when flushing is off, using an effective e below one. Set j to the high eight bits of fraction. For odd e set `a=2*(128+floor(j/2))+1`. For even e set `a=2*((256+j) OR 1)`. Let b be the largest nonnegative integer with `a*b*b < 2^28`. The estimate has biased exponent `floor((380-e)/2)`, high eight fraction bits `floor((b+1)/2) modulo 256` and fifteen low fraction bits zero.

Quiet an input NaN. Either zero gives its signed infinity and division-by-zero. Positive infinity gives positive zero. Negative nonzero input gives the default NaN and invalid. For length L and estimate r, refine twice. Each refinement computes the rounded product `t=L*r`, then `r * step(r,t)`. The step rounds the exact value `(3 + (-r)*t)/2` once. Its factors zero and infinity in either order yield 1.5. A specialization may decline exceptional arithmetic before publishing.

## World direction

Build the emitter's rotation-scale basis from the three angular inputs. Per axis the angle is `F(baseAngle,rateFactor,angularRate) * radiansPerDegree`. All angle conversion constants are independently rounded from their exact mathematical values, including π/180, 1/(2π), 2π, π and π/2.

Reduce a world angle by computing the nearest integer to `angle * invTau`, ties **even**. The wrapped angle is `F(angle,-tau,turns)`. For this world-space polynomial reflect first about +π/2 if the wrapped angle exceeds +π/2 (use π minus the angle), then about −π/2 if the first folded angle is below −π/2 (use −π minus that angle). Both candidate differences are evaluated. For folded angle u, `z=u*u` and increasing coefficients k of one table, its polynomial factor is

    F(1, z, F(-k[4], z, F(k[3], z, F(-k[2], z, F(k[1], -z, k[0])))))

Sine is u times the sine factor. Cosine is the cosine factor, with its sign bit flipped if either reflection was selected. For the three axes denote their sines by sx, sy, sz and cosines by cx, cy, cz. Let `tilt=(sy,sy,cy,0)*(cz,sz,1,0)`, `side=(sz,cz,0,0)`. The rotation-scale basis rows are

| Row | Components |
|---|---|
| A | `((cy,cy,sy,0) * (cz,sz,-1,0)) * scale.x` |
| B | `((tilt * sx) + ((side * cx) * (-1,1,0,0))) * scale.y` |
| C | `((tilt * cx) + ((side * sx) * (1,-1,0,0))) * scale.z` |

Invert two bases independently, the set's three live four-component rows and the rotation-scale basis just defined. For either basis A, B, C, let next cycle the spatial components to `(y,z,x,w)` and previous to `(z,x,y,w)`. The four determinant terms are `((A * next(B)) * previous(C)) - ((A * previous(B)) * next(C))`. Sum them as `(terms.x + terms.y) + (terms.z + terms.w)`, retaining even the fourth difference.

For a nonzero finite determinant of magnitude `m × 2^e` where 1 ≤ m < 2, let `j=floor(256*m)` and `k=floor((floor(524288/(2*j+1))+1)/2)`. The reciprocal estimate has magnitude `k × 2^(-e-9)` and the determinant's sign. Flush the input first. A NaN is quieted, an infinity yields signed zero, and zero yields signed infinity with division-by-zero. Nonzero magnitude below two to the power minus 128 yields signed infinity with overflow and inexact. With flushing on, finite magnitude at least two to the power 126 yields signed zero with underflow. Quantizing the ordinary estimate raises no inexact.

Refine the reciprocal twice. With estimate r and determinant d, replace r by `r * F(2,-r,d)`. When r and d are zero and infinity in either order, the correction factor is exactly two. Each refinement's outer multiplication rounds separately.

Form the spatial columns `X=(A.x,B.x,C.x,0)`, and Y and Z analogously. In the table, the inverse row equals `reciprocal * F(firstProduct,-left,right)`. The first product rounds separately.

| Row | First product | Left | Right |
|---|---|---|---|
| I | `next(Y) * previous(Z)` | previous(Y) | next(Z) |
| J | `next(Z) * previous(X)` | previous(Z) | next(X) |
| K | `previous(Y) * next(X)` | previous(X) | next(Y) |

For the set basis, the bias is `F(F(I * (-0),-0,J),-0,K)`, with negative zero at all three indicated positions. For the rotation-scale basis, the bias is `F(F((-I) * origin.x,-J,origin.y),-K,origin.z)`. Compute the bias with unmasked rows. If this basis's determinant compares equal to zero, replace all components of its three inverse rows and its bias with positive zero.

The action of each inverse on p is `F(F(I * p.x,J,p.y),K,p.z) + bias`. Apply the set inverse to the normalized specified direction and the rotation-scale inverse to that result. Keep the first three components. There is no renormalization after the two transforms.

## Directed jet

The directed speed is `specifiedSpeed * setDirectedScale`. For cone angle comparing equal to zero, add the directed contribution in a single fused rounding per component. Use `F(velocity.x,d.x,speed)`, `F(velocity.y,speed,d.y)` and `F(velocity.z,d.z,speed)`, where d is the effective direction.

A nonzero or unordered cone angle takes two unit draws. For the first draw r, let `theta=(r+r)*pi`. Reduce it with `turns=nearestAway(theta*invTau)`, ties **away from zero**, and `wrapped=F(theta,turns,-tau)`. If wrapped is less than −π/2, use `u=-pi-wrapped` and sign −1. If it exceeds +π/2, use `u=pi-wrapped` and sign −1. Otherwise use wrapped and sign +1. The two boundary values are unreflected. For either live coefficient table k, use `z=u*u` and the following **scalar** polynomial factor, with factor order as shown.

    F(1, F(-k[4], F(k[3], F(-k[2], F(k[1], -k[0], z), z), z), z), z)

The azimuth sine is u times its sine factor and the azimuth cosine is sign times its cosine factor. For the second unit draw t, let `lower=(angle/(-90))+1`, `polarCos=F(lower,t,1-lower)`, and `squared=F(1,-polarCos,polarCos)`. Replace squared with positive zero only if less than zero, then take its square root. The horizontal and depth weights are the azimuth cosine and sine, respectively, each multiplied by that root. The remaining weight is polarCos. Use true division for the lower bound.

Orient the cone by the shortest rotation from up to d. Append positive zero to the spatial direction and use `up=(0,1,0,0)`. From the products `h=d*up`, take `dot=(h.z+h.x)+(h.w+h.y)` and `onePlus=dot+1`. The cross product is `F(next(up)*previous(d),-next(d),previous(up))`. Let `root=sqrt(onePlus+onePlus)`. The quaternion's spatial components are those of cross divided by root. Its fourth component is `root*0.5`. If `onePlus ≤ 2^-23` select `(1,0,0,0)` instead. The square root and all four quotients can affect Arm status even when this selection replaces them. A zero root can produce invalid for zero divided by zero, and division-by-zero for a finite nonzero numerator. An unordered onePlus keeps the computed quaternion.

For quaternion components x,y,z,w define `twice(a,b)` as the rounded product a*b added to itself. Denote `p=(twice(y,x),twice(z,y),twice(x,z))` and `q=(twice(z,w),twice(x,w),twice(y,w))`. Let plus and minus be their componentwise sum and difference, p first. The diagonal triple is

    (1 - (twice(z,z) + twice(y,y)),
     1 - (twice(z,z) + twice(x,x)),
     1 - (twice(y,y) + twice(x,x)))

The across, up and depth columns are `(diagonal.x,plus.x,minus.z)`, `(minus.x,diagonal.y,plus.y)`, `(plus.z,minus.y,diagonal.z)`. The rotated triple is `F(F(across*horizontalWeight,upColumn,polarCos),depthColumn,depthWeight) + (+0)`. Add its product with directed speed to the existing velocity, velocity first. The addition of positive zero before scaling matters for signed zero.

## Speed variation and publication

Always take one last unit draw. Its factor is `((draw * randomPercentage) / (-100)) + 1`. The result is `(velocity.x * factor, velocity.y * factor, factor * velocity.z)`. Keep the three binary32 bit patterns. A final percentage that is the sole NaN in otherwise ordinary arithmetic supplies its own quieted sign and payload to all three components.

The generator advances once for the final draw, twice more for the horizontal fallback if taken, and twice more for the cone if taken. A successful call publishes the resulting four generator words. For bindings 3, 4 and 5, always store the complete triple at particle-record offsets 0, 0x0c and 0x28 respectively.

For any other type, compute the destination as `streamData + stride * signedIndex + bindingDisplacement` in unsigned 64-bit address arithmetic, sign-extending the index first. Compare the existing stream floats to the proposed components in x, y, z order, old component first. Stop at the first inequality. Equal zeros include opposite signs and, with flushing, a subnormal compared to zero. Any NaN compares unequal. When all are equal, leave both stream and bounds untouched. Otherwise write all three words. Read the signed bounds after the velocity store, then write both `min(oldLowest,index)` and `max(oldHighest,index)`, even if one or both bounds already equal these values. The ordinary integer result on every returning path is one.

Intermediate reads can see a draw's writes. The record's position, shape and three samples precede the draws. The diffusion amplitudes and specified direction follow any radial draws. The cone angle and space mode precede the world conversion. Directed speed follows it. Read the percentage through its module pointer **after** the final draw. The binding, its destination, old stream value and dirty bounds belong to the final publication. Aliased layouts that prevent a staged calculation from proving this order require an untouched decline. The writable private frame and any nested generator workspace are also excluded from inputs and live outputs as described in the interface.

## Required flush-to-zero decline

With flush-to-zero enabled, decline the whole call if the exact magnitude of any speed or shape product, radial or inverse-root refinement product, fused diffusion step, world basis or transform product or fused step, directed or cone product or fused step, cross/root quotient, quaternion doubling product, rotated accumulation or final speed-variation product is in [2^-126 - 2^-150, 2^-126). The lower endpoint rounds to the smallest normal single under ties-to-even. The Arm flushes before rounding here and main rounds first. Either sign requires an untouched decline, even if a later operation hides the difference.
