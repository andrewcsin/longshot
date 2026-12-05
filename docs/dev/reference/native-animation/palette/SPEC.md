# A model's skinning matrix palette: what the kernel computes

The two loops of a skeletal animation library's routine (NintendoWare g3d's data layout) that fill a model's skinning
matrix palette: one 3x4 matrix per palette entry, the smooth-skinned entries first (a bone's world matrix times the
entry's inverse bind matrix), then the rigid ones (a bone's world matrix as it is). The routine runs code of its own
before the loops (a call that returns the palette buffer) and after them (two calls); the kernel does the two loops
only, computed bit for bit as the game computes them, or declines (writes nothing). Byte offsets are little-endian;
"float" is IEEE-754 binary32.

## 1. The arithmetic and the acceptance rule

### 1.1 Operations

- `a * b`: the product rounded once (round to nearest, ties to even); `a + b` likewise.
- `fused(a * b + c)`: the exact value of `a * b + c` rounded ONCE.
- Signed zeros follow IEEE (`+0 + -0 = +0`, `-0 + -0 = -0`). Where the text adds `+0` on purpose (section 4), that
  addition is part of the result: it turns a `-0` into `+0`.

The kernel runs on the host in its default float mode (round to nearest, no flush to zero, no denormals-are-zero). The
game runs with flush to zero on or off; the rule below makes both give the same bits.

### 1.2 The acceptance rule

A value is ACCEPTABLE when it is a zero of either sign, or finite with a magnitude of at least 2^-125 (biased exponent
2 or more): no NaN, no infinity, no subnormal, nothing in [2^-126, 2^-125).

A call is DONE only when, for every smooth entry (section 4): every value listed there as CHECKED is acceptable; every
product listed whose result is zero has a zero operand (else it underflowed); and every fused result that is zero has
an exact value `a * b + c` of zero (compute it in binary64: the product of two floats is exact there). Rigid entries
are copies and check nothing. A call that fails any rule, or any condition of sections 2 and 3, is DECLINED: the kernel
returns 0 and writes nothing the caller will use. (Why: under this rule the game raises no float status flag but
"inexact", which the caller already requires set.)

### 1.3 Builds without the needed instructions

The kernel exists for x86-64 with SSE4.1 and FMA enabled at compile time (`__SSE4_1__` and `__FMA__` defined). In a
build where either is missing it declines every call.

## 2. Data (all in guest memory, read only through `mem`)

The model OBJECT at `obj` (the kernel asks for its first 0x28 bytes):

| offset | type | meaning |
|---|---|---|
| +0x00 | u64 | address of the model's resource |
| +0x20 | u64 | address of the bones' world matrices |

The RESOURCE at `res` (the kernel asks for the 0x26 bytes from `res + 0x18`):

| offset | type | meaning |
|---|---|---|
| +0x18 | u64 | address of the palette's bone indices: one signed 16-bit bone index per palette entry |
| +0x20 | u64 | address of the inverse bind matrices: 48 bytes per smooth entry, three rows of four floats |
| +0x3a | u16 | `smooth`: the number of smooth entries |
| +0x3c | u16 | `rigid`: the number of rigid entries |

A WORLD MATRIX is 64 bytes: four columns of four floats, column `c` at +16c, so `Mc[j]` (column `c`, row `j`) is the
float at `+16c + 4j`. Bone `b`'s world matrix is at `world + 64 * b`, with `b` signed (a negative index lies before
`world`; 64-bit arithmetic, wrapping).

Widen both counts to unsigned 32-bit integers before adding them. The total `n = smooth + rigid` ranges from 0 to
131070. Use this full count for the room test, the `2 n` index bytes, the `48 n` palette span, the entry loop and the
returned byte count. Only the `smooth` entries have inverse binds. Entry `i` occupies 48 bytes at `out + 48 i`.

## 3. What is asked of memory, and what declines before any arithmetic

In this order (a NULL answer declines):
1. `mem(obj, 0x28)`; `res` = the u64 at `obj`, `world` = the u64 at `obj + 0x20`.
2. `mem(res + 0x18, 0x26)`; the index array's address, the inverse binds' address, `smooth`, `rigid` from it.
3. If `48 n > room`: decline.
4. If `n > 0`: `mem(indices, 2 n)`. If `smooth > 0`: `mem(inverse binds, 48 smooth)`.
5. If `n > 0`: the palette `[out, out + 48 n)` must not overlap any of `[obj, obj + 8)`, `[obj + 0x20, obj + 0x28)`,
   `[res + 0x18, res + 0x3e)`, `[indices, indices + 2 n)`, and (if `smooth > 0`) `[inverse binds, + 48 smooth)`:
   else decline. (Two ranges `[a, a + an)` and `[b, b + bn)` overlap when `a < b + bn` and `b < a + an`, in 64-bit
   unsigned arithmetic.) The game reads these while it writes the palette.
6. For each entry `i` from 0 to `n - 1`: its bone `b` = index `i`; `mem(world + 64 b, 64)`; and the palette range must
   not overlap `[world + 64 b, + 64)`: else decline.

If `n = 0` the call is done with nothing to write (`*bytes = 0`).

## 4. The entries

Entry `i < smooth` (SMOOTH), with the bone's world matrix `M0 .. M3` (columns) and the entry's inverse bind rows `A0`,
`A1`, `A2` (four floats each, at `inverse binds + 48 i`, `+16`, `+32`). Its row `j` (j = 0, 1, 2), lane `k` (k = 0 to 3):

    p      = A0[k] * M0[j]
    p      = fused(A1[k] * M1[j] + p)
    p      = fused(A2[k] * M2[j] + p)
    row j, lane k = (+0 + p)            for k = 0, 1, 2
    row j, lane 3 = (M3[j] + p)         for k = 3

So each row is the inverse bind's three rows weighted by the world matrix's row `j`, plus `(0, 0, 0, M3[j])`; the `+0`
is a real addition (a `-0` sum becomes `+0`).

CHECKED for a smooth entry: all 16 floats of the world matrix (all four columns, all four rows, the ones not used too);
all 12 floats of the inverse bind; the 12 products `A0[k] * M0[j]` (also the zero-product rule); the 24 fused results
(also the fused zero rule); the 12 row values.

Entry `i >= smooth` (RIGID): row `j` = `(M0[j], M1[j], M2[j], M3[j])`, the world matrix's row `j`, copied bit for bit
(any value, NaN included; nothing checked).

## 5. Output

Done: entry `i`'s three rows (48 bytes, row 0 first, lane 0 first) at `scratch + 48 i`, `*bytes = 48 n`, return 1; the
caller copies the `*bytes` bytes to `out`. Declined: return 0; whatever is in `scratch` is not used.

## 6. Values handed back at the loops' end

None. The rest of the routine reads one value the loops leave: the model's index (an argument of the routine) widened
with its sign to 64 bits. It does not depend on the loops' data; the caller restores it itself (LIVE.md has the
analysis). The kernel is all or nothing: it does every entry or none.
