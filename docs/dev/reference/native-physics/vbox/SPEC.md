# Box of a transformed convex vertex set

The result is the pair of four-component corners of an axis-aligned box. Each vertex has three coordinates. Each contributes to all four components of each corner. The transform separates the orientation from a translation stored in two parts. The box is accumulated in local coordinates, translated in double precision and widened outwards when stored in single precision.

## Data at entry

All fields use little-endian byte order. A single is IEEE binary32 and a double is IEEE binary64. There is no alignment precondition.

| Input | Byte layout |
|---|---|
| Vertex descriptor | Signed 32-bit byte displacement at 0, signed 32-bit vertex count at 4. For a nonzero displacement, sign-extend it to 64 bits and add it to the descriptor's own address modulo `2^64` to obtain the address of vertex zero. A zero displacement denotes a null vertex array. |
| Vertex array | Consecutive triples of singles in x, y, z order. The stride is 12 bytes. |
| Transform | Three four-single coefficient vectors at 0, 16 and 32, one for each input coordinate. Four high translation components at 48 and three low components at 64. The last field ends at byte 76, exclusive. |
| Initial lower corner | Four raw single words provided by the caller from a shared bound. They are inputs even for a nonempty set. |
| Destination | Lower corner at 0, upper corner at 16. Each occupies four consecutive singles, in component order, including the fourth component. |

An unavailable descriptor gives a range decline. A readable descriptor with a negative count gives a count decline and requires no further guest access. A zero count needs neither the vertex array nor the coefficient vectors. Translation and the initial corners still participate in the full calculation. A positive count needs the entire vertex array and all coefficients. A null array with a positive count or any unavailable required span gives a range decline. All input values are those at entry, even if the destination overlaps them. The only guest write is the 32-byte box. The routine returns no value.

## Local extrema

For each component, the initial lower bound is its supplied initial word. Its initial upper bound is the same word with its sign bit inverted. This sign change applies to every bit pattern, including zeros and NaNs, without quieting a NaN or raising a status flag.

Write the three coefficient vectors as **A**, **B**, **C**. For vertex coordinates `(x,y,z)`, the value for component `j` is

    productX = A[j] × x,   productY = B[j] × y,   productZ = C[j] × z
    projection = productZ + (productX + productY)

Each product and each sum rounds separately to single precision. The written left operand comes first for NaN selection. Visit the triples in increasing index order. For each projection take the minimum of (previous lower bound, projection) and the maximum of (previous upper bound, projection). Both are NaN-propagating extrema. The previous bound is the first operand even on the first vertex. For an empty array the two initial corners are already the local extrema.

## Translation and storage

For component indices zero through three, the low translation indices are respectively zero, one, two and **two**. Convert each operand below from single to double before using it.

    position[j] = double(high[j]) + double(low[lowIndex[j]])
    corner[j]   = position[j] + double(localBound[j])

Each sum rounds to double. Compute the corner once for each of the two local bounds. The translation is common to both. The translation sum's first operand is the high part, and the corner sum's first operand is the position.

Apply the following bias separately to each resulting double. Let `U` be its unsigned 64-bit encoding, and let the step be `2^28` units of that **integer encoding**. Select the step using the original floating-point value.

| Corner | Add the step to U when | Subtract the step otherwise |
|---|---|---|
| Lower | the value is ordered and less than or equal to zero | positive or unordered |
| Upper | the value is ordered and greater than or equal to zero | negative or unordered |

Use integer arithmetic modulo `2^64`, then reinterpret the adjusted encoding as a double. Convert that double to single under the float rules below. Even an exact endpoint receives the bias. Both signed zeros compare equal to zero. Infinities and NaNs also receive the bit adjustment. Classify the **adjusted** bits anew for the final conversion.

### Required decline at the smallest single normal

Let `N = 2^-126` and let `d` be any of the eight biased double corners about to convert to single. With flush-to-zero enabled, decline the whole call with `PHYSICS_VBOX_LIFT_NARROW` if **any** component satisfies

    N − 2^-150 ≤ |d| < N

The lower endpoint is the midpoint between the largest subnormal single and the smallest normal single. Ties-to-even rounds that midpoint to the normal. Every magnitude in this interval is tiny before rounding, so the Arm produces zero of the corner's sign. Longshot's translated routine rounds first and keeps the smallest normal of that sign. The caller must run the translation on the original guest state. With gradual underflow this decline reason never applies.

For this box there is an equivalent test on the sum of position and local bound **before the outward bias**, using the specified sums under guest float controls. A lower corner of exactly `+N` or an upper corner of exactly `−N` puts that component in the interval. Every finite pre-bias corner is a sum of widened singles and is a multiple of `2^-149`. Rounding each sum to binary64 preserves that spacing or coarsens it. Only the step towards zero from magnitude `N` can reach the interval on that grid.

### Required decline for a product at the smallest single normal

With flush-to-zero enabled, decline the whole call with `PHYSICS_VBOX_FLOAT` if any product of the local extrema, `A[j] × x`, `B[j] × y` or `C[j] × z` for any vertex and any of the four components, has an exact value whose magnitude satisfies

    N − 2^-150 ≤ |p| < N

The exact value is the product of the two operands after input flushing. It is representable in double precision, so the test on the widened product is exact. Every such product is tiny before rounding, so the Arm gives a zero of the product's sign. Longshot's translated routine rounds first and keeps the smallest normal of that sign. The decline applies even when a later sum, extremum or conversion would hide the difference, and it applies to the fourth component as to the others. When a corner also meets the narrowing condition above, `PHYSICS_VBOX_LIFT_NARROW` takes precedence. With gradual underflow this decline reason never applies. No sum of the routine needs it: an exact sum of two singles, or of two widened singles, is a multiple of `2^-149` and never lies in the interval.

## Floating-point rules

The supported controls are round-to-nearest, ties-to-even, with NaN payloads preserved and exceptions untrapped. Flush-to-zero can be on or off. The same rules apply to both precisions.

- At a floating arithmetic operation, extremum, comparison or conversion, flush-to-zero replaces a nonzero subnormal operand by a zero of its sign and raises input-denormal. Check both operands before choosing a NaN. Bit copies, sign inversion and the integer bias operate on the encoding directly.
- For a binary arithmetic operation or an extremum, choose the first signalling NaN in operand order, set its quiet bit, preserve its sign and remaining payload, and raise invalid. Otherwise choose the first quiet NaN in operand order. An invalid product (zero times infinity) or sum (oppositely signed infinities) with no NaN input gives the positive default quiet NaN, whose only fraction bit is its quiet bit, and raises invalid.
- For other products use the exclusive-or of operand signs, including a zero or infinite result. A sum of opposite signed zeros is positive zero, and two negative zeros sum to negative zero. Exact cancellation of nonzero values gives positive zero. For extrema of equal zeros, minimum retains a negative sign if either operand has it, maximum only if both have it. Other ordered extrema give the smaller or larger operand exactly.
- Widening a finite single is exact after input flushing. For either width conversion of a NaN, preserve its sign, align the fraction fields at their most significant bit (pad or discard low bits), and set the destination quiet bit. A signalling input raises invalid. An infinity converts to the infinity of its sign. The comparisons used to select the bias are quiet. NaNs are unordered and only a signalling NaN raises invalid.
- For finite arithmetic or a narrowing conversion, round the exact result once to the destination precision. An inexact rounded result raises inexact. Overflow after rounding gives the infinity of the result's sign and raises overflow and inexact. Tininess is evaluated **before rounding**. With flush-to-zero off, a tiny inexact result raises underflow and inexact, even if rounding reaches the smallest normal. Exact subnormals then remain representable. With flush-to-zero on, a tiny nonzero exact result becomes a zero of that exact result's sign (+0 for a positive result, −0 for a negative result). This output flush raises underflow without an additional inexact flag. Exact zero keeps its prescribed sign. These operations do not divide.
- Cumulative flags on the emulated Arm can therefore include invalid, overflow, underflow, inexact and input-denormal. Longshot's lift leaves cumulative flags alone. The interface supplies all six as already set and the kernel reports zero new flags. Exceptional operand and result **values** still follow the rules above whenever the kernel answers.
