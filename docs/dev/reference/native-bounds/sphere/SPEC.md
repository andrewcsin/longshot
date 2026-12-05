# The sphere merge: behavioural spec

One routine of the game's model bounds code: given two bounding spheres A and B, it stores into a result the smallest
sphere that holds both, or, when one sphere lies inside the other (or nearly so), a copy of the larger one. It is a
whole function with no return value: what a caller can see afterwards is the memory it wrote and the float status.
This file says what it computes, precisely enough for identical bytes. `INTERFACE.md` gives the C interface;
`HARNESS.md` says how a candidate is checked against the game's own routine.

## 0. Conventions

**Arithmetic.** Every float is IEEE binary32, round to nearest even. Every operation below is one IEEE operation (add,
subtract, multiply, divide, square root) with its own rounding: no fused multiply-add, no reassociation, no
reciprocal or square-root estimates, no wider intermediate precision. Grouping is exactly as written: `(a + b) + c`
is two additions in that order, and `x * (1 / d)` is a division and then a multiplication, not `x / d`. The order of
the two operands of an addition or multiplication does not change any result that is ever stored (NaNs never reach a
stored result: see section 3).

**Float control.** The caller runs the routine only with round to nearest, default-NaN off, no exception traps, and
flush-to-zero either on or off (the call's `fz`). Under flush-to-zero the Arm rules flush a subnormal operand to zero
before the operation and a tiny result to zero after it, and raise status bits for both; section 3 keeps every answered
call clear of both.

**Float status.** The caller runs the routine only when the Inexact status bit is already set. An answered call leaves
the status as it was (section 3 makes sure that Inexact is the only bit its operations can raise).

## 1. The data

A **sphere** is a 32-byte record at a guest address `p`:

| Offset | Size | Meaning |
|---|---|---|
| 0 | 16 | the centre: four floats `c[0], c[1], c[2], c[3]`. All four take part in the distance (the fourth is normally 0 or 1, but whatever it holds counts) |
| 16 | 4 | the radius `r` (a float) |
| 20 | 12 | other bytes: copied with the sphere on the copy path (2.2), never read as floats, untouched on the merge path (2.3) |

The routine gets three guest addresses: `out` (where the result goes), `a` (sphere A) and `b` (sphere B). They may be
equal or overlap in any way: the bounds pass merges B into A with `out == a`; a result may also partly overlap A or B
(at an offset of 4, 8, 16 bytes, ...). The rules below give the bytes for every such case.

## 2. What it computes

### 2.1 Always (both ways out)

1. Read B's centre `cB[0..3]` and A's centre `cA[0..3]`.
2. The offset from A to B, four lanes: `D[l] = cB[l] - cA[l]` for `l = 0, 1, 2, 3`.
3. Its squares: `Q[l] = D[l] * D[l]`, four lanes.
4. The squared distance: `dist2 = (Q[2] + Q[0]) + (Q[3] + Q[1])` (lane 2 plus lane 0, lane 3 plus lane 1, then the sum of
   the two). This grouping is part of the result: other groupings round differently.
5. Read A's radius `rA` and B's radius `rB`.
6. The squared difference of the radii: `g = rB - rA`, `e = g * g`.
7. The threshold: `EPS` is the binary32 number with bits `0x38d1b717` (about `1.0e-4`). `limit = EPS` if `e < EPS`,
   else `limit = e`.
8. If `dist2 < limit`: one sphere lies inside the other (or the two nearly coincide): go on with 2.2. Else go on with 2.3.

All the comparisons are ordinary ordered float comparisons (`+0` equals `-0`); a NaN never takes part in an answered
call (section 3).

### 2.2 One sphere inside the other: the larger copied

1. Compare the radii: if `rA > rB` the source is sphere A, else (smaller or equal) sphere B.
2. Copy the source's 32 bytes to `out`, as raw bytes (no float is read or changed: NaN payloads, subnormals and the
   12 other bytes all move as they are), in two steps of two 8-byte words each:
   - step 1: read the words at source + 8 and source + 24, then write them to out + 8 and out + 24;
   - step 2: read the words at source + 0 and source + 16, then write them to out + 16 and out + 0.

   Within a step both reads come before both writes; step 2's reads come after step 1's writes. This order only shows
   when `out` overlaps the source: then step 2 reads what step 1 wrote. Example: let `P0, P1, P2, P3` be the source's
   four 8-byte words at entry and `out = source + 8`. Step 1 writes `P1` to out + 8 (= source + 16) and `P3` to
   out + 24. Step 2 reads source + 0 (`P0`) and source + 16 (now `P1`) and writes `P1` to out + 16 and `P0` to out + 0.
   The 32 bytes at `out` end as `P0, P1, P1, P3`, not as a plain copy.

No float operation is done on this path besides the comparisons of 2.1 and the one in step 1.

### 2.3 Apart or overlapping: the merged sphere

1. The distance: `d = sqrt(dist2)`, correctly rounded. (When `dist2` is a NaN or negative the routine calls the C library's
   square root instead and goes on with its result: the kernel declines such a call, section 3.)
2. Its reciprocal: `inv = 1 / d`.
3. The distance again, as the routine has it: `dd = dist2 * inv` (the product of `dist2` and the reciprocal, two roundings;
   not `d`).
4. Read the two radii again (`rB`, then `rA`; nothing was written since the first read, so they are the same values):
   `S = rA + rB`.
5. The merged radius: `R = (dd + S) * 0.5`.
6. How far along `D` the centre moves: `t = (R - rA) / dd`.
7. Read A's centre again (the same values as in 2.1). The merged centre, four lanes:
   `N[l] = cA[l] + D[l] * t` (the product first, then the sum).
8. Write `R` to out + 16 (4 bytes), then `N[0..3]` to out + 0 (16 bytes). The 12 bytes at out + 20 are not written.

Every read of this path comes before its first write, so overlaps between `out` and the spheres do not change the
values used; they only decide which bytes the two writes cover.

## 3. The class of answered calls (when the kernel must decline)

A call may be answered only when, on the way it takes (2.1 with 2.2, or 2.1 with 2.3), every float operation is in the
class below. In the class, IEEE binary32 gives the Arm result bits, flush-to-zero changes nothing, and Inexact is the
only status bit raised; since Inexact is already set, the call leaves the status unchanged. A call with any operation
outside the class must be declined, with nothing written anywhere (the game's routine then runs). Write first only when
you know the call is in the class.

Notation for a binary32 bit pattern `x`: `|x|` its bits with the sign cleared. *finite*: `|x| < 0x7f800000`.
*zero*: `|x| == 0`. *subnormal*: `0 < |x| < 0x00800000`. *large*: `0x00800001 <= |x| <= 0x7f7fffff` (normal, and not
the smallest normal number itself). For an operation with operands `a`, `b` and IEEE result `t`:

| Operation | In the class when | And, with flush-to-zero on, also |
|---|---|---|
| add, subtract | `t` finite | neither operand subnormal; `t` zero or large |
| multiply | `t` large, or (an operand is zero and `t` finite) | neither operand subnormal |
| divide | (`t` large, or (the dividend is zero and `t` finite)) and the divisor is not zero | neither operand subnormal |
| square root of `dist2` | `dist2` finite and not negative (a negative zero is fine); `d` large or `dist2` zero | `dist2` not subnormal |
| compare | neither operand is a NaN | neither operand subnormal |

Every operation counts: all four lanes of 2.1 steps 2 and 3 and of 2.3 step 7, all three additions of step 4, both
compares of 2.1 (steps 7 and 8; the first one compares `e` with `EPS`), the compare of the radii on the copy path, and
every operation of 2.3 on the merge path. (Consequences, for orientation: any NaN or infinity among the floats read
declines the call; equal centres give `dist2 = 0`, which is below `limit`, so the copy path takes them; on the merge path
`dist2 > 0` always, since `dist2 >= limit >= EPS`.)

This is a sufficient class, and the one the reference kernel uses. A kernel may answer a call outside it only if it
gets every byte and the status exactly as the Arm rules give them; nothing here specifies those rules, so the safe
course is to decline. Declining a call in the class is never wrong, but costs speed: `HARNESS.md` gives how many calls
the reference answers.

## 4. Memory

The routine reads only the 32-byte records at `a` and `b` (centres and radii; the copy path reads all 32 bytes of the
source) and writes only at `out`: 32 bytes on the copy path, 20 bytes (out + 0 to out + 19) on the merge path. A
declined call writes nothing.
