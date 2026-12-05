# The model box: behavioural spec

One routine of the game's bounds update: it computes a model's axis-aligned box in world space. A model has meshes;
each mesh has a local box (a centre and half extents) and is tied either to one bone or to a list of bones. The
routine puts the mesh's local box under each bone's 4x4 matrix (which gives an axis-aligned box around the turned box),
takes the smallest box holding all of them, optionally moves it by the model's offset, and grows the model's box by it.
This file says what the routine computes, precisely enough for identical float bits and identical float status flags.
`INTERFACE.md` gives the C interface (`bounds_kernels.h`), `HARNESS.md` how a candidate is checked against the game's
own routine.

What a caller of the routine can observe, and so all a kernel has to produce: the 24 bytes it leaves in the output box
and the float status bits it raises, and the bytes it leaves in its working area below the stack top (4.1): a later
call of other code at the same or a lower stack top can read them before writing them. It returns no value.

## 0. Conventions

**Numbers.** Every float is IEEE binary32. `0x...` values written next to a float are its bit pattern. `FLT_MAX` is
the largest finite float (`0x7f7fffff`), `-FLT_MAX` its negation (`0xff7fffff`).

**Vectors.** A vector is four floats, lanes 0 to 3 in memory order (`x, y, z, w`). An operation on vectors is done lane
by lane on all four lanes, lane 3 included: lane 3 never reaches the output box, but its operations are performed,
their status flags count, and lane 3 of the last box under a matrix is left below the stack top (4.1). `v * s` with a scalar `s` multiplies every lane of `v` by the same `s` (`v`'s lane is the
first operand).

**One operation = one Arm single-precision operation.** Addition, subtraction, multiplication: the exact result rounded
once to binary32, round to nearest even. A **fused multiply-add** `fma(a, b, z)` is the exact value of `a * b + z`
rounded once. Grouping is exactly as written: `(a + b) + c` is two additions in that order. The **first operand** is
the left one as written; for `fma(a, b, z)` the order for the NaN rule is `z` (the addend) first, then `a`, then `b`.
The float control the routine runs under (guaranteed by the caller): round to nearest, default-NaN mode off, no
alternate handling, no traps; flush-to-zero on or off (`fz`).

**The Arm rules for an operation** (the Arm manual's FPAdd, FPSub, FPMul, FPMulAdd, FPCompare, FPRound):
- *Flush to zero on input* (`fz` = 1 only): every operand that is a nonzero subnormal is replaced by a zero of its sign
  before anything else, and raises Input Denormal (IDC). This holds for every arithmetic operation and every
  comparison. The absolute value (2.2) is not an arithmetic operation: it only clears the sign bit, flushes nothing
  and raises nothing.
- *NaN operands:* if an operand is a signalling NaN (exponent all ones, fraction nonzero, bit 22 clear), the result is
  the first such operand with bit 22 set, and Invalid (IOC) is raised; otherwise, if an operand is a quiet NaN, the
  result is the first such operand unchanged. "First" is in the operand order above. One exception, for
  `fma(a, b, z)` only: when `z` is a quiet NaN, neither `a` nor `b` is a signalling NaN, and `a * b` is `0 * inf`
  (either order), the result is the default NaN `0x7fc00000` with IOC.
- *Invalid* (no operand a NaN): `inf - inf` (also `inf + -inf`), `0 * inf` (either order), and for `fma(a, b, z)`:
  `a * b` is `0 * inf` (either order), or `a * b` is an infinity and `z` the opposite infinity. The result is the
  default NaN `0x7fc00000`, IOC.
- Infinities and zeros as IEEE: a product's sign is the XOR of the signs; an exact sum of zero is `+0` unless both
  terms are `-0` (for `fma`, the terms are the exact product and `z`); an exact cancellation `x - x` gives `+0`.
- *Rounding (FPRound):* an exact nonzero result of magnitude below `2^-126` (tiny, judged BEFORE rounding) is, with
  `fz` = 1, a zero of its sign with Underflow (UFC) and no Inexact; with `fz` = 0 it is rounded to the nearest
  subnormal, with UFC when that rounding is inexact. A result past the largest float after rounding is an infinity of
  its sign with Overflow (OFC).
- Inexact (IXC) is raised by every inexact result, but the caller only calls a kernel when IXC is already set in the
  guest's float status, so it need not be reported.

**The flush boundary class (declined).** Longshot's lift, which the translated code runs, does not flush as the Arm
does at one boundary. The Arm decides flush-to-zero on the exact value, before rounding (the rule above); the lift
rounds first and flushes only a result that is subnormal once rounded. They differ for an operation, under `fz` = 1,
whose exact value is nonzero with a magnitude in `[2^-126 - 2^-150, 2^-126)`: below the smallest normal, but rounding
(to nearest, ties to even) up to it. There the Arm's result is a zero of the value's sign (with UFC) and the lift's is
`2^-126` of that sign. With `fz` = 0 both give `2^-126`. In this routine the class can be met by a product or a fused
multiply-add of 2.1: `p`, `t1`, `t2`, `e0`, `e1`, `e2` (for example a column lane of `2^-126` times a centre or half
extent of `1 - 2^-24`, or `t1` from `C0 * cx = 2^-125` and `C1 * cy` just above `-2^-126`). A sum or difference of two
floats cannot meet it (its exact value is a multiple of `2^-149`, and the interval holds none), and a comparison does
not round. A call in which, under `fz` = 1, an operation of 2.1 meets the class in lanes 0 to 2 of any box under a
matrix the call computes, or in lane 3 of the last one (its `lo` and `hi` are left below the stack top, all four lanes:
4.1), is not answered: the kernel declines it (`VALUE`, section 4) and the translated code gives the lift's bytes. Lane 3
of an earlier box reaches nothing the call leaves (the next box's corners replace it), so a kernel may answer or decline
there.

**Status bits** (the guest's float status register): IOC bit 0, DZC bit 1, OFC bit 2, UFC bit 3, IXC bit 4, IDC bit 7.
The routine's status result is the OR of the bits raised by every operation it performs on the way it takes (an
operation not performed raises nothing). The order of operations does not matter for the bits (they are sticky), only
which operations are performed and on which operands.

**Comparisons** (2.3, 2.4, 3.6) are quiet: a quiet NaN operand gives "unordered" (not equal, not less, not greater) and
raises nothing; a signalling NaN operand gives unordered and raises IOC; with `fz` = 1 a nonzero subnormal operand is
flushed first and raises IDC (the comparison then uses the flushed value); `+0 == -0`. They raise no other flag. A
comparison never changes a value: when the rule below takes one of its operands, it takes the operand's bits as they
were (unflushed).

## 1. The data

Guest memory, little-endian. Offsets are from the start of each object. "u8", "u16", "u32", "u64" are unsigned
integers of that many bits; "f32" a float. An address is a u64.

1.1 **The model** (the routine's 1st argument, `model`):

| Offset | Type | Meaning |
|---|---|---|
| +0x0 | u64 | address of the model's class table |
| +0x24 | u16 | `n`: the number of meshes |
| +0x30 | u64 | address of the mesh index list (`n` u16) |
| +0xf8 | u64 | address of the matrix holder |
| +0x100 | u64 | `entries`: address of the mesh entry array (0x70 bytes an entry) |
| +0x158 | u64 | address of the shape table (u64 addresses) |
| +0x2d0 | 3 x f32 | the offset `o0, o1, o2` |
| +0x2fc | u16 | model flags: bit 8 = the offset is used |

1.2 **The class table** (address at model +0x0) holds two function addresses the routine asks:
- at +0x1f8, the class's **"shape of a mesh"** function. When it is the known one (`call->shape_fn`), the shape of mesh
  index `idx` is the u64 at `shapes + 8 idx`, `shapes` being the shape table's address (model +0x158).
- at +0x2f8, the class's **"box of a mesh"** function. When it is the known one (`call->mesh_box_fn`), a mesh's box is
  what sections 2.1 to 2.4 compute.
When either entry holds another function, the routine calls that function instead (the kernel declines: 4).

1.3 **A shape**: +0x18, u16 `key`. The mesh's record is found through the entry `entries + 0x70 key`, whose first 8
bytes hold the **record**'s address.

1.4 **The record** of a mesh:

| Offset | Type | Meaning |
|---|---|---|
| +0x4 | u32 | record flags: bit 4 = "box form" (see 3.3) |
| +0x18 | u64 | address of the sub-record (its +0x34 is a u16 `sel`, the box selector) |
| +0x20 | u64 | address of the bone list (u16 bone numbers) |
| +0x38 | u64 | address of the box array (24 bytes a box) |
| +0x54 | u16 | the one bone (single-bone meshes) |
| +0x58 | u16 | `count`: the number of bones in the bone list (multi-bone meshes) |
| +0x5a | u8 | nonzero: a multi-bone mesh; zero: a single-bone mesh |
| +0x5b | u8 | nonzero: the box selector is used |

1.5 **A local box** is 24 bytes: the centre `cx, cy, cz` (f32 at +0, +4, +8) and the half extents `hx, hy, hz` (f32 at
+12, +16, +20). The mesh's box is the one at `boxes + 24 sel` when the record's +0x5b is nonzero, else the one at
`boxes` (selector 0), `boxes` being the box array's address (record +0x38).

1.6 **The matrix holder**: +0x20, u64, the address of the **matrix palette**. Bone `b`'s matrix is the 64 bytes at
`palette + 64 b`: four columns `C0, C1, C2, C3` of four floats each (a vector each), at +0, +16, +32, +48.

1.7 **The flags argument** (3rd argument, `flags`): only bit 0 is used ("per-vertex allowed").

1.8 **The output box** (2nd argument, `out`): six floats, `min x, y, z` at +0, +4, +8 and `max x, y, z` at +12, +16,
+20.

## 2. The box of one bone, and of one mesh

2.1 **The box under a matrix** (local box `cx, cy, cz, hx, hy, hz` and a bone's columns `C0, C1, C2, C3`), vectors,
all four lanes:
- `p = C0 * cx`;
- `t1 = fma(C1, cy, p)` (lane by lane: `C1[l] * cy + p[l]`, one rounding);
- `t2 = fma(C2, cz, t1)`;
- `ctr = t2 + C3`;
- `e0 = |C0| * hx`, `e1 = |C1| * hy`, `e01 = e0 + e1`, `e2 = |C2| * hz`, `ext = e01 + e2` (`|C|` is the absolute value,
  lane by lane: the sign bit cleared);
- `lo = ctr - ext`, `hi = ctr + ext`.
Lanes 0 to 2 of `lo` and `hi` are the corners used below; lane 3 is computed (its status bits count) and enters no
box, but the last box under a matrix the call computes is left below the stack top with all four lanes (4.1).

2.2 **A single-bone mesh** (record +0x5a zero): the mesh's box is `acc = (lo.x, lo.y, lo.z, hi.x, hi.y, hi.z)` of the
box under the matrix of the one bone (record +0x54).

2.3 **A multi-bone mesh** (record +0x5a nonzero): start from `acc = (FLT_MAX, FLT_MAX, FLT_MAX, -FLT_MAX, -FLT_MAX,
-FLT_MAX)` (the first three are the minimum `amin`, the last three the maximum `amax`). Then for each bone `j = 0, 1,
..., count - 1` in order: bone number `b = ` the u16 at `bones + 2 j`; compute the box under bone `b`'s matrix (2.1),
then, in this order, for lanes `k = x, y, z` each:
1. compare `amin[k]` with `lo[k]` (first operand `amin[k]`): when `amin[k] > lo[k]`, `amin[k] = lo[k]`;
2. compare `amax[k]` with `lo[k]`: when `amax[k] < lo[k]`, `amax[k] = lo[k]`;
3. compare `amin[k]` with `hi[k]`: when `amin[k] > hi[k]`, `amin[k] = hi[k]`;
4. compare `amax[k]` with `hi[k]`: when `amax[k] < hi[k]`, `amax[k] = hi[k]`.
(Step 1 for x, y, z, then step 2 for x, y, z, and so on; each comparison sees the values the earlier steps left.
"Greater" and "less" are false for unordered operands, so a NaN corner is never taken.) The comparisons are quiet
(section 0). With `count` = 0 the mesh's box stays at the start values.

2.4 **The offset**: when the model's flags (model +0x2fc) have bit 8 set, the mesh's box is moved:
`amin.x = amin.x + o0`, `amin.y = amin.y + o1`, `amin.z = amin.z + o2`, `amax.x = amax.x + o0`, `amax.y = amax.y + o1`,
`amax.z = amax.z + o2` (six additions, the box's value the first operand). Otherwise nothing.

## 3. The call

3.1 **The output box is set first**: the six words `FLT_MAX, FLT_MAX, FLT_MAX, -FLT_MAX, -FLT_MAX, -FLT_MAX` are stored
at `out`, before anything else is read. With `n` = 0 (no mesh) that is the whole call.

3.2 **The meshes**, `i = 0, 1, ..., n - 1` in order (the count and every other field are read afresh per mesh; nothing
the routine writes can change them unless they overlap the output box, which a kernel declines: 4): `idx` = the u16 at
`indexlist + 2 i`; the shape by the "shape of a mesh" function (1.2); the record through the shape's `key` (1.3).

3.3 **The per-vertex form**: when `flags` bit 0 is set AND the record's flags (record +0x4) have bit 4 clear, the mesh
takes the per-vertex form (its box is computed from its vertices, by other code). A kernel declines such a call (4).
Otherwise (flags bit 0 clear: the record's +0x4 is not read; or bit 4 set) the mesh's box is that of 2.2 or 2.3, then
2.4, using the local box of 1.5.

3.4 **Grow the output box** by the mesh's box, word by word, in this order: for `k = x, y, z`: compare the stored
`min[k]` (first operand) with `amin[k]`: when `min[k] > amin[k]`, store `amin[k]` there. Then for `k = x, y, z`: compare
the stored `max[k]` (first operand) with `amax[k]`: when `max[k] < amax[k]`, store `amax[k]` there. (Quiet comparisons;
unordered compares false, so a NaN is never stored here, and a NaN already in the box stays.) The stored words are
read from the output box (what 3.1 and the earlier meshes left there) and written back to it.

3.5 After the last mesh the routine returns. The output box holds the result.

## 4. What must be equal, and when to decline

A kernel answers a call whole or not at all (`INTERFACE.md`):
- **Done:** the six words handed back are exactly the words the routine leaves at `out`, and the reported status bits
  equal the routine's (a bit already set in the guest's status may be left out). The kernel writes nothing to guest
  memory; the caller stores the six words.
- **Declined:** nothing written anywhere; the caller then runs the game's routine. A kernel may decline any call; it
  MUST decline a call it cannot answer with the routine's exact bits and status bits, and in particular:
  - **CLASS_FN**: the model has a mesh and its class table's +0x1f8 is not `call->shape_fn`, or +0x2f8 is not
    `call->mesh_box_fn` (the routine would call into other code);
  - **PER_VERTEX**: a mesh takes the per-vertex form (3.3);
  - **RANGE**: a byte the routine reads, or one of the 24 output bytes, is not inside the guest window `[0, end)`, or
    the working area (below) is not;
  - **VALUE, the flush boundary class**: with `fz` = 1, an operation of 2.1 has an exact value in the flush boundary
    class (section 0) in lanes 0 to 2, or in lane 3 of the last box under a matrix, where the Arm and Longshot's lift give different values (a zero against
    `2^-126`): the native path must give what the translated code gives;
  - **ALIAS**: a byte the routine reads lies in the output box (the routine writes the output box during the call and
    would read its own values back), or in the routine's **working area**, the 0x300 bytes `[stack - 0x300, stack)`
    below the stack top at the call (the routine writes there during the call); or the output box overlaps the
    working area.
- **Memory the routine reads** (a kernel reads nothing else: other guest pages may not be mapped): the model's
  bytes `[model, model + 0x300)` (a model object is at least that long; the routine reads the fields of 1.1, the offset
  only when bit 8 is set); the class table's `[table + 0x1f8, table + 0x300)`; the index list's `2 n` bytes; per mesh
  the shape table's 8 bytes at `shapes + 8 idx`, the shape's u16 at +0x18, the entry's first 8 bytes, the record's
  `[record, record + 0x5c)`, the sub-record's u16 at +0x34 (only when the selector is used), the local box's 24 bytes,
  the holder's `[holder, holder + 0x28)`, the bone list's `2 count` bytes (multi-bone meshes), and 64 bytes of matrix a
  bone. With `n` = 0 only the model's mesh count is read. Pages: a kernel may read whole objects as listed; it must not
  touch memory outside them.
- The output box's words that the routine stores and later reads are only its own (3.4): no other read sees them
  unless it overlaps the output box (ALIAS above).

### 4.1 What the routine leaves below the stack top

The working area is the 0x300 bytes `[stack - 0x300, stack)`. The routine's working values stay there after it
returns, and later code that runs with the same or a lower stack top may read them before writing them (the bounding
sphere routine does: it copies twelve such bytes into a record). So these bytes are an output of the call. A done call
leaves exactly the following (offsets below `stack`, little-endian; every byte not listed keeps the value it had at
the call):

| Bytes | When | What |
|---|---|---|
| `[stack - 0x60, stack)` | always | the routine's register save area: the 96 bytes of the caller's state the routine saves on entry and restores on return (twelve 64-bit values: the caller's frame record and its callee-saved general registers). They are the caller's, not computed here: INTERFACE.md says who writes them |
| `[stack - 0x258, stack - 0x250)` | `n` >= 1 | the 64-bit address `stack - 0x98` |
| `[stack - 0x250, stack - 0x248)` | `n` >= 1 | `out` (64-bit) |
| `[stack - 0x248, stack - 0x240)` | `n` >= 1 | `model` (64-bit) |
| `[stack - 0x240, stack - 0x238)` | `n` >= 1 | the matrix holder's address (model +0xf8, 64-bit) |
| `[stack - 0x1f8, stack - 0x1f0)` | `n` >= 1 | the last mesh's entry address, `entries + 0x70 key` (1.3; 64-bit) |
| `[stack - 0x1f0, stack - 0x1e8)` | `n` >= 1 | the last mesh's local box address, `boxes + 24 sel` (1.5; 64-bit) |
| `[stack - 0x1e8, stack - 0x1d0)` | `n` >= 1 | the last mesh's box as 2.4 leaves it (`amin.x, amin.y, amin.z, amax.x, amax.y, amax.z`: six floats, after the offset when it is used) |
| `[stack - 0x180, stack - 0x170)` | a box under a matrix was computed in the call | `lo` of the last box under a matrix the call computed (2.1: all four lanes, lane 3 included, as 2.1 computes it) |
| `[stack - 0x170, stack - 0x160)` | the same | `hi` of that box (four lanes) |
| `[stack - 0xb8, stack - 0xb0)` | `n` >= 1 | `model` (64-bit) |
| `[stack - 0xb0, stack - 0xac)` | `n` >= 1 | the last mesh's shape `key` (1.3), as a 32-bit integer (zero-extended) |

"The last mesh" is mesh `n - 1`; "the last box under a matrix" is the one of the last bone the call put a box under,
which belongs to the last mesh with at least one bone (a multi-bone mesh with `count` = 0 computes none). With `n` = 0
only the save area is written. A declined call writes none of this (the translated routine then writes it).

## 5. How exactness can be reached on x86 (guidance; the rules above are what counts)

These are properties of IEEE and Arm arithmetic:
- **The class.** (The flush boundary class of section 0 lies outside it: an operation in it has a host result of
  exactly `2^-126`, which is not above `2^-126`.) When, for every arithmetic operation of the call (all four lanes of 2.1 included): every product and
  every fused multiply-add gives a finite result of magnitude above `2^-126` (strictly), or is finite with a zero
  multiplicand; every sum is finite; and, with `fz` = 1, no operand of any arithmetic operation is a nonzero subnormal
  and every sum is zero or of magnitude above `2^-126` — then nothing is NaN, infinite or tiny, the host's IEEE
  round-to-nearest gives the Arm's bits, flush-to-zero changes nothing, and the only flag is IXC (already set). Every
  comparison then has finite operands that are zero or normal (with `fz` = 1) and raises nothing. A call outside the
  class may be declined (VALUE); a kernel that proves more (an exact cancellation to zero in a fused multiply-add,
  say) may answer more.
- **The fused multiply-add.** Where the build has a hardware FMA (`__FMA__`, or an AArch64 host) it gives the fused
  result. Without one, `a * b + z` computed in binary64 is exact in its product (two binary32 multiplicands) and rounds
  once in the sum; rounding that binary64 value to binary32 gives the fused result unless the binary64 value lies
  exactly halfway between two binary32 values (its 29 low fraction bits are `1` followed by 28 zeros), where the double
  rounding may differ: decline there, or resolve it exactly.
- **Comparisons** in the class: plain IEEE comparisons of the values, with the operand order of 2.3 and 3.4 (`>` and
  `<` are false for equal values, so `+0` and `-0` never replace each other).
- **A NaN or a flag** outside the class: take it from the rules of section 0, or decline.
- The host float environment: round to nearest, its denormals-are-zero and flush-to-zero modes off (`INTERFACE.md`).
- The compiler must not contract a multiplication and an addition into a fused operation where 2.1 has none (the
  harness also builds the file with `-ffp-contract=on`): keep `#pragma STDC FP_CONTRACT OFF` / `#pragma clang fp
  contract(off)` in the file.
