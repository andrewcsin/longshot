# One bone's animation curves at a frame: what the kernel computes

A routine of a skeletal animation library (NintendoWare g3d's data layout) evaluates every animation curve of one bone
at a frame: the frame is wrapped into each curve's span, the curve's cache record is moved to the segment that holds
the frame (a key search), the segment's value is computed (cubic, linear, step, or one key a frame) and stored into the
bone's result. The kernel computes, bit for bit, everything the routine writes, as a PLAN the caller stores, or declines
(the caller then runs the game's routine). Byte offsets are little-endian; "float" is IEEE-754 binary32; "u16", "i16",
"u8", "i32", "u32", "u64" are little-endian integers.

## 1. The arithmetic and the acceptance rule

### 1.1 Operations

Every float operation is binary32, rounded to nearest, ties to even: `a + b`, `a - b`, `a * b`, `a / b` each rounded
once; `fused(a * b + c)` is the exact `a * b + c` rounded ONCE. Converting an integer to float rounds to nearest even;
converting a float to an integer is said each time (truncation toward zero, or the floor). Compares of floats are
ordinary IEEE compares (no NaN reaches one: a NaN operand is declined first). Signed zeros follow IEEE
(`+0 + -0 = +0`, `-0 + +0 = +0`, `-0 + -0 = -0`); the additions of `acc` below (section 5.4) are real additions.

The kernel runs on the host in its default float mode (round to nearest, no flush to zero, no denormals-are-zero). The
game runs with flush to zero on or off; the rule below makes both give the same bits.

### 1.2 The acceptance rule

A value is ACCEPTABLE when it is a zero of either sign, or finite with a magnitude of at least 2^-125 (biased exponent
2 or more): no NaN, no infinity, no subnormal, nothing in [2^-126, 2^-125).

Throughout sections 3 to 6, "CHECK x" means: if `x` is not acceptable, the call is declined. In addition:
- a product `a * b` that is CHECKED and is zero while both `a` and `b` are nonzero declines (it underflowed);
- a quotient `a / b`: a zero divisor declines; a quotient that is CHECKED and is zero while `a` is nonzero declines;
- a fused result that is CHECKED and is zero declines unless the exact `a * b + c` is zero (compute it in binary64: the
  product of two floats is exact there).

Every operation result in the formulas below is CHECKED (sums, differences, products, quotients, fused results), and so
is every float the text says is CHECKED when it is read. A float that is only copied (moved into a record or out as a
value without an operation) is not checked unless the text says so. Integers converted from small integers (frame
numbers, key codes) need no check: they are exact.

A declined call: the kernel returns 0; the plan's contents do not matter. The checks of one call are all or nothing.
(Why: under this rule the game raises no float status flag but "inexact", which the caller already requires set.)

### 1.3 Builds without the needed instructions

The kernel exists for x86-64 with SSE4.1 and FMA enabled at compile time (`__SSE4_1__` and `__FMA__` defined). In a
build where either is missing it declines every call.

### 1.4 Integer conversions that decline

- `trunc32(x)`: `x` truncated toward zero to a signed 32-bit integer. Declines when `|x| >= 2^31`.
- `floor32(x)`: the largest signed 32-bit integer not above `x`. Declines when `|x| >= 2^31`.

## 2. Data (guest memory, read only through `mem`)

The bone's animation HEADER at `anim`: the u64 at `anim + 8` is the address of its curves; the u8 at `anim + 0x2e` is
the curve count `n` (0 to 255).

A CURVE is 0x30 bytes (curve `i` at `curves + 0x30 i`):

| offset | type | meaning |
|---|---|---|
| +0x00 | u64 | address of the key FRAMES (the search's array: one element per key, plus one more after the last) |
| +0x08 | u64 | address of the KEYS (the values; layout by the evaluator, section 5) |
| +0x10 | u16 | flags (below) |
| +0x12 | u16 | `nk`: the key count |
| +0x14 | u32 | `off`: where the curve's value goes, `result + off` |
| +0x18 | float | `start`: the span's first frame |
| +0x1c | float | `end`: the span's last frame |
| +0x20 | | not read |
| +0x24 | float | `vscale`: the value scale of integer keys |
| +0x28 | float | `voffset`: the value offset of integer keys |
| +0x2c | float | `delta`: the value gained per period (relative repeat) |

Flags: bits 0-1 `ftype` (which key search: an entry of the search table), bits 2-3 `ktype` (which evaluator: an entry
of the evaluator table), bits 4-7 `ctype` (0 cubic, 1 linear, 2 one key a frame, 3 step), bits 8-9 the wrap mode BEFORE
the span, bit 10 "the search table's second half", bits 12-13 the wrap mode AFTER the span, bit 14 "generic path". Wrap
modes: 0 clamp, 1 repeat, 2 mirror, 3 relative repeat. Bit 7 of the first curve marks a vector curve.

A CACHE RECORD is 32 bytes (curve `i`'s at `cache + 32 i`):

| offset | type | meaning |
|---|---|---|
| +0x00 | float | `f0`: the cached segment's first frame |
| +0x04 | float | `f1`: the frame where the segment ends |
| +0x08 | i32 | `idx`: the segment's key |
| +0x0c .. +0x1b | 4 floats | the segment's values: cubic `A0, A1, A2, A3`; linear: the value and the step to the next key; step: the value |
| +0x1c | u8 | `valid`: the values at +0x0c are the segment's |
| +0x1d .. +0x1f | | never touched |

Only assignments named in the search or evaluation change a byte of the record copy. Linear preserves +0x14..+0x1b,
and step preserves +0x10..+0x1b. Bytes +0x1d..+0x1f retain their entry values on every path.

The bone's RESULT at `result`: each curve's value is a float at `result + off`.

## 3. The call

1. Read the u8 at `anim + 0x2e`: `n`. If `n = 0`: done, `plan->n = 0`, nothing else read.
2. Read the u64 at `anim + 8` (the curves' address) and the `0x30 n` bytes of the curves; ask `mem(cache, 32 n)` for
   the records (they are written, not counted as read in step 7). Any NULL: decline.
3. If the first curve's flags have bit 7 set (a vector curve): decline.
4. CHECK `frame`.
5. For each curve `i` from 0 to `n - 1`, in order: if its flags lack bit 14: decline. Take a copy `r` of its record
   (as it is before the call); evaluate the curve (sections 4 and 5) on `r`, which updates `r` and gives the value `v`;
   `plan->rec[i] = r`, `plan->changed[i]` = whether `r` differs from the record before (any of its 32 bytes),
   `plan->off[i] = off`, `plan->val[i] = v`.
6. The RESULT RANGE is `[result + min off, result + max off + 4)` over the `n` curves (one range from the smallest to
   the largest offset, whatever lies between); `mem` must give it (else decline). It must not overlap the records
   `[cache, cache + 32 n)`.
7. Nothing the call writes may lie on anything it read: neither the records `[cache, cache + 32 n)` nor the result
   range may overlap any range READ by the call (the header byte `[anim + 0x2e, + 1)`, the 8 bytes at `anim + 8`, the
   curves, every table word and table entry read (section 6), every frames range and keys range read (sections 4, 5:
   only those the call actually read, with the sizes given there)). Overlap of `[a, a + an)` and `[b, b + bn)`:
   `a < b + bn` and `b < a + an`, 64-bit unsigned. Any overlap: decline.
8. Done: `plan->n = n`, return 1. The caller stores, for `i = 0 .. n - 1`: the record `plan->rec[i]` at `cache + 32 i`
   if `plan->changed[i]`, then the 4 bytes of `plan->val[i]` at `result + plan->off[i]` (a later curve's value at the
   same offset overwrites an earlier one).

The kernel may keep a list of the ranges it read for step 7 and may decline a call whose list would grow past what it
keeps; how many it keeps is the kernel's choice. Bones in play have at most a few dozen curves.

## 4. One curve: the frame wrapped, the segment found

`flags`, `nk`, `start`, `end` from the curve; `r` its record copy; `frame` the call's frame.

1. If `ctype > 3`: decline.
2. CHECK `start`, CHECK `end`.
3. THE WRAP. `acc = +0`. If `frame > end` (AFTER the span) or else `frame < start` (BEFORE the span):
   - `len = end - start`; `d = frame - start` (after) or `d = start - frame` (before);
   - `q = d / len`; `p = trunc32(q)`; `pf` = `p` converted to float;
   - `rem = fused(d - len * pf)` (that is `fused((-len) * pf + d)`);
   - the mode `m` = flags bits 12-13 (after) or bits 8-9 (before):
     - 0 clamp: `fw = end` (after) or `start` (before);
     - 1 repeat: `fw = start + rem` (after) or `end - rem` (before);
     - 2 mirror: `fa = start + rem` and `fb = end - rem` (both computed, both CHECKED); `fw = fb` if `p` is odd, else
       `fa` (the same for after and before);
     - 3 relative repeat: CHECK `delta` (read); `fw = start + rem` (after) or `end - rem` (before);
       after the span, `k = pf`. Before the span, form the signed 32-bit integer `-p - 1`, then convert that integer
       to binary32, rounding to nearest, ties to even. In both cases `acc = (delta * k) + (+0)` with a rounded
       product followed by the addition of `+0`.
   Otherwise (inside the span) `fw = frame`.
   All of `len`, `d`, `q`, `rem` and the mode's results are CHECKED (the rule's quotient and fused zero tests apply).
4. Is the cached segment current? CHECK `r.f1`. If `r.f1 > fw`: CHECK `r.f0`; current when `fw >= r.f0` (else not).
   If `r.f1 > fw` is false, it is not current (and `r.f0` is not read as a float).
5. If not current, THE SEARCH:
   - `ctype = 2` (one key a frame): `t = fw - start`; `j = trunc32(t)`; `s = start + (j converted to float)`;
     `r.idx = j`, `r.valid = 0`, `r.f0 = s`, `r.f1 = s + 1`.
   - otherwise the search function found in the search table (section 6) at entry `ftype + 3 * (bit 10)` (that is
     byte offset `16 ftype + 0x30 * bit10`): `search_f32`, `search_s16` or `search_u8`; any other function word
     declines. The frames are read as `nk + 1` elements of 4, 2 or 1 bytes (the range read is that size, at the
     curve's frames address); then section 4.1 or 4.2.

The value is section 5, with `fw`, `acc` and the record `r` as the search left it.

### 4.1 Integer frames (`search_s16`: i16 elements in 1/32 frame; `search_u8`: u8 elements in whole frames)

`E(i)` is element `i` as a signed 32-bit integer (i16 sign-extended, or the u8's value). `LE(a, b)` compares two such
integers: SIGNED `a <= b` for i16; for u8, UNSIGNED: both taken as unsigned 32-bit integers (so a negative frame number
compares above every key). For an i16 key, `FR(v) = binary32(v) / 32.0`. For a u8 key,
`FR(v) = binary32(v)`. Both conversions and the division are exact, including fractional i16 frames.

1. If `nk = 0`: decline.
2. `x = fw * 32` (i16) or `x = fw` (u8); `w = floor32(x)`.
3. `last = nk - 1`. If `LE(E(last), w)` (at or past the last key): `r.idx = last`, `r.valid = 0`,
   `r.f0 = FR(E(last))`, `r.f1 = r.f0 + 1`. Done.
4. If `r.valid == 1` (exactly 1), the cached segment's neighbours first. `i = r.idx`; if `i < 0` or `i > nk`: decline.
   - If `E(i) == w` or not `LE(E(i), w)` (the key at `i` is at or after the frame): if `i - 1 >= 0` and
     `LE(E(i - 1), w)`: `r.f1 = ` the old `r.f0` (its bits), `r.idx = i - 1`, `r.valid = 0`, `r.f0 = FR(E(i - 1))`.
     Done. Otherwise go to step 5.
   - Else (the key at `i` is before the frame): if `i < last` and not `LE(E(i + 2), w)`: `r.f0 = ` the old `r.f1`
     (its bits), `r.idx = i + 1`, `r.valid = 0`, `r.f1 = FR(E(i + 2))`. Done. Otherwise go to step 5.
5. The full search. `r.valid = 0`. The estimate
   `e = ((w - E(0)) * nk) / (E(last) - E(0))`, in 32-bit arithmetic: the difference and the product wrap modulo 2^32,
   the division is signed 32-bit truncating toward zero, a division by zero gives 0, and `-2^31 / -1` gives `-2^31`.
   - If `e >= nk`: CHECK the curve's `end` (read again); `r.idx = last`, `r.f0 = end`, `r.f1 = end + 1`. Done.
   - If `e < 0`: decline.
   - `i = e`. If `LE(E(i), w)`: while `i + 1 <= last` and `LE(E(i + 1), w)`: `i = i + 1`. Else: repeat { if `i = 0`:
     decline; `i = i - 1` } until `LE(E(i), w)`.
   - `r.idx = i`, `r.f0 = FR(E(i))`, `r.f1 = FR(E(i + 1))`.

### 4.2 Float frames (`search_f32`)

`F(i)` is float element `i`. Every `F(i)` the steps compare or compute with is CHECKED when read.

1. If `nk = 0`: decline. `last = nk - 1`.
2. CHECK `F(last)`. If `fw >= F(last)`: `r.idx = last`, `r.valid = 0`, `r.f0 = F(last)`, `r.f1 = F(last) + 1`. Done.
3. CHECK `F(0)`.
4. If `r.valid == 1` (exactly 1): `i = r.idx`; if `i < 0` or `i > nk`: decline. CHECK `F(i)`.
   - If `F(i) >= fw`: if `i - 1 >= 0`: CHECK `F(i - 1)`; if `fw >= F(i - 1)`: `r.f1 = ` the old `r.f0` (its bits),
     `r.idx = i - 1`, `r.valid = 0`, `r.f0 = F(i - 1)`. Done. Otherwise go to step 5.
   - Else, if `i < last`: CHECK `F(i + 2)`; if not `F(i + 2) <= fw`: `r.f0 = ` the old `r.f1` (its bits),
     `r.idx = i + 1`, `r.valid = 0`, `r.f1 = F(i + 2)`. Done. Otherwise go to step 5.
5. The full search. `r.valid = 0`. `e = trunc32(((fw - F(0)) * N) / (F(last) - F(0)))`, `N` = `nk` as a float (four
   operations, each CHECKED; a zero divisor declines).
   - If `e >= nk`: CHECK `end`; `r.idx = last`, `r.f0 = end`, `r.f1 = end + 1`. Done.
   - If `e < 0`: decline.
   - `i = e`. If `fw >= F(i)`: loop { if `i + 1 > last`: decline; if `F(i + 1) <= fw`: `i = i + 1`, else stop }.
     Else: repeat { if `i = 0`: decline; `i = i - 1` } until not `fw < F(i)`.
   - `r.idx = i`, `r.f0 = F(i)`, `r.f1 = F(i + 1)` (copies of the bits).

## 5. One curve: the value

`r.valid` here means: the byte is nonzero (any nonzero value), unlike the searches' "exactly 1".

The evaluator: for `ctype = 2` it is `linear_f32` (no table read). Otherwise the function found in the table of the
curve type (cubic table for `ctype` 0, linear table for 1, step table for 3; section 6) at entry `ktype` (byte offset
`16 ktype`). The evaluator found decides the layout and the formula, whichever table it came from (an entry may hold
another family's function: it is evaluated as that function). Only the nine cubic, linear and step value words are
accepted here. A search word or an unknown word in an evaluator slot declines.

For every key-value read, `last` is the signed integer `nk - 1`. Decline before reading keys if `r.idx < 0` or
`r.idx > last`. An empty array has `last = -1`, so every such read declines, including for one key a frame.
An evaluator using valid cached values reads no keys and makes no key-index test.

### 5.1 Cubic (`cubic_f32`, `cubic_u16`, `cubic_u8`)

Keys: `cubic_f32`: `nk` pairs of floats (value, slope), 8 bytes each, from the keys address. `cubic_u16`: a head of
two floats (`sscale`, `soffset`) then `nk` pairs of u16 codes (value code, slope code), 4 bytes each. `cubic_u8`: the
same head, then `nk` pairs of u8 codes, 2 bytes each. The keys range read is `8 nk`, `8 + 4 nk` or `8 + 2 nk` bytes,
and it is read only when `r.valid` is zero.

1. CHECK `r.f0`, CHECK `r.f1`; `len = r.f1 - r.f0`.
2. If `r.valid`: CHECK the four values `A0, A1, A2, A3` at +0x0c, +0x10, +0x14, +0x18 (read from the record).
3. Else: `i = r.idx`, `last = nk - 1`; if `i < 0` or `i > last`: decline. Key `i`'s value `val0`:
   float keys: CHECK the float; integer keys: `val0 = fused(code * vscale + voffset)` with `vscale`, `voffset` CHECKED
   and the value code converted to float.
   - If `i = last`: the value is `val0` (step 4 is skipped; the record is not changed). Go to 5.4 with `v = val0`.
   - Else the slopes and the next value. Integer keys: CHECK `sscale`, `soffset`;
     `sl0 = fused(slope code of key i * sscale + soffset)`, `val1 = fused(value code of key i+1 * vscale + voffset)`,
     `sl1 = fused(slope code of key i+1 * sscale + soffset)`. Float keys: CHECK and read `sl0` (key `i`'s slope),
     `val1` (key `i + 1`'s value), `sl1` (key `i + 1`'s slope).
   - `r.valid = 1`; `dv = val1 - val0`;
     `A3 = fused(dv * (-2) + (len * (sl0 + sl1)))` (the sum rounded, the product rounded, then fused);
     `A2 = fused(dv * 3 + (-(len * fused(sl0 * 2 + sl1))))` (the inner fused result, the product rounded, negated);
     `A1 = len * sl0`; `A0 = val0`. Store `A0, A1, A2, A3` at +0x0c .. +0x18.
4. `t = (fw - r.f0) / len`; `B = fused(A3 * t + A2)`; `C = fused(A1 * t + A0)`; `v = fused((t * B) * t + C)` (the
   product `t * B` rounded first).

### 5.2 Linear (`linear_f32`, `linear_u16`, `linear_u8`; also every `ctype = 2` curve)

Keys: `nk` values, floats (4 bytes) or u16 / u8 codes (2 / 1 bytes) with no head; the keys range read is `4 nk`,
`2 nk` or `nk` bytes, and only when `r.valid` is zero. KEY(k) = the float (CHECKED) or
`fused(code k * vscale + voffset)` (`vscale`, `voffset` CHECKED).

1. If `r.valid`: CHECK `g = ` the value at +0x0c and `h = ` the step at +0x10.
2. Else: `i = r.idx`, `last = nk - 1`; if `i < 0` or `i > last`: decline. `g = KEY(i)`.
   - If `i = last`: the value is `g` (the record is not changed). Go to 5.4 with `v = g`.
   - Else: store `g` at +0x0c; `h = KEY(i + 1) - g`; `r.valid = 1`; store `h` at +0x10.
3. CHECK `r.f0`, CHECK `r.f1`; `v = g + ((h * (fw - r.f0)) / (r.f1 - r.f0))` (each operation rounded, in that order).

### 5.3 Step (`step_f32`, `step_u16`, `step_u8`)

Keys as 5.2 (the keys range is read only when `r.valid` is zero).
1. If `r.valid`: `v` = the value at +0x0c (CHECKED).
2. Else: `i = r.idx`; if `i < 0` or `i > nk - 1`: decline. `v = KEY(i)`; `r.valid = 1`; store `v` at +0x0c.

### 5.4 The stored value

The curve's value is `v + acc` (one rounded addition, also when `acc` is `+0`: a `-0` becomes `+0`).

## 6. Dispatch: the library's tables

`AnimCurveLib` gives the guest addresses of four TABLE WORDS (search, cubic, linear, step). Looking up entry byte
offset `o` of a table: read the u64 at the table word's address (an 8-byte read range): the table's address `T`; read
the u64 at `T + o` (an 8-byte read range): the FUNCTION WORD. (The entry's second 8 bytes are not read.) A read that
`mem` refuses declines. The search table accepts the three search words in `AnimCurveLib` at byte offsets
`16 ftype + 0x30 * bit10` (entries 0 to 6). The other tables accept the nine value words at byte offset `16 ktype`.
For `ktype = 3`, read the eight bytes at `T + 48` for the selected cubic, linear or step table. This address depends
only on that table's base.

The game reads the same table words and entries again for every curve; nothing the call writes may land on them (step
7), so a kernel may look each one up once per call and keep it.
