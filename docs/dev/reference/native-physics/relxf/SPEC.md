# Relative placement of two transforms

Given a reference frame and a subject frame, express each subject basis vector and the displacement between the two origins in the reference frame. The three coordinates of each answer are dot products with the three reference basis vectors. A fourth component accompanies each basis vector in memory. The displacement is split into a leading single and a residual single to retain precision when the two origins are close.

## Memory and overlap

All words are little-endian IEEE binary32. Offsets are in bytes. Both inputs have the same 76-byte layout. The result occupies 80 bytes.

| Offset | Reference and subject | Result |
|---:|---|---|
| 0, 16, 32 | Three basis vectors in order, each four consecutive components | Three relative basis vectors in subject order, each four components |
| 48 | High origin components, four words | High displacement components in the order X, Y, Z, Z |
| 64 | Low origin components, three words | Low displacement components in the order X, Y, Z |
| 76 | Outside the input | Four zero bytes |

For each input the read spans are bytes 0 through 59 and 64 through 75, inclusive. The high origin W word at 60 contributes nothing. The physical basis spans include all four components. Only the reference's third basis W participates in arithmetic. An unused component can have any bit pattern, including a signalling NaN, without raising flags through that component.

For accessible overlapping records, the subject's low origin X and Y have their entry values. For **every other input byte**, use its entry value except that a byte overlapping the result's final four bytes has value zero. This byte rule also covers partial-word overlap and input records sharing storage. No other part of the result changes any input to these formulas. All eighty result bytes are observable. The interface delegates overlaps involving the final four bytes and inaccessible records to the translated routine.

## Relative basis

Let `A[i]` be reference basis vector number `i`, and `B[j]` subject basis vector number `j`, numbered from zero. For output vector `j`, select a triple of reference coefficients according to the requested output component.

| Component | First coefficient | Second coefficient | Third coefficient |
|---|---|---|---|
| X, Y or Z, numbered `i` | `A[i].x` | `A[i].y` | `A[i].z` |
| W | `A[2].y` | `A[2].w` | `A[2].w` |

Multiply each coefficient by its corresponding subject component, with the coefficient as the left operand. Denote these three products by `productX`, `productY` and `productZ`, in X, Y and Z order. For **all twelve** components the value is **`productZ + (productX + productY)`**. Round each product and each sum separately to binary32. Operand order inside each pair of parentheses also specifies NaN precedence.

## Relative origin

All operations in this section use binary64 unless a conversion to binary32 is specified. Converting a single to a double precedes its first arithmetic use. Apply the following rules independently for the three axes.

1. For each frame, form the origin coordinate as `wide(high) + wide(low)`, in that order. The displacement on that axis is the subject coordinate minus the reference coordinate. Keep the rounded binary64 displacement, including its sign when it is zero.
2. For output component number `i`, take the three products `delta.x * wide(A[i].x)`, `delta.y * wide(A[i].y)` and `delta.z * wide(A[i].z)` in binary64. Call the results `productX`, `productY` and `productZ`. For **X**, the projected value is `productZ + (productX + productY)`. For **Y and Z**, it is `(productX + productY) + productZ`. The inner subtotal rounds before the outer sum. The order of the outer pair matters when both operands carry NaNs.
3. The high component is the projected value rounded to binary32. The low component is the binary32 rounding of `projected - wide(high)`, with the subtraction rounded to binary64. Store the three high components and an exact copy of the high Z word, followed by the three low components and the zero word.

## Required decline at the smallest single normal

Let `N = 2^-126`, the smallest positive normal single. With flush-to-zero enabled, the call must be declined with the float reason when any of the following has an exact magnitude `v` in

    N − 2^-150 ≤ v < N

- one of the 36 single products of the relative basis (three products for each of the twelve components, the fourth component's included);
- the projected value about to be rounded to the high component, on any axis;
- the double difference about to be rounded to the low component, on any axis.

The exact value of a single product is that of its two operands after input flushing; it is representable in double precision. Every value in the interval is tiny before rounding, so the Arm gives a zero of its sign. Longshot's translated routine rounds first and keeps the smallest normal single of that sign. The decline applies even when a later sum would hide the difference. With gradual underflow it never applies.

Both narrowings can meet the interval. A projected value there makes the Arm's high component zero, and its low component then narrows the same value again. The low component alone meets it when the projected value is near `2^-100` with a residual just below `N`. No sum of singles needs the decline (an exact sum of two singles is a multiple of `2^-149`), and the double products and sums stay far from the double boundary.

## Floating-point rules

Each multiplication, addition, subtraction and width conversion has its own destination precision and rounding to nearest, ties to even. Preserve the grouping above. A multiply followed by an add has two roundings. Widening a finite binary32 value is exact after applying the input flush rule.

- **Zeros and infinities.** Multiplication combines signs by exclusive-or, including for zero and infinity. A sum of two negative zeros gives negative zero. Other exact cancellations under nearest-even give positive zero. Subtraction has the sign behavior of adding the opposite of its right numeric operand. Width conversions retain the sign of zero or infinity. A finite overflow rounded to infinity raises overflow and inexact. Infinity times zero, opposite infinities added, or equal-sign infinities subtracted give the positive default quiet NaN and raise invalid.
- **NaNs.** For a two-operand operation, choose the first signalling NaN in left-to-right operand order if present, otherwise the first quiet NaN in that order. Quiet the chosen value, retaining its sign and payload. Subtraction takes the sign of a selected right NaN as supplied. A signalling NaN raises invalid. Width conversion retains the sign, aligns the fraction's most significant bits, discards excess low bits on narrowing or appends low zeros on widening, and sets the quiet bit. A NaN created without a NaN operand has the quiet bit set, other fraction bits zero and positive sign. The supported controls have default-NaN mode clear.
- **Gradual underflow.** Subnormal operands retain their values. An inexact rounded finite operation or conversion raises inexact. A result that is tiny before rounding and inexact also raises underflow. An exactly representable subnormal requires neither flag.
- **Flush to zero.** In either precision, a subnormal arithmetic or conversion input becomes signed zero and raises input-denormal. Apply this to both operands, including when the other operand is a NaN. For an otherwise finite nonzero result whose magnitude before rounding is below the destination's smallest normal, return its signed zero and raise underflow. This output flush alone does not raise inexact. A zero obtained by exact cancellation is already zero.
- **Status.** Hardware accumulates invalid (bit 0), overflow (2), underflow (3), inexact (4) and input-denormal (7) over all contributing operations. None divides, so none raises divide-by-zero (1). There is no saturation. The Longshot interface supplies the cumulative mask `0x9f` as already set and requires the kernel to report zero on every path. Its numerical acceptance domain, and the required decline above, are in INTERFACE.md.
