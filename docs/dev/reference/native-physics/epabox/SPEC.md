# EPA points-to-box behavior

The routine projects a point set along four components of a transform. It reduces the projections to local minima and maxima, adds a split translation in double precision and biases the two corners outward before storing them as singles.

## Values and layout

A single is IEEE binary32 and a double is IEEE binary64. Memory fields are little-endian. For a positive signed 32-bit count, each consecutive point is a 12-byte triple of singles in x, y, z order. The transform consists of the following fields.

| Byte offset | Contents |
|---|---|
| 0, 16, 32 | Four-single coefficient vectors **A**, **B** and **C**, respectively for x, y and z. |
| 48, 52, 56, 60 | One high translation single for each component, in component order. |
| 64, 68, 72 | Low translation singles for components 0, 1 and 2. Component 3 shares the low single at 72. |

All 76 transform bytes at offsets 0 through 75 are read for a positive count.

The four initial bound words supplied by the caller are the starting lower corner. The starting upper corner is the same four words with their sign bits inverted. This sign change preserves subnormals, signaling NaNs and payloads with either float control and raises no flags.

If the count is zero or negative, store those two starting corners directly. No point or transform is read and no arithmetic or bias is applied. Otherwise compute the two corners below. The only guest write is the box, with 16 bytes for the lower corner at offset 0 and 16 for the upper corner at offset 16. All four components of each corner are stored in order. If the destination overlaps an input, use the entry bytes of that input. The routine has no separate return value.

## Projection and extrema

For each point in increasing index order and each of the four components `j`, calculate the projection as

    projection[j] = (A[j] × x + B[j] × y) + C[j] × z

Each product and each sum rounds independently to single precision. Use the coefficient as the first operand of each product. The two displayed sums group left to right, with their left operands first. For each point and component, take the minimum of (previous lower, projection) and the maximum of (previous upper, projection). Both extrema propagate NaNs. Use the previous bound first, including at the first point. Minimum of two zeros chooses negative zero if either is negative. Maximum chooses negative zero only if both are negative.

## Translation and outward bias

For component `j`, use high translation index `j` and low translation index `min(j, 2)`. Widen each single operand to double before evaluating these sums.

    translation[j] = double(high[j]) + double(low[min(j, 2)])
    corner[j] = translation[j] + double(localBound[j])

The first operands are respectively high and translation. Each sum rounds as a double. Component 3 uses its own local extremum, the high single at byte 60 and the low single at byte 72.

For each double corner, compare it numerically with zero. Modify its IEEE double encoding by adding or subtracting `2^28` as an unsigned 64-bit integer, modulo `2^64`.

| Corner | Add | Subtract |
|---|---|---|
| Lower | Ordered corner less than or equal to zero | Positive corner or NaN |
| Upper | Ordered corner greater than or equal to zero | Negative corner or NaN |

Both signs of zero take the add case for either corner. The magnitude of the step follows the binary64 spacing at the corner. Apply the table to infinities and NaNs as written. It can turn an infinity into a NaN or move a quiet NaN encoding into the signaling range. Interpret the modified bits as a double, narrow it to a single and store that word. Every narrowing has its own rounding.

## Floating-point rules

The rounding mode is nearest, ties to even. In signed-zero flushing mode, each arithmetic, extremum, comparison or conversion input that is a nonzero subnormal becomes a zero of its sign and raises Input-denormal. For arithmetic or narrowing with an exact nonzero magnitude below the destination's smallest normal, the Arm result in that mode is a zero of the result's sign and raises Underflow without raising Inexact for that rounding. The sign-bit flip for the initial upper bound and the integer bias have no float status effect.

For a binary operation with NaNs, take the first signaling NaN if any, otherwise the first quiet NaN, in the written operand order. Preserve sign and payload, set the quiet bit and raise Invalid for a signaling operand. Apply this to products, sums and extrema. With no NaN operand, zero times infinity and addition of opposite infinities produce the positive default quiet NaN and raise Invalid. The comparison with zero is quiet and unordered on NaN, raising Invalid for a signaling operand only. Extrema have no rounding. Under nearest-even, opposite-signed zero addition and finite exact cancellation yield positive zero. Addition of two negative zeros yields negative zero. Products use the XOR of the input signs, including zero products.

Widening finite singles is exact after input flushing. NaN conversions keep the sign and the most significant payload bits in their corresponding positions. Set the destination quiet bit and raise Invalid for a signaling source, even if the bias had just made it signaling. With gradual underflow, tiny inexact results raise Underflow and Inexact, including exact magnitudes just below normal that round to the smallest normal. Exact subnormal results raise neither. Other inexact results raise Inexact, and overflow raises Overflow and Inexact. No operation raises Divide-by-zero. The kernel reports no new flags under the interface's Longshot convention.

## Declining an FZ boundary

Let `N = 2^-126`, the smallest positive normal single. The Arm checks for flush-to-zero before rounding. The current lift can round first and keep a normal result at this boundary. Decline a positive-count FZ call when either condition occurs in any component:

- The exact magnitude of a finite product after input flushing is in `[N − 2^-150, N)`. The exact product of two singles fits in a double. Equivalently, when its gradual single rounds to magnitude `N`, test whether its exact magnitude is less than `N`.
- The magnitude of a double supplied to the final narrowing, **after** the integer bias, is in `[N − 2^-150, N)`. For finite pre-bias corners here this can occur only from a lower corner of exactly `+N` or an upper corner of exactly `−N`. Pre-bias values are on a grid of multiples of `2^-149` near this boundary. The step toward zero from either such corner has magnitude `2^-151`.

At the included endpoint, ties-to-even selects the normal result in the lift. At `N`, the exact result is already normal. At magnitudes below the interval even the lift's rounded result is subnormal or zero and it produces a signed zero. A single sum of two singles cannot land within the interval before rounding because they lie on the single subnormal grid. Double sums of widened singles in this routine are far above the double underflow boundary except at exact zero.

An isolated boundary requires a decline even if subsequent extrema would mask that component or the resident destination already holds the resulting bytes. An implementation may decline other exceptional positive-count cases if its arithmetic cannot prove an exact answer. See INTERFACE.md for the memory and reporting contract.
