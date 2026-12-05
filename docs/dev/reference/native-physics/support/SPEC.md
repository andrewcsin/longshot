# Support point of a small convex shape

A support point is a vertex farthest along a specified direction. The answer occupies four little-endian words. The first three are the original coordinate bits at the selected vertex label. The fourth is that label's 32-bit representation with the mask `0x3f000000` applied by bitwise OR. Equal projections are common, including every projection for a zero direction. The grouping and tie rules below determine the label in those cases.

## Geometry and labels

The descriptor consists of two consecutive signed 32-bit integers. The first is a byte displacement relative to the address of the descriptor itself. It can be negative. Zero denotes a null array. The second integer is the vertex count. Each vertex occupies 12 bytes, three binary32 coordinates in x, y, z order. The direction occupies 16 bytes, four binary32 components in x, y, z, w order. The result may overlap the descriptor, direction, tables or vertex storage. All input bits needed for the result are those at entry.

The current grouping policy must be verified by the host. A different policy declines. The kernel also declines a nonpositive count. In the verified policy, the low two bits of the count specify the initial grouping described below. The three-vertex shortcut tests equality with positive three. For a nonpositive count the same initial grouping can still read vertices, and the signed count admits no further group. The translated routine handles that case, including any guest fault.

Four initial labels, eight signed one-byte choices for a triangle, a padding block and a round block are module data. Use their current contents. The word at byte 48 of the padding block supplies the padding score. The eight-byte span starting there must be available when padding is used. At byte 64 of the round block are four unsigned 32-bit label increments and at byte 80 are four unsigned 32-bit label offsets. Only groups after the initial grouping use this block. An initial label may differ from a round offset. All label arithmetic wraps modulo two to the power 32. At the final lookup, interpret the selected label as signed, multiply by 12 in wide arithmetic and add to the vertex base. This lookup can be outside the original array when tables have changed. Verify the resulting 12-byte span before answering.

## Projections

Each product and each sum rounds separately to binary32. Let the x, y and z products be the respective coordinate times the corresponding direction component. The horizontal subtotal is always the x product plus the y product. The projection adds the z product to this rounded subtotal. There is no fusion. For NaN priority, the operand order depends on which scores are being evaluated.

| Where the score is used | First factor in each product | Final addition, in operand order |
|---|---|---|
| Single-vertex initial group | Direction | Horizontal subtotal plus z product |
| Two-vertex initial group, first vertex | Direction | z product plus horizontal subtotal |
| Two-vertex initial group, second vertex | Direction | Horizontal subtotal plus z product |
| Exactly three vertices | Direction | z product plus horizontal subtotal |
| Initial four or any subsequent four | Vertex coordinate | Horizontal subtotal plus z product |

## Which label wins

Number the four positions from zero to three. A position maintains a score and a label. The two use different update rules when a comparison is unordered.

| Count | Initial scores in position order | Initial labels | First vertex of the subsequent groups |
|---|---|---|---|
| Remainder one on division by four | The first projection in every position | Zero in every position | 1 |
| Remainder two | First projection, second projection, padding, padding | The four initial labels | 2 |
| Exactly three | Use the triangle rule below | Selected by the triangle table | No group |
| Remainder three, other than exactly three | Projections of vertices 0 through 3 | The four initial labels | 3 |
| Remainder zero | Projections of vertices 0 through 3 | The four initial labels | 4 |

In the triangle rule let the maximum be the floating maximum of the third projection and the floating maximum of the first and second, in that operand order. Form a mask by adding one for the first projection greater than or equal to this maximum, two for the second, and four for the third. Use the signed byte at that mask in the triangle choices as the label. If any projection is NaN the maximum is NaN and the mask is zero. With the ordinary triangle choices and ordered scores, the last vertex at the maximum wins.

For all other counts, let the first subsequent vertex number be `start` from the table. Group number `g`, starting at zero, contains four consecutive vertices starting at `start + 4*g`. Process a group while its first number is less than the count. Position `k` considers the projection of vertex `start + 4*g + k`. Its proposed label is `start + offset[k] + g*increment[k]`. Replace the label only if the new score is strictly greater than the previous score. The resulting score is always the floating maximum of the new score and the previous score, in that order. In a set of seven vertices, for example, vertex 3 participates in both the initial four and the next four.

Reduce positions in pairs, first 0 with 1 and 2 with 3, then the first pair with the second. A pair carries the floating maximum of its left and right scores and the left label if the left score is greater than or equal to the right score, otherwise the right label. Apply the same comparison to choose between the pairs. For ordered scores, an equal score within a position retains the earliest label, and equal final position scores favor the lower position number. Copy the selected vertex's twelve original bytes even if floating arithmetic flushed or quieted a value during selection.

## Required decline at the smallest single normal

Let `N = 2^-126`, the smallest positive normal single. With flush-to-zero enabled and a count above one, the call must be declined with the float reason when any x, y or z product of a projection evaluated for a score has an exact magnitude `v` in

    N − 2^-150 ≤ v < N

The exact value is the product of the coordinate and the direction component after input flushing; it is representable in double precision. Every such product is tiny before rounding, so the Arm gives a zero of its sign. Longshot's translated routine rounds first and keeps the smallest normal of that sign, so its projection can differ and can change which label wins: a projection of the smallest normal beats a tied zero. The decline applies whether or not the label would change. It covers every projection the routine evaluates for a score, including vertices compared again in a later group. A count of exactly one needs no decline: its scores decide nothing. The products of the direction's fourth component are status only and need none. No sum needs it: an exact sum of two singles is a multiple of `2^-149` and never lies in the interval. With gradual underflow this decline never applies.

## Binary32 arithmetic and status

Use round-to-nearest with ties to even. In gradual mode, subnormal operands retain their value. With flush-to-zero, a subnormal arithmetic or comparison operand becomes zero with its original sign and signals input denormal. A nonzero exact arithmetic result below the smallest normal magnitude before rounding flushes to signed zero and signals underflow. Without flushing, a tiny inexact result signals underflow and inexact. Ordinary inexact rounding signals inexact. Overflow in this rounding mode produces signed infinity and signals overflow and inexact. A zero product has the exclusive-or sign of its factors. Exact cancellation gives positive zero except a sum of two negative zeros gives negative zero.

For arithmetic and floating maximum, select the first signalling NaN in operand order, quieting it and signalling invalid. Otherwise select the first quiet NaN in operand order. Preserve the selected sign and payload. Quieting sets fraction bit 22. The default quiet NaN has bits `0x7fc00000`. Without a NaN operand, zero times infinity and a sum of opposite infinities produce the default quiet NaN and signal invalid. Among ordered values the floating maximum selects the larger, with positive zero preferred when the zero signs differ. Both strict and inclusive comparisons are false on an unordered pair and signal invalid on either kind of NaN. The two signs of zero compare equal. No operation divides.

The direction's fourth component affects only hardware status. For a single initial vertex its extra product is direction w times vertex z. For the initial pair the two extra products are direction w times the second vertex's x and direction w times the second vertex's z. Also evaluate the first extra product plus the first horizontal subtotal, and the second horizontal subtotal plus the second extra product. For the triangle the extra product for each vertex is direction w times its z. The third vertex also has an auxiliary score equal to its extra product plus the rounded sum of its y product and its extra product. An inclusive comparison of that auxiliary score against the triangle maximum can signal invalid. Its truth value has no weight in the mask. Groups evaluated four vertices at a time use only direction x, y and z.

The cumulative masks are 1 for invalid, 2 for divide by zero, 4 for overflow, 8 for underflow, 16 for inexact and 128 for input denormal. Longshot supplies an already-set mask for all six cumulative status flags and requires a report of zero on every answer or decline. An implementation may omit arithmetic whose only observable effect would be a cumulative hardware flag. The numerical domain and fallback rules are in INTERFACE.md.
