# A body's world box

The result encloses an oriented box in world coordinates. Compose its local axes and centre with the body's transform, grow the box by its skin and the physics padding, then form lower and upper corners around the translated centre. Each corner has **four** components. The fourth uses the same projection as the first three and has its own high translation component.

## Data

All fields are little-endian. Each number in the layout is a byte offset. A single is IEEE binary32 and a double is IEEE binary64. Input fields and the box may be unaligned.

| Object | Fields |
|---|---|
| Shape | Skin radius at 104. Four vectors of four singles beginning at 128, 144, 160 and 176. The first three vectors each contain one local axis followed by its half width. The last contains the local centre and an unused fourth word. |
| Body transform | Four-component coefficient vectors **A**, **B**, **C** at 0, 16 and 32. Four high translation components at 48. Three low components at 64. The word at 76 must be readable and has no numerical role. |
| Physics constants | Four readable words at 80. The first two are the padding pair. The remaining two have no numerical role. |
| Destination | Lower corner at 0, upper at 16, each four singles in component order. |

Use the field values at entry, including when the output overlaps an input. An answered call writes exactly 32 bytes. There is no scalar result. The private working frame and inaccessible memory are handled by the interface.

## Composition

In the formulas below, a single-precision operation rounds once. Products are independent of adjacent sums. The grouping and operand order shown apply to all four components, numbered from zero.

For each local triple `(x,y,z)`, define its projected component as

    project(j, x,y,z) = (C[j] × z) + ((A[j] × x) + (B[j] × y))

Apply this formula separately to the three local axes and the local centre. Denote the results by **axisX**, **axisY**, **axisZ** and **offset**. Projection does not use a triple's fourth word.

For component `j`, let `k = min(j,2)`. The compensated translation combines the projected centre with the old high and low parts. Compute these quantities in single precision.

    small[j]    = offset[j] + low[k]
    newHigh[j]  = high[j] + small[j]
    residual[j] = small[j] − (newHigh[j] − high[j])

The stored low translation consists of the first three residuals. Component three's own residual can affect Arm status during composition, but its value is discarded. The world-space centre used for both corners is **double(newHigh[j]) + double(residual[k])** with one double-precision addition. In particular, component three reuses the third residual *after compensation*.

## Padding and corners

The inflated half width of each local axis is **half width + radius**, rounded to single. A fourth evaluation **padding[0] + radius** has an unused value and can affect Arm status. A negative width, skin or padding receives precisely the same arithmetic as a positive one.

For component `j`, compute the three projected widths in single precision. For each axis, multiply the projected axis component (left operand) by its inflated half width (right operand), then clear the product's sign bit. Name these values **widthX**, **widthY** and **widthZ**. The single-precision extent is

    extent = (padding[j mod 2] + widthX) + (widthY + widthZ)

Widen the extent to double. The double lower endpoint is **centre − double(extent)** and the upper endpoint is **centre + double(extent)**. Apply the following adjustment to each endpoint, including exactly representable values. Let `encoding` be its unsigned 64-bit representation and `step = 2^28`.

| Endpoint | Add step to encoding when | Subtract step when |
|---|---|---|
| Lower | Endpoint compares less than or equal to zero | Positive or unordered |
| Upper | Endpoint compares greater than or equal to zero | Negative or unordered |

Use unsigned arithmetic modulo `2^64`. Reinterpret the adjusted bits as a double and convert to single. Classification for the conversion uses the adjusted bits. This rule covers both signs of zero, infinities and NaNs.

## Required decline at the smallest single normal

Let `N = 2^-126`, the smallest positive normal single. With flush-to-zero enabled, the call must be declined with `PHYSICS_WORLDBOX_FLOAT` when any of the following has an exact magnitude `v` in

    N − 2^-150 ≤ v < N

- a projection product `A[j] × x`, `B[j] × y` or `C[j] × z` of either local axis triple or of the local centre, for any of the four components;
- a width product, projected axis component times inflated half width, before its sign is cleared, for any axis and component;
- an adjusted endpoint, the double about to be converted to single, at either corner and in any component.

The exact value of a product is that of its two operands after input flushing; it is representable in double precision. Every value in the interval is tiny before rounding, so the Arm gives a zero of its sign. Longshot's translated routine rounds first and keeps the smallest normal of that sign. The decline applies even when a later sum, absolute value or conversion would hide the difference, and to the fourth component as to the others. With gradual underflow this decline never applies.

The endpoints are sums of widened singles, so every finite unadjusted endpoint is a multiple of `2^-149`. An adjusted endpoint reaches the interval only from a lower endpoint of exactly `+N` or an upper endpoint of exactly `−N`: the step towards zero then leaves a magnitude of `N − 2^-151`. No single sum or difference needs the decline, because an exact sum of two singles is a multiple of `2^-149`, and the double sums are far from the double boundary.

## Floating-point rules

Round to nearest, ties to even. The two supported modes preserve NaN payloads and mask traps. Inputs, intermediate sums, differences, products and both width conversions are subject to the following rules.

- With flush-to-zero enabled, each subnormal arithmetic, comparison or conversion operand becomes zero with its original sign and raises input-denormal. Process operands before selecting a NaN. Copying a word, clearing a sign bit and adjusting an integer encoding operate on the bits.
- For binary arithmetic, select the first signalling NaN in the written operand order, quiet it and raise invalid. Otherwise select the first quiet NaN. Preserve its sign and other fraction bits, including the sign of a selected second operand of subtraction. With no NaN operand, zero times infinity, addition of opposite infinities and subtraction of equal-sign infinities yield the positive default quiet NaN with only the quiet fraction bit set and raise invalid.
- Products take the exclusive-or of the operand signs. For the numeric part of subtraction reverse the second operand's sign. Equal-sign zeros add to zero of that sign. Exact cancellation, including opposite-sign zeros, gives positive zero.
- Converting a NaN preserves its sign, aligns its fraction at the high end of the destination fraction field and sets the quiet bit. A signalling input raises invalid. Finite widening after input flushing is exact. Infinities retain their sign under conversion. The bias comparisons are quiet and unordered on NaN. A signalling NaN comparison raises invalid.
- Round each exact finite result in its own precision. Inexact rounding raises inexact, and overflow after rounding gives signed infinity and raises overflow and inexact. Test for tininess before rounding. With gradual underflow, tiny inexact results raise underflow and inexact, even when rounded to the smallest normal. Exact subnormals are representable. With flush-to-zero enabled, an exact nonzero result smaller in magnitude than the smallest normal becomes signed zero and raises underflow without adding inexact for that flush.
- These operations can raise invalid, input-denormal, overflow, underflow and inexact on Arm. No operation divides. Longshot treats all cumulative flags as already set for the kernel and leaves the guest status unchanged. The restricted numerical domain and the float decline, required for the class above and optional elsewhere, are defined in INTERFACE.md.
