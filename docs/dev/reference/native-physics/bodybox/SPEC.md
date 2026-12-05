# Body box update in the solver's last substep

Once per body, at the end of a physics step, the game refreshes what the broadphase and the solver know about the body. For a moving body it first rebuilds three quantised speed bounds and the body's precise transform from its motion's integrated state. For every body it then computes the world box of the body's shape, grows it by a margin and by the motion's reach, stores two quantised margins, and either keeps the box the body already stores or replaces it. When the new box leaves the stored box or the given box, it appends small records to two streams of the simulation thread.

This file says what is computed, in which order the rounded operations happen, and which bytes are written. `INTERFACE.md` gives the C interface, the guest memory the call may touch and the declines. `HARNESS.md` describes the check.

## 0. Conventions

**Numbers.** A single is IEEE binary32 and a double is IEEE binary64, both little-endian, with no alignment precondition. Every arithmetic operation is one IEEE operation with its own rounding to nearest, ties to even: add, subtract, multiply, square root, widening a single to a double, narrowing a double to a single. There is no fused multiply-add, no reassociation and no reciprocal estimate. Grouping is exactly as written: `(a + b) + c` is two additions, the inner one first. Inside the domain of section 0.1 the order of the two operands of one addition or multiplication does not change its value.

**Components.** Boxes and vectors here have three components, numbered 0, 1 and 2 (x, y and z). Where a pair of values `(p0, p1)` meets three components, component `j` uses `p[j mod 2]`, so components 0 and 2 both use `p0`.

**Signs and encodings.** `|a|` clears the sign bit and `-a` flips it, on the encoding, exactly. `single(h)` for a 16-bit value `h` is the single whose encoding is `h` times 65536 (the 16 bits are the single's upper half, the lower half zero). `float(n)` for a byte converts the unsigned byte exactly.

**Extrema.** `max(a, b)` is the larger and `min(a, b)` the smaller operand, returned exactly. When both are zeros, `min` returns negative zero if either operand is negative zero and `max` returns negative zero only if both are. (The host's own minimum and maximum instructions differ on signed zeros; do not rely on them for zeros.)

**Comparisons** (`<`, `<=`, `>`, `>=`, `==`) are numeric: the two zeros compare equal.

**Truncation.** `trunc(a)` converts a single to a signed 32-bit integer toward zero, saturating: values at or above `2^31` give `2^31 - 1`, values below `-2^31` give `-2^31`.

**Outward rounding.** `outLower(P)` and `outUpper(P)` narrow a double box corner to a single so that rounding moves away from the box's inside. Let `U` be the unsigned 64-bit encoding of `P` and let the step be `2^28` units of that **integer encoding** (half a unit in the last place of a single). Choose the direction from the value `P`:

| Corner | Add the step to `U` when | Subtract it otherwise |
|---|---|---|
| `outLower` | `P <= 0` (either zero included) | `P > 0` |
| `outUpper` | `P >= 0` (either zero included) | `P < 0` |

Use integer arithmetic modulo `2^64`, reinterpret the result as a double, and narrow it to a single, rounding to nearest. A zero corner (either sign) thus becomes a subnormal double of the same sign, which narrows to that same zero with flush-to-zero on or off. This stepped double is part of the outward rounding, not a value of the domain (section 0.1): a zero corner is in the domain and is answered.

**Named constants** (single encodings): `BYTE_SCALE` `0x3b808081` (about 1/255), `SPEED_SCALE` `0x4722f8e0`, `ROUND_UP` `0x3f7fbe77` (just under 1), `SWEEP_RATIO` `0x3c33abb1`.

### 0.1 The domain

The results below are those of the Arm under round to nearest, with flush-to-zero on or off, as long as every value stays ordinary. A call is **in the domain** when:

- every single or double that the steps below read or compute is finite and not subnormal (a zero of either sign is fine; the smallest normal itself is fine as an input). The one exception is the stepped double inside the outward rounding (section 0, "Outward rounding"); every other subnormal, such as a subnormal `P - double(hi)` in section 3, is outside the domain;
- every rounded result `x` of an add, subtract, multiply or square root is exactly zero or satisfies `|x| > 2^-126` (singles) or `|x| > 2^-1022` (doubles), strictly, and finite; a result exactly equal to the smallest normal is outside the domain. Every square root's operand is zero or positive;
- every narrowing (the precise transform's two parts and every box corner after its outward step) gives a zero or a finite single `x` with `|x| > 2^-126`, the same strict predicate.

Inside the domain, flush-to-zero changes nothing and no NaN arises. Outside it, this file gives no result: the call is declined (`INTERFACE.md`). The cumulative IEEE status flags are not part of the result; the saturation flag is (section 6.3, and `INTERFACE.md`, "Float status").

### 0.2 Required decline at the smallest normal

Let `N = 2^-126`, the smallest positive normal single. With flush-to-zero on, a call must be declined when any single product of the steps below, or any narrowing (the precise transform's two parts, and every corner narrowed by an outward rounding, the reach's corners of section 6.1 included), has an exact value `v` with

    N − 2^-150 <= |v| < N

The exact value of a product is that of its two operands; it is representable in double precision. For a narrowing it is the double being narrowed (after the outward step, for an outward rounding). Every such value is tiny before rounding, so the Arm gives a zero of its sign; Longshot's translated routine rounds first and keeps the smallest normal of that sign. Section 0.1 already puts these calls outside the domain, because the rounded value is exactly the smallest normal; with flush-to-zero on the decline is **required**, even where the value would not change any written byte, and it covers the products whose values only decide the saturation flag. With flush-to-zero off the two agree and section 0.1's optional decline is unchanged.

Sums and differences of two singles never land in the interval (their exact values are multiples of `2^-149`), and square roots never do (an operand of at least `N` has a root of at least `2^-63`). Narrowing a sum of widened singles reaches it only from a corner of exactly `±N`; narrowing the precise transform's `P` or `P - double(hi)`, or a reach corner `pos[j] ± reach`, reaches it from any double in the interval.

## 1. Data at entry

The call names seven guest objects (`INTERFACE.md`). Offsets are in bytes. Fields not listed are not used.

**Body** (192 bytes; the only object written besides the stream blocks):

| Offset | Field |
|---|---|
| 0, 16, 32 | Transform rows `R0`, `R1`, `R2`: four singles each. Components 0 to 2 hold the rotation; the fourth single holds the body's local centre of mass, `c = (R0[3], R1[3], R2[3])` |
| 48 | High translation `H`: four singles; `H[3]` is used only by the margin (section 4) |
| 64 | Low translation `L`: three singles |
| 76, 78 | Quantised speeds `speedA`, `speedB`: 16 bits each (written) |
| 88 | Body identifier: 32 bits (appended to the first stream) |
| 92 | Flags: 16 bits. Bit 10 set means moving. Bit 4 is set when the box is stored |
| 94 | Quantised speed `speedC`: 16 bits (written) |
| 96 | Stored box: upper corner components 0, 1, 2, then lower corner component 2 (four singles) |
| 112 | Stored box: lower corner components 0, 1 (two singles) |
| 120 | Guest address of the shape (64 bits) |
| 140 | Byte. Bit 3 set selects the inline box (section 5.1) |
| 148, 150 | Quantised margins `marginA`, `marginB`: 16 bits each (written) |
| 154 | 16 bits: the body scale `s = single(value)` |
| 156 | Byte: the speed factor byte `k` |
| 157, 158, 159 | Bytes `n0`, `n1`, `n2`: the inline box's quantised half extents |
| 160 | Orientation quaternion `o = (x, y, z, w)`: four singles |
| 176 | 64 bits appended to the second stream |

**Motion** (singles): `marginFactor` pair at 48 and 52; `timeScale` at 64 and `timeScaleB` at 68 (used only for the saturation flag); `slack` at 80; `speedFactor` pair at 96 and 100; `speedLimit` pair at 104 and 108; `sweepFactor` pair at 120 and 124.

**Record**: `collisionFlags`, 32 bits at 32; `minimumMargin`, a single at 76.

**Given box** (32 bytes): lower corner, four singles at 0, then upper corner, four singles at 16. Components 0 to 2 are used.

**State**: the motion's orientation quaternion `m = (x, y, z, w)` at 0 (four singles); the centre of mass position `pos`, three doubles at 16, 24 and 32; and twelve singles `e[0]` to `e[11]` at 40, 44, ..., 84. The linear velocity is `lin = (e[6], e[7], e[8])` and the angular velocity, in the order used here, `ang = (e[10], e[11], e[9])`.

**Constants block** (singles, by offset): `K80`, `K84` (the shapes' bias pair); `K96`, `K100` (a speed cap pair); `K336`, `K340` (the margin pair's factors); `K512`, `K516` (the inline box's extent factors); `K640` (an added speed).

**Shape**, used when the inline bit is clear. Its box routine is one of three kinds, which the hook resolves (`INTERFACE.md`). Fields: a vertex descriptor at 56 (signed 32-bit displacement at 56, relative to the descriptor's own address 56; signed 32-bit count at 60); radius `rho`, a single at 104; a 16-bit radius scale at 108; four frame vectors `F0` to `F3` of four singles each at 128, 144, 160 and 176.

**Vertex initial bound**: three single encodings given by the hook, `init[0..2]` (section 5.2).

**Context** (may be null): at 1568, the guest address of the first stream's block; at 1888, the guest address of a holder whose signed byte at 677 is the second stream's index; at 1896, the guest address of the second stream's entries (80 bytes each; at 32 in an entry, the guest address of a writer whose first 64 bits are the second stream's block address).

## 2. Quantised speeds

If the moving bit (body flags bit 10) is clear, write zero to body bytes 76 to 79 (both `speedA` and `speedB`) and to 94 and 95 (`speedC`); the rest of this section and section 3 do not apply.

Otherwise, with `a = speedFactor[0]`, `b = speedFactor[1]`:

- `p0 = e[0] × a`, `p1 = e[1] × b`, `p2 = e[2] × a`; `len = sqrt((p0 × p0 + p1 × p1) + p2 × p2)`.
- `wide = sqrt((e[3] × e[3] + (e[4] × e[4] + e[5] × e[5])) + K640)`.
- `capped = min(len, K96)`; `aw = a × wide`.
- `f = (float(k) × BYTE_SCALE + 0) × s`: the product, then the addition of positive zero, then the product with `s`.
- `base = capped × f`.
- `rawA = timeScale × (base + aw) + ROUND_UP`, `rawB = timeScale × base + ROUND_UP`, `rawC = SPEED_SCALE × capped + ROUND_UP`.

Store, as 16-bit values: `speedA = clampU(trunc(rawA))` at 76, `speedB = clampS(trunc(rawB))` at 78, `speedC = clampU(trunc(rawC))` at 94. Here `clampU(n)` is `n` when `0 <= n < 65535` and 65535 otherwise (negative values included); `clampS(n)` is `n` when `n < 65535` and 65535 otherwise, stored as its low 16 bits (a negative `n` keeps its two's complement low half).

## 3. Orientation and precise transform (moving bodies only)

With the body's orientation `o`, let `q' = (-o.x, -o.y, -o.z, o.w)` (sign flips). With the state's orientation `m`:

- `r.x = (m.z × q'.y - m.y × q'.z) - (m.w × q'.x + m.x × q'.w)`
- `r.y = (m.x × q'.z - m.w × q'.y) - (m.y × q'.w + m.z × q'.x)`
- `r.z = (m.y × q'.x - m.z × q'.w) - (m.x × q'.y + m.w × q'.z)`
- `r.w = (m.w × q'.w - m.x × q'.x) - (m.z × q'.z + m.y × q'.y)`

and the relative orientation is `u = (-r.x, -r.y, -r.z, r.w)`. Its rotation rows come from `t = (u.x + u.x, u.y + u.y, u.z + u.z)` and the nine products

- `xx = t.x × u.x`, `yx = t.y × u.x`, `zx = t.z × u.x`, `yy = t.y × u.y`, `zy = t.z × u.y`,
- `xw = t.x × u.w`, `yw = t.y × u.w`, `zw = t.z × u.w`, and `zz = u.z × t.z`:

| Row | Component 0 | Component 1 | Component 2 |
|---|---|---|---|
| `N0` | `(1 - zz) - yy` | `yx + zw` | `zx - yw` |
| `N1` | `yx - zw` | `(1 - zz) - xx` | `zy + xw` |
| `N2` | `zx + yw` | `zy - xw` | `(1 - xx) - yy` |

The rotated local centre is, for `j = 0, 1, 2`, `rc[j] = N2[j] × c[2] + (N0[j] × c[0] + N1[j] × c[1])`, with `c` read at entry.

Then, per component `j`: `P = pos[j] - double(rc[j])` (a double subtraction), `hi = single(P)` (narrowing), `lo = single(P - double(hi))`.

Write the rows' components 0 to 2 at body 0, 16 and 32 (twelve bytes each; the fourth singles at 12, 28 and 44 stay), `hi` for components 0 to 2 at 48 (twelve bytes; `H[3]` at 60 stays) and `lo` at 64 (twelve bytes). From here on, "the transform" means the body's transform as it now is: rows `R0`, `R1`, `R2`, high `H` and low `L` after this step for a moving body, at entry otherwise. The local centre `c` and `H[3]` are never written.

## 4. Margin pair

For `i = 0, 1`: `t = marginFactor[i] × K(336 + 4i)` and `margin[i] = max(max(H[3] - t, t), minimumMargin)`.

## 5. The shape's box

The result is a lower corner `lower[0..2]` and an upper corner `upper[0..2]`, singles. Write `pos'[j] = double(H[j]) + double(L[j])` for the transform's precise position (a double sum).

### 5.1 Inline box (body byte 140, bit 3 set)

- Extents: `ex[0] = (K512 × s) × float(n0)`, `ex[1] = (K516 × s) × float(n1)`, `ex[2] = (K512 × s) × float(n2)`.
- For `j = 0, 1, 2`: `extent = |R2[j] × ex[2]| + (|R0[j] × ex[0]| + |R1[j] × ex[1]|)`. If the encoding of `extent`, read as a signed 32-bit integer, is greater than the encoding of `s` read the same way, `extent = s`.
- The local centre in the world: `cw = R2[j] × c[2] + (R0[j] × c[0] + R1[j] × c[1])`.
- `P = pos'[j] + double(cw)`; `lower[j] = outLower(P - double(extent))`, `upper[j] = outUpper(P + double(extent))`.

### 5.2 Convex vertex set

The descriptor at shape 56 gives the vertices: a nonzero displacement `d` locates the array at `shape + 56 + d` (signed); a zero displacement means no array. The count is the signed 32-bit word at shape 60. Vertices are triples of singles `(x, y, z)` with a 12-byte stride.

- Start with `low[j] = init[j]` and `high[j] = -init[j]` (the sign flip of the encoding).
- For each vertex in increasing index order and each `j`: `proj = R2[j] × z + (R0[j] × x + R1[j] × y)`; `low[j] = min(low[j], proj)`, `high[j] = max(high[j], proj)`.
- `lower[j] = outLower(pos'[j] + double(low[j]))`, `upper[j] = outUpper(pos'[j] + double(high[j]))`.
- Grow by the convex radius: `grow = rho × single(shape 16 bits at 108)`; `upper[j] = upper[j] + grow`, `lower[j] = lower[j] - grow`.

A count of zero uses no vertex. A negative count, or a positive count with no array, is declined (`INTERFACE.md`).

### 5.3 Oriented box

The frame vectors `F0` to `F3` are read at shape 128 to 191; `F[r][0..3]` are their four singles.

- The frame in the world, for `r = 0, 1, 2, 3` and `j = 0, 1, 2`: `T[r][j] = R2[j] × F[r][2] + (R0[j] × F[r][0] + R1[j] × F[r][1])`.
- Its translation, single arithmetic, for each `j`: `sum = T[3][j] + L[j]`, `H2 = H[j] + sum`, `L2 = sum - (H2 - H[j])`.
- Half sizes: `hx = F[0][3] + rho`, `hy = F[1][3] + rho`, `hz = F[2][3] + rho`.
- `extent = (Kb[j] + |T[0][j] × hx|) + (|T[1][j] × hy| + |T[2][j] × hz|)`, where `Kb` is `(K80, K84, K80)`.
- `P = double(H2) + double(L2)`; `lower[j] = outLower(P - double(extent))`, `upper[j] = outUpper(P + double(extent))`.

### 5.4 Segment

The two end points are the six singles `(a.x, a.y, a.z, b.x, b.y, b.z)` at `shape + 56 + d`, where `d` is the descriptor's displacement, read even when it is zero (the points are then the descriptor's own bytes and the next sixteen); the count is not used.

- `pa = R2[j] × a.z + (R0[j] × a.x + R1[j] × a.y)` and `pb = (R0[j] × b.x + R1[j] × b.y) + R2[j] × b.z`.
- `ea = H[j] + (pa + L[j])` and `eb = H[j] + (L[j] + pb)` (single sums).
- `lower[j] = min(ea, eb) - rho`, `upper[j] = max(ea, eb) + rho`.

### 5.5 Any other shape kind

Declined (`INTERFACE.md`).

## 6. The grown box

For `j = 0, 1, 2`: `up[j] = margin[j mod 2] + upper[j]` and `down[j] = lower[j] - margin[j mod 2]`.

The body is **still** when all six of `lin` and `ang` are zero (either sign). For a still body skip to section 6.3 with `turn = turnB = +0`.

### 6.1 Reach of the motion

- `linSq = lin[2] × lin[2] + (lin[0] × lin[0] + lin[1] × lin[1])` and `angSq = ang[2] × ang[2] + (ang[0] × ang[0] + ang[1] × ang[1])`.
- `turn = sweepFactor[0] × sqrt(angSq)` and `turnB = sweepFactor[1] × sqrt(angSq)` (`turnB` is used only for the saturation flag).
- If `linSq > 0`:
  - `speed = sqrt(linSq)`; `f = (float(k) × BYTE_SCALE + 0) × s` as in section 2;
  - `reach = double(margin[0] + s)` (a single sum, then widened);
  - `pad[i] = min(sweepFactor[i] × speed, K(96 + 4i)) × f` for `i = 0, 1`;
  - for each `j`: `up[j] = min(up[j] + pad[j mod 2], outUpper(pos[j] + reach))` and `down[j] = max(down[j] - pad[j mod 2], outLower(pos[j] - reach))`, with `pos` the state's position (double sums);
  - `add[i] = pad[i]`.
- Otherwise `add = (K80, K84)`.
- `margin[i] = margin[i] + add[i]` for `i = 0, 1`.

### 6.2 Rotation sweep

`spin[j] = sweepFactor[j mod 2] × ang[j]` for `j = 0, 1, 2`.

- If `collisionFlags & 0x380` equals `0x80`: `spinLen = sqrt(spin[2] × spin[2] + (spin[0] × spin[0] + spin[1] × spin[1]))`; then for each `j`, with `g = K(336 + 4 (j mod 2))`: `centre = g × spin[j]`, `half = g × spinLen`, `up[j] = up[j] + (centre + half)`, `down[j] = down[j] + (centre - half)`.
- Otherwise, if `collisionFlags` bit 17 is set and `linSq > SWEEP_RATIO × (speedLimit[0] × speedLimit[0])`, the game runs a continuous sweep the kernel does not do: decline.
- Otherwise, for each `j`: `up[j] = max(up[j], spin[j] + up[j])` and `down[j] = min(down[j], down[j] + spin[j])`.

### 6.3 Quantised margins

`marginA = clamp16(trunc((turn + margin[0]) × timeScale))` and `marginB = clamp16(trunc(margin[0] × timeScale))`, where `clamp16` clamps a signed 32-bit value to 0 to 65535. Write them as 16-bit values at body 148 and 150. For a still body `turn` is positive zero and `margin` is as section 4 left it.

**Saturation.** The game converts four values together, two of which only set a flag: `valueA = (turn + margin[0]) × timeScale`, `valueB = margin[0] × timeScale`, `valueA2 = (turnB + margin[1]) × timeScaleB` and `valueB2 = margin[1] × timeScaleB` (each sum and product rounded to single, the sum first; `margin` as section 6.1 left it, or section 4 for a still body). The call **saturates** when `trunc` of any of the four is below 0 or above 65535. A call that saturates sets the Arm's cumulative saturation flag (QC, bit 27 of the float status), which Longshot's lift keeps: the kernel reports it (`INTERFACE.md`, "Float status"). The two extra values and their inputs (`timeScaleB`, and `sweepFactor[1]` for a body that is not still) belong to the domain of section 0.1 like every other value. The flag is decided here, so a call that ends in section 7 reports it too.

## 7. Slack

The stored box is `stored.upper = (body 96, 100, 104)` and `stored.lower = (body 112, 116, 108)`, as at entry. The given box is `given.lower` and `given.upper`, components 0 to 2.

If the body is not still and `slack > 0`:

- `limit = (speedLimit[0] × slack, speedLimit[1] × slack, speedLimit[0] × slack)` and `other = (|e[4]|, |e[5]|, |e[3]|)`.
- The motion is slow when, for every `j`, `limit[j] > other[j]` and `limit[j] > |ang[j]|`.
- If it is slow:
  - when, for every `j`, `stored.upper[j] >= up[j]` and `down[j] >= stored.lower[j]`, and also `given.upper[j] >= up[j]` and `down[j] >= given.lower[j]`, the call ends here: nothing further is written;
  - otherwise `up[j] = up[j] + slack` and `down[j] = down[j] - slack` for each `j`.

## 8. Streams

From here on the call needs the context; a null context is declined (`INTERFACE.md`).

**Appending** a record of `n` bytes to a block: the block's first 32 bits are its header `h`. Let `used = h & 0xffff`. If `used >= 4048`, the game would fetch a new block: decline. Otherwise write the record at `block + 32 + used` and the new header `h + 0x10000 + 16` (modulo `2^32`) at the block.

1. The shape box is **held** when, for every `j`, `stored.upper[j] >= upper[j]` and `lower[j] >= stored.lower[j]` (the box of section 5, before growing). If it is not held, append to the first stream's block (context 1568) a 12-byte record: the 32-bit words `0x03000010` and `0x00000004`, then the body identifier (body 88).
2. The grown box **meets** the given box when, for every `j`, `given.upper[j] >= down[j]` and `up[j] >= given.lower[j]`. If it does not, read the second stream's index, the signed byte at holder 677. When the index is not minus one and the entries address is not null, the second stream's block is the 64-bit word at the writer address, which is the 64-bit word at `entries + 80 × index + 32` (signed index). Append to it a 16-byte record: the 32-bit words `0x04000010` and `0x0000000d`, then the body's 64 bits at 176. When both streams use the same block, the second append sees the header the first one wrote.

## 9. Storing the box

If the body is still and, for every `j`, `stored.upper[j] == up[j]` and `stored.lower[j] == down[j]`, nothing further is written.

Otherwise set bit 4 of the body flags (16 bits at 92, other bits kept) and store `up[0]`, `up[1]`, `up[2]` at body 96, 100, 104, `down[2]` at 108, and `down[0]`, `down[1]` at 112 and 116.

## 10. Order of effects

The body fields read after section 3 see its writes only through the transform (sections 4 to 9 use the new rows, `H[0..2]` and `L`). All other fields are read as they were at entry: in particular the stored box and the flags are written only in section 9. The writes happen in section order: sections 2 and 3, then 6.3, then the stream records and headers, then section 9. A call whose guest objects overlap in a way that would make this order visible is declined (`INTERFACE.md`, "Memory").
