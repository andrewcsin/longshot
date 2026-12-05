# The narrow phase's triangle set-up

The collision work buffer holds one face of a mesh: a triangle or a quad. The routine turns it into a triangle shape. It copies the face's vertices into the shape's vertex array, sets the vertex count, computes the face's plane (its normal scaled to unit length and multiplied by a pair of constants, with the matching offset), stores that plane and its negation in the shape's plane array, sets two bytes of a third array, and copies three trailing fields of the work buffer into the shape. Its result is the shape's address.

## Data

All fields are little-endian. Every number in the layout is a byte offset in decimal. A single is IEEE binary32. Any field may be unaligned.

| Object | Fields |
|---|---|
| Work buffer | Four vertices of three singles each (x, y, z): **A** at 2384, **B** at 2396, **C** at 2408, **D** at 2420. An eight-byte word **tag** at 2432. A four-byte word **extra** at 2440. A 16-bit **flags** word at 2444. Bit 10 of the flags set means the face is a quad; clear means a triangle. |
| Shape | Three array references, each a signed 32-bit displacement measured from the address of the field that holds it: the vertex array's at 56, the plane array's at 64, the mark array's at 80. The array's address is the field's address plus the displacement, in full 64-bit arithmetic. A displacement of zero denotes no array. Fields written: a copy of the flags at 26 (two bytes), a copy of the tag at 48 (eight bytes), the vertex count at 60 (unsigned 32-bit), a copy of the extra word at 104 (four bytes). |
| Vertex array | Four vertices of 12 bytes at 0, 12, 24 and 36. |
| Plane array | Four planes of four singles at 0, 16, 32 and 48. |
| Mark array | The bytes at 3 and 7 receive the value 3. Its other bytes are not touched. |
| Unit pair | Two singles **k0** and **k1**, read-only data whose address the interface supplies. They are read only when the plane is scaled (below). |

The copies (vertices, flags, tag, extra) move bits unchanged. The arithmetic below uses the first three vertices only; **D** is never an operand.

## Effects, in order

Reads and writes happen in this order. The order decides the result only when a written field overlaps another field the call reads or writes; INTERFACE.md says what a kernel may do then.

1. Read the four vertices, the vertex array's displacement and the plane array's displacement. Compute the plane from **A**, **B** and **C** as read here, reading the unit pair if the plane is scaled.
2. Write **A**, **B**, **C** and **D**, as read in step 1, to the vertex array.
3. Read the mark array's displacement. Write the vertex count 4. Write the mark bytes at 3 and 7. Write the plane array: the plane at 0, its negation at 16, the plane again at 32 and at 48.
4. Read the extra word, the flags and the tag from the work buffer. Then write the flags, the tag and the extra word to the shape.
5. If bit 10 of the flags read in step 4 is clear (a triangle): read the vertex array's displacement again and form the vertex array's address from it, copy the 12 bytes at that array's offset 24 to its offset 36 (the third vertex over the fourth, as the array stands now), and write the vertex count 3.

The guest result is the shape's address. A quad keeps count 4 and its own fourth vertex.

## The plane

All arithmetic is single precision and each operation rounds once. No operation is fused. The grouping and the operand order written below are the routine's; the first operand of a product or a quotient is the one written on the left.

Edges, per component (x, y, z):

    E1 = B − A        E2 = C − A

The normal, each component a difference of two products:

    Nx = (E1y × E2z) − (E2y × E1z)
    Ny = (E1z × E2x) − (E2z × E1x)
    Nz = (E1x × E2y) − (E2x × E1y)

Its squared length:

    L = ((Nx × Nx) + (Ny × Ny)) + (Nz × Nz)

**Scaling.** Test the bits of **L**: if its exponent field is zero (**L** is a zero of either sign or a subnormal), both inverses are positive zero and nothing is divided and no root is taken; the unit pair is not read. Otherwise:

    root = sqrt(L)
    inv0 = k0 / root      inv1 = k1 / root

The test reads the encoding of **L** as the arithmetic left it, so it applies to an infinity or a NaN (both scale).

The offset:

    dot = (Az × Nz) + ((Ax × Nx) + (Ay × Ny))
    d   = −dot

The negation of **dot** flips its sign bit only. It applies to a NaN unchanged otherwise, never quiets it, is not affected by flush-to-zero and raises nothing.

The plane, four singles in this order:

    P = (inv0 × Nx,  inv1 × Ny,  inv0 × Nz,  inv1 × d)

Its negation flips the sign bit of each of the four words, with the same bitwise meaning as for **d**.

When the inverses are zero the plane holds signed zeros: each product takes the exclusive-or of its operands' signs. An infinite or NaN normal component cannot occur with zero inverses, since its square makes **L** infinite or NaN.

## Required decline at the smallest single normal

Let `N = 2^-126`, the smallest positive normal single. With flush-to-zero enabled, the call must be declined (INTERFACE.md says with which reason) when any of the following has an exact magnitude `v` in

    N − 2^-150 ≤ v < N

- one of the six products of the normal, one of the three squares, one of the three products with **A**, or one of the four plane products;
- when **L** is scaled, either quotient `k0 / root` or `k1 / root`.

The exact value is that of the operation's operands after input flushing; a product of two singles is representable in double precision. Every value in the interval is tiny before rounding, so the Arm gives a zero of its sign. Longshot's translated routine rounds first and keeps the smallest normal of that sign. The decline applies even when a later difference, sum or product would hide the difference. With gradual underflow it never applies. The quotients reach the interval only when a constant of the unit pair is below about `2^-62`. No sum or difference needs the decline (an exact sum of two singles is a multiple of `2^-149`), nor the square root (its operand is zero or at least `2^-126` under flush-to-zero, so the root is zero or at least `2^-63`).

## Floating-point rules

Round to nearest, ties to even. The two supported modes preserve NaN payloads (default-NaN mode is off) and mask traps. The rules apply to every subtraction, addition, product, square root and quotient above.

- **Flush to zero** (when enabled): each subnormal operand of an arithmetic operation becomes zero with its own sign before anything else, and raises input-denormal. A result whose exact value is nonzero and smaller in magnitude than the smallest normal (tininess judged before rounding) becomes zero with the result's sign and raises underflow; that flush adds no inexact. Copies, the sign-bit flips and the exponent test work on bits and are not flushed.
- **Gradual underflow** (flush disabled): subnormal operands are used as they are; tiny results are rounded to subnormals (or zero) as IEEE 754 says. Tininess is judged before rounding; a tiny inexact result raises underflow and inexact, even when it rounds to the smallest normal.
- **NaN operands** of a two-operand operation: if any operand is a signalling NaN, the result is the first signalling NaN in the written operand order, quieted (quiet bit set, sign and other fraction bits kept), and invalid is raised. Otherwise the result is the first quiet NaN in operand order, unchanged. For a subtraction the selected NaN keeps its own sign, also when it is the second operand. A square root of a NaN returns it quieted (invalid if it was signalling).
- **Invalid results** with no NaN operand: zero times infinity, the sum of opposite infinities, the difference of equal infinities, the square root of a value below zero (negative zero excluded), zero divided by zero and infinity divided by infinity return the default NaN: positive, exponent all ones, only the top fraction bit set. They raise invalid.
- **Signs**: a product or quotient takes the exclusive-or of its operands' signs. The sum of two zeros of the same sign is that zero; any exact cancellation to zero, including the sum of opposite zeros and a zero difference, is positive zero. The square root of a zero keeps its sign; the square root of positive infinity is positive infinity. A finite value divided by an infinity is a zero; a finite nonzero value divided by a zero is an infinity and raises divide-by-zero (the divisor here is never zero, since a scaled **L** has a nonzero exponent field).
- **Rounding**: each finite result is rounded to single. Inexact rounding raises inexact; overflow after rounding gives an infinity of the result's sign and raises overflow and inexact.

Which flags these operations can raise on the Arm: invalid, divide-by-zero, overflow, underflow, inexact and input-denormal. The routine also evaluates a few values it discards (duplicate lanes and products by zero); they can raise flags but change no byte of the result. Longshot raises no cumulative status flag for the translated code, so the kernel is told every flag is already set and reports none (INTERFACE.md). No flag decides a decline.
