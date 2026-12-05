# A model's bounding sphere from its bones' spheres: behavioural spec

One routine of the game's model bounds code. A model part carries a few local spheres, each tied to one bone of the
model's skeleton. The routine places each local sphere in the model's space with its bone's matrix and folds them, one
after another, into one bounding sphere, which it stores in the part's sphere record. It is a whole function with no
return value: what a caller can see afterwards is the memory it wrote (the record, and what it leaves below the stack
pointer: 5.1) and the float status. This file says what it
computes, precisely enough for identical bytes. `INTERFACE.md` gives the C interface; `HARNESS.md` says how a candidate
is checked against the game's own routine.

## 0. Conventions

**Arithmetic.** Every float is IEEE binary32, round to nearest even. Every operation below is one IEEE operation (add,
subtract, multiply, divide, square root, or the fused multiply-add below) with its own rounding: no reassociation, no
reciprocal or square-root estimates, no wider intermediate precision, and no fusing other than where this file says
*fused*. Grouping is exactly as written: `(a + b) + c` is two additions in that order, and `x * (1 / d)` is a division
and then a multiplication, not `x / d`. The order of the two operands of an addition or multiplication does not change
any result that is ever stored (NaNs never reach a stored result: see section 4).

**Fused multiply-add.** `fused(w + a * b)` is the exact value of `w + a * b` rounded once to binary32 (IEEE
fusedMultiplyAdd; C's `fmaf(a, b, w)`), on every build. The product is never rounded on its own. An exact zero result
follows IEEE's sign rules for a sum (round to nearest: `-0` when the exact product and `w` are both negative zeros,
else `+0`). (A hint, not a requirement: the product `p` of two binary32 numbers is exact in binary64, and the binary64
sum `s = p + w`, rounded to binary32, is the right result unless `s` is inexact and lies exactly halfway between two
binary32 neighbours, the halfway point above the largest finite binary32 included; then the result is the neighbour on
the side of the sign of the exact residual `(p + w) - s`.)

**Float control.** The caller runs the routine only with round to nearest, default-NaN off, no exception traps, and
flush-to-zero either on or off (the call's `fz`). Under flush-to-zero the Arm rules flush a subnormal operand to zero
before the operation and a tiny result to zero after it, and raise status bits for both; section 4 keeps every answered
call clear of both, so on an answered call every value is the plain IEEE value with flushing off.

**Float status.** The caller runs the routine only when the Inexact status bit is already set. An answered call leaves
the guest's status as it was (section 4 makes sure that Inexact is the only bit its operations can raise); a declined
call does not touch it either.

## 1. The data

All addresses are 64-bit guest addresses; numbers are little-endian. The routine gets two addresses, the **bounds
object** and the **palette owner**, and uses the **stack pointer** it is called with.

**The bounds object** (only these fields are read):

| Offset | Size | Meaning |
|---|---|---|
| 0 | 8 | the address of the part's **descriptor** |
| 56 | 8 | the address of the part's **record**, or 0 when the part has none |

**The palette owner:** at offset 32, 8 bytes: the address of the **matrix palette**, an array of 64-byte matrices.
The matrix with palette index `p` (a 16-bit unsigned number) is at palette + 64 `p`.

**The descriptor** (only these fields are read):

| Offset | Size | Meaning |
|---|---|---|
| 32 | 8 | the address of the **index array**: one 16-bit unsigned palette index a local sphere (read only with several spheres) |
| 64 | 8 | the address of the **local spheres**: 16 bytes each |
| 84 | 2 | the palette index of the one sphere (16-bit unsigned; read only with one sphere) |
| 88 | 2 | the number of local spheres `count` (16-bit unsigned; read only with several spheres) |
| 90 | 1 | **several**: zero for one sphere, any other value for several |

**A local sphere** (16 bytes): its centre `x, y, z` (three floats) and its radius `rho` (a float).

**A matrix** (64 bytes): four rows of four floats, `M[j][k]` the float at byte `16 j + 4 k`. Rows 0, 1 and 2 are the
bone's axes and row 3 its position; every row has a fourth lane (`k = 3`), and all four lanes take part in what follows
(it is normally 0 in rows 0 to 2 and 1 in row 3, but whatever it holds counts).

**The record** (32 bytes): the centre `C[0..3]` (four floats, at 0), the radius `R` (a float, at 16) and 12 other bytes
(at 20), which are never read as floats.

**The leftover bytes:** the routine keeps its working values in the 144 bytes just below the stack pointer. The 12 bytes
from 28 to 17 bytes below the stack pointer are part of a working copy of a sphere record that the routine never fills
in, so they hold whatever an earlier call left there. When a later sphere replaces the record whole (3.4), these 12
bytes, as they are at the call, become the record's 12 other bytes.

## 2. Which spheres, in which order

- **No record** (the address at 56 is 0): nothing else happens. Nothing is read beyond that field, nothing is written.
- **One sphere** (`several` is zero): the first local sphere with the palette index at descriptor + 84. `n = 1`.
- **Several spheres** (`several` is not zero): `n = count` when `count >= 2`, else `n = 1`. Sphere `i` (`i = 0` to
  `n - 1`) is local sphere `i` with palette index `i` of the index array. (With `count` 0 or 1 the first sphere is still
  folded in, with the first entry of the index array.)

The spheres are folded in order: sphere 0 sets the record (3.2), then each later sphere updates it (3.3).

## 3. What it computes

### 3.1 One sphere in the model's space

For sphere `i` with local centre `x, y, z`, local radius `rho` and matrix `M` (its palette index's):

1. Its centre, four lanes `k = 0, 1, 2, 3`, each lane on its own:
   `c[k] = fused(fused(M[0][k] * x + M[1][k] * y) + M[2][k] * z) + M[3][k]`, that is: the product `M[0][k] * x`
   rounded; then the fused multiply-add of that with `M[1][k] * y`; then the fused multiply-add of the result with
   `M[2][k] * z`; then an ordinary addition of `M[3][k]`.
2. The length of each of the first three rows, `j = 0, 1, 2`: its four squares `P[k] = M[j][k] * M[j][k]` (each
   rounded), summed as `(P[2] + P[0]) + (P[3] + P[1])` (lane 2 plus lane 0, lane 3 plus lane 1, then the sum of the
   two), then the square root: `L[j]`. This grouping is part of the result.
3. The scale: start with `L[0]`; if it is smaller than `L[1]`, take `L[1]`; if what you have is smaller than `L[2]`,
   take `L[2]`. (Ordinary float comparisons; on equal values the earlier one stays, which changes no bits here.)
4. Its radius: `r = rho * scale`.

### 3.2 The first sphere

The record's centre becomes `c[0..3]` (16 bytes at 0) and its radius `r` (4 bytes at 16). Its 12 other bytes are not
written.

### 3.3 Each later sphere: inside or not

With the record holding centre `C[0..3]` and radius `R`, and sphere `i` placed as `c[0..3]`, `r` (3.1):

1. The offset from the record's centre to the sphere's, four lanes: `D[k] = c[k] - C[k]`.
2. Its squares `Q[k] = D[k] * D[k]`, and the squared distance `dist2 = (Q[2] + Q[0]) + (Q[3] + Q[1])` (this grouping
   is part of the result).
3. The squared difference of the radii: `g = r - R`, `e = g * g`.
4. The threshold: `EPS` is the binary32 number with bits `0x38d1b717` (about `1.0e-4`). `limit = EPS` if `e < EPS`,
   else `limit = e`.
5. If `dist2 < limit`, one sphere lies inside the other (or the two nearly coincide): 3.4. Else: 3.5.

All the comparisons are ordinary ordered float comparisons (`+0` equals `-0`); a NaN never takes part in an answered
call (section 4).

### 3.4 One inside the other: the larger kept

- If `R > r`, the record stays as it is (all its 32 bytes unchanged).
- Else (`R` smaller than or equal to `r`), the sphere replaces the record whole: centre `c[0..3]`, radius `r`, and as
  its 12 other bytes the 12 leftover bytes (section 1). Once that has happened in a call, the record's other bytes stay
  the leftover bytes for the rest of the call (nothing else writes them).

### 3.5 Apart or overlapping: the merged sphere

1. The distance: `d = sqrt(dist2)`, correctly rounded. (On every answered call `dist2` is finite and at least `EPS`
   here: section 4.)
2. Its reciprocal: `inv = 1 / d`.
3. The distance again, as the routine has it: `dd = dist2 * inv` (the product of `dist2` and the reciprocal, two
   roundings; not `d`).
4. `S = r + R`.
5. The merged radius: `Rnew = (dd + S) * 0.5`.
6. How far along `D` the centre moves: `t = (Rnew - R) / dd`.
7. The merged centre, four lanes: `N[k] = C[k] + D[k] * t` (the product first, then the sum).
8. The record's centre becomes `N[0..3]` and its radius `Rnew`. Its 12 other bytes are not written.

### 3.6 What the record holds at the end

After the last sphere the record holds the centre and radius left by 3.2 to 3.5, and its 12 other bytes are either as
they were before the call (no sphere replaced the record whole) or the 12 leftover bytes. With one sphere, or several
with `count` below 2, only 3.2 happens.

## 4. Which calls are answered: the class

**The rule.** A call is answered (done) exactly when it passes section 5's range and overlap rules and every float
operation it does (3.1 for every sphere; 3.3 for every later sphere; and 3.4 or 3.5, whichever each later sphere takes)
is in the class below. Every other call is declined, with nothing written anywhere (the game's routine then runs), and
with the first reason that applies in this order: range, overlap, class (`INTERFACE.md`). In the class, IEEE binary32
gives the Arm result bits, flush-to-zero changes nothing, and Inexact is the only status bit raised; since Inexact is
already set, the call leaves the status unchanged. Write first only when you know the whole call is answered. The check
compares each call's outcome (done, or the reason) with the reference kernel's, case by case: answering fewer calls, or
more, fails it.

**How membership is tested.** For an operation with operands `a`, `b` (and `w`), `t` is the IEEE binary32 result,
rounded to nearest even, computed with flushing off from the operands' bits as they are (never flushed first); the
flush-to-zero column then applies, to those same operands and that same `t`, when the call's `fz` is 1. Example: with
flush-to-zero on, the bits `0x00800001` minus `0x00800000` give `t` with bits `0x00000001`, which is subnormal, so the
subtraction is outside the class even though the Arm would store a zero.

Notation for a binary32 bit pattern `x`: `|x|` its bits with the sign cleared. *finite*: `|x| < 0x7f800000`.
*zero*: `|x| == 0`. *subnormal*: `0 < |x| < 0x00800000`. *large*: `0x00800001 <= |x| <= 0x7f7fffff` (normal, and not
the smallest normal number itself).

| Operation | In the class when | And, with flush-to-zero on, also |
|---|---|---|
| add, subtract | `t` finite | neither operand subnormal; `t` zero or large |
| multiply | `t` large, or (an operand is zero and `t` finite) | neither operand subnormal |
| fused `w + a * b` | (`a`, `b`, `w` all finite) and (`t` large, or the exact value of `w + a * b` is zero) | none of the three subnormal |
| divide | (`t` large, or (the dividend is zero and `t` finite)) and the divisor is not zero | neither operand subnormal |
| square root | the operand finite and not negative (a negative zero is fine); `t` large or the operand zero | the operand not subnormal |
| compare | neither operand is a NaN | neither operand subnormal |

Every operation counts, every lane of it: the four lanes of each step of 3.1 step 1 (the product, the two fused
operations, the addition), the twelve squares, nine additions and three square roots of step 2, the two compares of
step 3 and the product of step 4; for each later sphere the four subtractions and four products of 3.3, its three
additions, the subtraction and product of step 3, both compares of steps 4 and 5; the compare of the radii in 3.4; and
every operation of 3.5 (the square root, both divisions, the products, additions and the subtraction, four lanes in
step 7). (Consequences, for orientation: any NaN or infinity among the floats read declines the call; equal centres
give `dist2 = 0`, which is below `limit`, so 3.4 takes them; on the merge path `dist2 >= limit >= EPS > 0`.)

## 5. Memory: what is used, validated, read and written

**Ranges.** A range is a start address and a length; it is *valid* when start + length, computed exactly (no wrapping
at 2^64), is at most 2^39: every byte lies in the guest window `[0, 2^39)`, whose end is exclusive. Addresses need no
alignment (read every field byte by byte or unaligned). Every sum below (a field's offset, `16 i`, `2 i`, `64 p` for a
palette index `p` anywhere in 0 to 65535) is exact: a range that the routine's own 64-bit arithmetic would reach only by
wrapping past 2^64 is not valid.

**The ranges a call uses**, by case:

- always: the bounds object's field at 56 (8 bytes). With no record (the field is 0) that is all: nothing else is
  validated, read or written, and the call is answered.
- with a record: the bounds object's field at 0 (8 bytes); the palette owner's field at 32 (8 bytes); the record (32
  bytes); the **working area**, the 144 bytes below the stack pointer (so the stack pointer is at least 144 and at most
  2^39; the 12 leftover bytes lie inside it); the descriptor's fields at 64 (8 bytes) and 90 (1 byte);
  - one sphere: the descriptor's field at 84 (2 bytes);
  - several: the descriptor's fields at 32 (8 bytes) and 88 (2 bytes), and the first `n` entries of the index array
    (`2 n` bytes);
  - the first `n` local spheres (`16 n` bytes), and for each of the `n` spheres its matrix (64 bytes).

**Range rule.** Every range the call uses must be valid; otherwise the call is declined (reason range). No byte of a
range may be read before that range has been found valid. The ranges are found in the order above, each from bytes of
ranges already found valid (the record's and descriptor's addresses from the bounds object, the palette's from the
owner, the arrays' addresses and the count from the descriptor, each matrix's from the palette address and an index),
so the first invalid one ends the search; a call with no record reads only the field at 56, after checking it.

**Overlap rule** (only when every range is valid). The call is declined (reason overlap) when the record overlaps any
other range the call uses, or when the record or any range the call uses, other than the working area itself, overlaps
the working area. Ranges that are only read may overlap each other freely (several spheres may share a matrix).
The routine re-reads the record's address, the descriptor's address and the count after it has written the record, so
a record over its own inputs would change what it reads: that is why those calls are left to it.

**Read.** An answered call may read any byte of the ranges above except the working area, of which it may read only
the 12 leftover bytes (they are needed only when a sphere replaces the record whole, 3.4). All those bytes are mapped.

**Written.** The record: its first 20 bytes on every answered call that has a record, and its 12 other bytes only
when a sphere replaced it whole (3.4); otherwise they are not written at all. And what the routine leaves below the
stack pointer (5.1). Nothing else. A declined call writes nothing.

### 5.1 What the routine leaves below the stack pointer

The routine's working values stay in the working area after it returns, and later code that runs with the same or a
lower stack pointer may read them before writing them (this routine itself does: its 12 leftover bytes are such
bytes). So they are an output of the call. An answered call leaves exactly the following (offsets below the stack
pointer `top`, little-endian; every other byte below `top` keeps the value it had at the call):

| Bytes | When | What |
|---|---|---|
| `[top - 16, top)` | a record (the field at 56 is not 0) | the routine's register save area: the 16 bytes of the caller's state the routine saves on entry and restores on return (two 64-bit values: the caller's frame record). They are the caller's, not computed here: INTERFACE.md says who writes them |
| `[top - 48, top - 32)` | `n` >= 2 | the centre `c[0..3]` of the last sphere placed, sphere `n - 1` (3.1), four floats |
| `[top - 32, top - 28)` | `n` >= 2 | its radius `r` (3.1), a float |

These are the parts of a working sphere record at `[top - 48, top - 16)` that the routine fills: every later sphere
(`i` >= 1) is placed there in turn, so the last one stays; its 12 other bytes are the leftover bytes (section 1),
which the routine never writes. Sphere 0 is not placed there. With no record nothing is written below `top`.
