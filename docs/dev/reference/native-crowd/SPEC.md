# Crowd collision avoidance: behavioural spec of three kernels

Three routines of the game's Havok AI collision avoidance (the townspeople steering round obstacles and each other),
to be answered on the host with the game's exact bits. This file says what each computes, precisely enough for
identical float bits and flags; `INTERFACE.md` gives the C interface (function names, structs, which argument and which
state slot carries what); `BRIEF.md` is the instruction the kernels in host/crowd_kernels.c were written from. A
candidate is checked by the offline harness (the game's own routine run in Unicorn from your own dump) and by
tests/test_oot_crowd.py; HOS_NATIVE_CROWD=check compares in the game.

## 0. Conventions used throughout

**Arithmetic.** Every float is IEEE binary32, round to nearest even. Every operation is one lane-wise IEEE operation
(add, subtract, multiply, divide, square root) with its own rounding: no fused multiply-add, no reassociation, no
reciprocal estimates. Grouping is exactly as written: `(a + b) + c` is two additions in that order. Operand order of a
commutative operation does not change the result here (NaNs never reach an answer, see 0.4).

**Vectors.** Values are 4-lane vectors `(l0, l1, l2, l3)`. Every operation is done on all four lanes, including lanes
whose results are thrown away, because their exception flags count (0.3). Notation:
- `[a, b, c, d]` a vector; `P(a, b)` = `[a, b, 0, 0]` (a *pair*); `P4(p)` = `[p.l0, p.l1, p.l0, p.l1]` (a pair
  broadcast to four lanes); `S(v, k)` = `[v.lk, v.lk, v.lk, v.lk]`; `SP(v, k)` = `P(v.lk, v.lk)`.
- `lo(v)` = `[v.l0, v.l1, 0, 0]`. A *pair operation* `op2(a, b)` means `op(lo(a), lo(b))` on four lanes (lanes 2, 3
  compute `0 op 0`). A *pair division* `div2(a, b)` is `lo(a) / [b.l0, b.l1, 1, 1]`, then lanes 2 and 3 set to 0.
  `sqrt2(a)` = `sqrt(lo(a))`.
- `dot3(a, b)`: `p = a * b` on all four lanes (lane 3 too); result `P(s, s')` with `s = (p.l0 + p.l1) + p.l2` and
  `s' = (p.l1 + p.l0) + p.l2` (the same value).
- `inplane(v, n)` = `v - n * P4(dot3(n, v))` (four lanes).
- `cross(a, b)`: `c = a * [b.l1, b.l2, b.l0, b.l1] - [a.l1, a.l2, a.l0, a.l1] * b` (both products on four lanes);
  result `[c.l1, c.l2, c.l0, 0]`.
- `-v` flips the sign bit (no flags). `|v|` clears it. `m ? a : b` selects per lane by an all-ones / all-zeros mask.
  `m ? a : +0` is a bitwise AND (gives `+0` bits). `-0` below means the bit pattern `0x80000000`.
- `exp0(v)`: per lane, the exponent field is zero (value is zero or subnormal), tested on the bits (no flags).
- `zs(v)`: `exp0` of lane 0 only (a scalar test).

**Compares.**
- `a < b`, `a <= b` on vectors: ordered and *signalling*: any NaN operand (quiet or signalling) raises Invalid and
  gives false. (The x86 predicates are LT_OS / LE_OS; a compiler may turn `_mm_cmplt_ps` into a quiet compare under
  AVX: do not rely on intrinsics for these.)
- `a == 0` on vectors: quiet equality (raises Invalid only for a signalling NaN).
- `order(s, t)` on scalars (lane 0): returns less / equal / greater. A NaN or a subnormal operand: decline (reason
  `CROWD_FCMP`). `+0 == -0`. The condition flags it leaves (when a routine reports them): less = N, equal = Z C, greater = C.

**Decoded candidates.** The 128 candidate velocities are 32 groups of four, each candidate a pair `(u, w)` in the plane's
two axes. Group `g`'s 8 quantized bytes: bytes 0-3 are the four lanes' `u`, bytes 4-7 the four lanes' `w`, unsigned.
Decoding: `cu = OFFSET + STEP4 * float(byte_u)`, `cw = OFFSET + STEP4 * float(byte_w)` (the multiply first, then the
add; byte to float is exact). `OFFSET` is a 4-lane row and `STEP4 = P4(step pair)` (so lanes 1 and 3 use the pair's
second word). Group 0 comes already decoded in the candidate block; the bytes of group `g + 1` are at
`bytes_base + 8 + 8 g`. Every loop below decodes the next group at the end of each of its 32 iterations, the last one
included (it reads bytes `bytes_base + 8 + 248 .. + 255` and its results only count for flags).

**Constants.** The solver's constant table (read from guest memory, never hard-coded: the harness changes it): its
address is the 64-bit word in the cell `CROWD_CONSTANTS_CELL`. Rows used, by offset into the table: `+0x40` OFFSET
(16 bytes, normally `-1` in each lane), `+0x60` ONES (16 bytes, normally `1.0`), `+0x1e0` STEP pair (8 bytes,
normally `1/127`), `+0x250` NEVER (16 bytes, "no contact", normally about `3.4e38`), `+0x2a0` PENALTY pair (8 bytes).
The neighbour routine's overlapping way reads the OFFSET and STEP rows at two fixed addresses instead
(`CROWD_CONST_OFFSET_ROW`, `CROWD_CONST_STEP_ROW`), not through the cell.

### 0.3 Flags (the float status to report)

Report the sticky exceptions raised by every operation the routine performs on the path taken: Invalid (Arm IOC,
bit 0), Divide-by-zero (DZC, bit 1), Overflow (OFC, bit 2), Underflow (UFC, bit 3, choose loop only), Inexact (IXC,
bit 4). These are ORed into the guest FPSR by the hook. On x86 with MXCSR `0x1f80` the IEEE flags IE, ZE, OE, UE, PE
are exactly Arm's for every operation used here when no operand is subnormal and no result is tiny (0.4 makes sure).
Divisions by zero and `inf * 0` happen on purpose in ordinary calls (masked lanes): they must be done and their flags
reported. The order of operations does not matter for the flags (they are sticky), only which operations are done.

### 0.4 What a kernel must decline (return "not done", write nothing; the lifted routine then runs)

These are rules, not suggestions: each covers a real difference between Arm and x86 that the harness has hit.
- **Capsule and neighbour kernels ("no tiny value" rule):** any product or quotient (any lane, thrown-away lanes too)
  whose magnitude is nonzero and below `2^-100` (bits of `|r|` below `0x0d800000`): decline (`flags`). Under flush to
  zero (FPCR.FZ = 1, the `fz` argument) also decline when any float the routine reads (listed per routine) is nonzero
  and below `2^-100`. Then every sum is zero or `>= 2^-123`, nothing is subnormal anywhere, and FZ, tininess and
  Arm's input-denormal flag cannot matter. Also decline when the x86 Denormal or Underflow flag was raised.
- **NaN or subnormal stored:** Arm's default NaN is `0x7fc00000`, x86's `0xffc00000`. A NaN only reaches memory
  through a store, so decline (`out`) when any stored lane is a NaN or a nonzero subnormal.
- **Arm's maximum** (`armmax`): per lane the larger value; of two zeros `+0` unless both are `-0`. A NaN operand in
  any lane: decline (`flags`). (x86 MAXPS differs on zeros and NaNs.)
- **Choose loop:** see 3.5 (its rules differ: it keeps subnormal results).
- **Memory:** read a guest range only on the path where the routine reads it (the order of first reads is given per
  routine), and only once it is known to be mapped (`range()` returns NULL: decline `range`). A read range that
  overlaps the stack bytes the routine itself writes before reading (capsule `[SP - 0x90, SP)`, neighbour
  `[SP - 0x10, SP)`): decline `alias`. Tables that the routine reads while it stores (named per routine) may not
  overlap: decline `alias`.
- No SSE2: decline `no_sse`. A zero-length capsule: decline `point`.

The gate before a kernel is called is the hook's (FPCR at its default, or FZ alone; FPSR.IXC already set).

---

## 1. Capsule obstacle: time to impact (`crowd_capsule_820e2520`)

**Purpose.** For one capsule obstacle (a segment between two ends with a radius), in the plane's 2-D coordinates: for
each of the 128 candidate velocities, the time until the character would touch the capsule, kept as the minimum in
the score table; if the character is already inside, a push-out vector added to an accumulator and every candidate
that moves further in gets the STEP value.

**Inputs** (argument `k` = `x[k]` of the interface; all are guest addresses):
- arg0: the character's position (4 floats). arg1, arg2: the capsule's two ends E1, E2 (4 floats each).
- arg3: the radius pair `R = P(r0, r1)` (8 bytes). arg4: the push pair `K = P(k0, k1)` (8 bytes).
- arg5: the candidate block (0x60 bytes): `+0x00` 64-bit address `bytes_base`; `+0x10` axis U (4 floats); `+0x20`
  axis W (4 floats); `+0x30` group 0's `cu` (4 floats); `+0x40` group 0's `cw` (4 floats); `+0x50` time pair
  `T = P(t0, t1)`.
- arg6: a cell holding the score table's address (32 groups x 16 bytes, one float per candidate).
- The 8-byte word at SP (the stack argument): the accumulator's address (16 bytes, 4 floats).

**Outputs.** Return value the return value (0 or 1), the condition flags left behind (`nzcv`), the score table (512 bytes) and/or
the accumulator (16 bytes) when written, the flags (0.3). Store order: accumulator first, then the table.

**Order of reads** (each range asked for when first needed, in this order): the block; then E1, E2, the radius pair,
the SP word; then the position, the constants cell, ONES, the score table cell; on a loop path the score table (512),
the bytes (`bytes_base + 8`, 256), OFFSET, STEP (table and bytes may not overlap); on the two inside paths also the
push pair and the accumulator (which may not overlap the score table or the bytes). Under FZ the "tiny read" check
covers: E1, E2 (4 each), R (2), the block's 18 floats from `+0x10`, the position, ONES, OFFSET, STEP, the table's 128
floats, K, the accumulator.

**Computation.**
1. `order(t0, 0)`. Equal: return 0, flags Z C, nothing written, no float flags (path "time zero").
2. `seg = E2 - E1` (4 lanes). `su = dot3(U, seg)`, `sw = dot3(W, seg)`. `len2 = su*su + sw*sw` (pair ops).
   `order(len2.l0, 0)`: equal: decline `point`.
3. `rel = pos - E1` (4 lanes). `ru = dot3(U, rel)`, `rw = dot3(rel, W)`.
   `inv_len = zs(len2) ? 0 : div2(ONES, sqrt2(len2))`. `du = su*inv_len`, `dw = sw*inv_len`. `R2 = R*R`.
   `side = rw*du - ru*dw` (all pair ops).
4. `outside = NOT (|side| < R)` (signalling compare on four lanes), decided by lane 0.

**Outside the slab** (`outside`):
5. `order(side.l0, 0)`: less: return 0, flags N, nothing written (path "behind").
6. `inv_t = div2(ONES, T)`; `su4 = P4(su)`, `sw4 = P4(sw)`. `order(r0, 1e-4)` (1e-4 = bits `0x38d1b717`).
7. **Round capsule** (`r0 >= 1e-4`): `eu = P4(ru + R*dw)`, `ew = P4(rw - R*du)` (pair ops),
   `ru4 = P4(ru)`, `rw4 = P4(rw)`, `R2_4 = P4(R2)`, `it4 = P4(inv_t)`. For each group `g` (`cu`, `cw` its candidates,
   `old` its 4 table floats):
   - `c1 = su4*cw - sw4*cu`; `c2 = eu*cw - ew*cu`; `al = sw4*cw + su4*cu`
   - `at = c2 * (exp0(c1) ? +0 : ONES / c1)` (the division is done in every lane)
   - `pb = ONES AND ((c1 == 0) AND (al < 0))` (ONES where the mask is set, else `+0`)
   - `cl = (at < ONES) ? at : ONES`; `s = armmax(pb, cl)`
   - `qu = ru4 - su4*s`; `qw = rw4 - sw4*s`
   - `spd2 = cw*cw + cu*cu`; `b = cu*qu + cw*qw`; `c = qw*qw + (qu*qu - R2_4)`
   - `disc = b*b - spd2*c`; `iv = exp0(spd2) ? +0 : ONES / spd2`; `real = 0 < disc`
   - `root = (-b) - sqrt(real ? disc : +0)`; `t = it4 * (iv * root)`
   - `sooner = (b < 0) AND real AND (t < old)`; decode the next group; table[g] = `sooner ? t : old`.
   Return 0, flags Z C.
8. **Thin capsule** (`r0 < 1e-4`): `ru4 = P4(ru)`, `rw4 = P4(rw)`, `reach = P4((ru*sw - rw*su) * inv_t)` (pair
   ops). For each group:
   - `c1 = su4*cw - sw4*cu`; `c2 = ru4*cw - rw4*cu`; `ic = exp0(c1) ? +0 : ONES / c1` (division in every lane)
   - `s = c2 * ic`; `t = reach * ic`
   - `sooner = (s < ONES) AND (0 < s) AND (0 < t) AND (t < old)`; table[g] = `sooner ? t : old`; decode next.
   Return 0, flags Z C.

**Inside the slab** (not `outside`):
9. `len = div2(ONES, inv_len)` (a division by zero when `inv_len` is 0: DZC counts). `al = ru*du + rw*dw`.
   `bs = lo(al < 0)`; `pe = lo(len < al)`; `be = len - al`; `bey = lo(pe ? be : (bs ? al : +0))`.
   `dsq = side*side + bey*bey` (pair ops). `outside_ends = NOT (dsq < R2)`, decided by lane 0.
10. **Inside the capsule beside the segment** (not `outside_ends`): read the push pair K and the accumulator.
    `du4 = P4(du)`, `dw4 = P4(dw)`; `push = P4((R - side) * K)` (pair ops); `n = W*du4 - U*dw4`;
    accumulator = `acc + n*push` (4 lanes; stored). For each group: `cl = du4*cw - dw4*cu`; decode next;
    table[g] = `(cl <= 0) ? STEP4 : old`. Return 1, flags Z C.
11. Otherwise `order(side.l0, 0)`: less: return 0, flags N, nothing written ("behind").
12. **Beyond an end.** `T4 = P4(T)`. `E = P4(bs) ? E1 : E2` (per lane), then its lane 3 replaced by `r0`:
    `E = [E.l0, E.l1, E.l2, r0]`. `te = pos - E` (4 lanes). `re2 = SP(P(E.l2, r0) * P(E.l2, r0), 1)` (the product
    `E.l2 * E.l2` is done too and counts for flags and the tiny rule). `eu = dot3(U, te)`, `ew = dot3(W, te)`,
    `dist2 = dot3(te, te)`. `zu = P4(dot3(U, [0,0,0,0]))`, `zw = P4(dot3(W, [0,0,0,0]))` (products with zero are done:
    `inf * 0` raises Invalid; the results are signed zeros or NaN). `c = dist2 - re2`. `order(c.l0, 0)`.
    `vu = cu*T4 - zu`, `vw = cw*T4 - zw` (group 0).
13. **Outside the end's sphere** (`c >= 0`): `eu4 = P4(eu)`, `ew4 = P4(ew)`, `c4 = P4(c)`. For each group:
    - `a = vu*vu + vw*vw`; `b = eu4*vu + ew4*vw`; `disc = b*b - c4*a`; `real = 0 < disc`
    - `t = ((-b) - sqrt(real ? disc : +0)) / a`
    - decode next; `vu = T4*cu - zu`, `vw = T4*cw - zw`
    - `sooner = (b < 0) AND real AND (t < old)`; table[g] = `sooner ? t : old`.
    Return 0, flags Z C.
14. **Inside the end's sphere** (`c < 0`): read K and the accumulator.
    `away = zs(dist2) ? te * [0,0,0,0] : te / P4(sqrt2(dist2))` (4 lanes); `eu4`, `ew4` as above;
    `push = P4(sqrt2(lo(-c)) * K)` (pair ops); accumulator = `acc + away*push` (stored). For each group:
    `cl = eu4*vu + ew4*vw`; decode next; `vu = T4*cu - zu`, `vw = T4*cw - zw`; table[g] = `(cl <= 0) ? STEP4 : old`.
    Return 1, flags Z C.

**After any path that did arithmetic:** apply 0.4 (tiny products / quotients, DE or UE seen, armmax NaN, stored NaN or
subnormal) before answering.

---

## 2. One neighbour agent: time to collision and penalty (`crowd_agent_820e1d60`)

**Purpose.** For the character and one neighbouring character: each candidate's time to collision (minimum kept in the
score table) and a penalty per candidate (added into the penalty table); if the two already overlap, a push-out added
to the accumulator and the score table set to STEP where a candidate closes in.

**Inputs.**
- arg0: the character (A), arg1: the neighbour (B). Fields used (offsets from the character's address): `+0x30`
  position (4 floats), `+0x40` velocity (4 floats), `+0x50` a second velocity word, the "drift" (4 floats), `+0xa0`
  radius (float), `+0xd8` weight (float; read on B only), `+0xdc` priority (signed 32-bit).
- arg2: the plane's normal N (4 floats). arg3: the candidate block (layout as the capsule's, 0x58 bytes used).
- arg4: a pair `G` (8 bytes). arg5: the push pair `K` (8 bytes). arg6: cell holding the score table's address.
  arg7: cell holding the penalty table's address (512 bytes). The 8-byte word at SP: the accumulator's address.

**Outputs.** the return value (0 or 1), flags Z C on every way out, the penalty table, the score table, the accumulator as
written (store order: accumulator, penalty table, score table), the float flags (0.3). Also: on every way out except
the two "nothing to avoid" ones, the upper 64 bits of vector registers 8 and 9 become zero (`clear_v89`: the routine
saves and restores them as 64-bit values).

**Order of reads.** B's weight; then A `+0x30..+0xe0`, B `+0x30..+0xe0`, N; the constants cell and ONES (at once when
A's priority is lower, else after the share test of step 3); the block (0x58) and the score table cell; G only when
used (step 5); then per path as listed. Under FZ the tiny-read check covers: A's and B's position, velocity, drift
(12 floats each), both radii, B's weight, N, ONES, the block's 18 floats from `+0x10`, G, the score table (128), and per
path OFFSET, STEP, NEVER, PENALTY, the penalty table (128), K, the accumulator.

**Computation.**
1. `wt = [weight, 0, 0, 0]`. `order(weight, 0)`: equal: return 0, flags Z C, no float flags, `clear_v89` off.
2. `va = inplane(A.vel, N)`; `drift = A.drift - B.drift`; `vb = inplane(B.vel - drift, N)` (four lanes each).
3. **Share.** If `A.priority < B.priority` (signed): `ishare = [0,0,0,0]`, `share = lo(ONES)`.
   Else: `sa = dot3(va, va)`, `sb = dot3(vb, vb)`; `faster = (sb < sa)` lane 0 (signalling compare on four lanes);
   `ma = sqrt2(sa)`; `share = (faster ? ma : P(1, 1)) * SP(wt, 0)` (pair op). `order(share.l0, 0)`: equal: return
   0, flags Z C, the flags raised so far, `clear_v89` off. Then `mb = sqrt2(sb)`;
   `other = (ONES - SP(wt, 0)) * (faster ? mb : P(1, 1))`; `share = div2(other + share, share)`;
   `ishare = div2(ONES, share)` (pair ops).
4. `T` = block `+0x50` pair. `off = inplane(A.pos - B.pos, N)`; `dist2 = dot3(off, off)`;
   `Rs = A.radius + B.radius` (scalar); `rv = va - vb`; `gap = dist2 - SP([Rs*Rs, 0, 0, 0], 0)` (pair; the square is
   one multiply on four lanes of `[Rs, 0, 0, 0]`). `it = zs(T) ? 0 : div2(ONES, T)`. `rs2 = dot3(rv, rv)`;
   `share4 = P4(share)`; `odr = dot3(off, rv)`; `scaled = va * share4`.
5. `closing = zs(odr) ? 0 : div2(rs2 * G, odr)` (G read only here). `rest = va - scaled`.
   `rdir = zs(rs2) ? rv * [0,0,0,0] : rv / P4(sqrt2(rs2))`. `T4 = P4(T)`. `avoid = rest - vb`. U, W, group 0's
   `cu`, `cw` from the block. `order(gap.l0, 0)`: greater: **apart**; less or equal: **overlapping**.

**Apart** (returns 0). Reads: the score table and the bytes (no overlap), OFFSET, STEP, NEVER, PENALTY (via the
constants cell), the penalty table's cell and the table (no overlap with the score table or the bytes).
6. `k = ishare * it`; `aw = dot3(W, avoid)`; `ou = dot3(off, U)`; `au = dot3(U, avoid)`; `ow = dot3(off, W)`;
   `nis = lo(-ishare)`; `gap4 = P4(gap)`; `reach = share * T`; `bu = P4(k*au)`; `bw = P4(k*aw)`;
   `rc = cross(N, rdir)`; `reach2 = P4(reach*reach)`; `lu = P4(reach*ou)`; `lw = P4(reach*ow)`;
   `extent = |dot3(off, rc)|`; `ratio = div2(closing, lo(armmax(lo(extent), SP([Rs,0,0,0], 0))))`;
   `sd = cross(off, N)`; `pv = ratio * SP([Rs,0,0,0], 0)`; `hd = dot3(sd, rv)`; `nonneg = lo(0 <= lo(pv))`;
   `pv4 = P4(pv)`; `sd = sd XOR (P4(lo(hd < 0)) AND sign bit)` (flips the sign of all four lanes, lane 3's `0`
   included, where the heading is negative); `as = dot3(avoid, sd)`; `st = T4 * sd`;
   `limit = P4(lo(nonneg ? PENALTY : as * nis))` (the multiply is always done); `sw = P4(dot3(W, st))`,
   `su = P4(dot3(U, st))`.
7. For each group (`oldp` its 4 penalty floats, `old` its 4 score floats):
   - `qu = bu + cu`; `qw = bw + cw`; `tw = su*cu + sw*cw`
   - `a = reach2 * (qu*qu + qw*qw)`; `b = lu*qu + lw*qw`
   - penalty[g] = `((tw < limit) ? pv4 : -0) + oldp` (stored)
   - `disc = b*b - gap4*a`; `real = 0 <= disc`; `ia = ONES / a` (four lanes)
   - `root = (-b) - sqrt(real ? disc : +0)`; `t = root * (exp0(a) ? NEVER : ia)`
   - `sooner = (0 < root) AND real AND (t < old)`; decode next; table[g] = `sooner ? t : old`.

**Overlapping** (returns 1). Reads: the score table and the bytes (no overlap), K, the SP word, OFFSET and STEP by
their fixed addresses, the accumulator (no overlap with the score table or the bytes).
8. `tu = cu*T4`, `tw = cw*T4`; `wx = tu*S(U,0) + tw*S(W,0)`, `wy = tu*S(U,1) + tw*S(W,1)`, `wz = tu*S(U,2) + tw*S(W,2)`.
   `away = zs(dist2) ? off * [0,0,0,0] : off / P4(sqrt2(dist2))`; `depth = sqrt2(lo(-gap))`;
   `push = P4(div2(depth, share) * K)`; accumulator = `acc + away*push` (stored).
9. For each group: `al = ((S(avoid,0) + share4*wx) * S(away,0) + (S(avoid,1) + share4*wy) * S(away,1))
   + (S(avoid,2) + share4*wz) * S(away,2)`; decode next as `tu = T4 * (OFFSET + STEP4*byte_u)`,
   `tw = T4 * (OFFSET + STEP4*byte_w)` and `wx, wy, wz` as in step 8; table[g] = `(al <= 0) ? STEP4 : old`.

Then 0.4 (tiny, DE / UE, armmax NaN, any stored lane of the three outputs NaN or subnormal).

---

## 3. Choosing the best candidate: the scoring loop (`crowd_choose_820e3140`)

**Purpose.** Score the 128 candidates and keep, per lane, the best score and the index word of the group it came
from. The kernel replaces the routine's loop only: it is entered with the routine's live state at the loop's head on
the loop's first entry and must return the state the loop leaves at its exit (every slot the loop writes), so that the
routine's code after the loop continues unchanged.

### 3.1 Inputs (slot numbers: INTERFACE.md)
Integer state: groups done (must be 0, else decline `state`), the time-to-impact table address (TIMES, 32 x 16 bytes),
the penalty table address (PEN, 32 x 16 bytes), the routine's frame address F, the monitor cell address.
Memory through F: `F - 0xb0` the 64-bit `bytes_base`; `F - 0x38` the desired-u pair; `F - 0xb8` the desired-w pair;
`F - 0x60` the scale pair. Vector state (4 floats each unless said): THRESHOLD, AXIS_U, AXIS_W, W_FAR, W_NEAR, INDEX
(4 x u32), INDEX_STEP (4 x u32), CAND_U, CAND_W (group 0, decoded), REACH, BIAS, SHAPE, K_U, K_W, STEP (4 lanes),
OFFSET, BEST, BEST_INDEX (4 x u32), SIDE_U, SIDE_W, GAIN, LANE_MASK (bits), ZERO (must be all zero, else decline
`state`).

### 3.2 Preconditions, in this order
1. Groups done != 0: decline `state`.
2. Ranges: the four frame words and the monitor cell (8 bytes each), then `bytes_base + 8` (256), TIMES (512),
   PEN (512); any unmapped: decline `range`.
3. `monitor` = the word in the monitor cell; 0: decline `monitor`. `stream` = the word at `monitor + 0x3e8` (range
   check). If `stream != 0`: the word at `stream + 0x30` is an address `q`; the byte at `q + 8` nonzero: decline
   `monitor`. (Under monitoring the routine records and calls out; that stays lifted.)
4. ZERO slot not all zero: decline `state`.
5. No float read may be a NaN: the 4 lanes of THRESHOLD, AXIS_U, AXIS_W, W_FAR, CAND_W, CAND_U, REACH, BIAS, SHAPE,
   K_W, STEP, BEST, SIDE_U, W_NEAR, GAIN, SIDE_W, K_U, OFFSET; the three frame pairs; TIMES and PEN whole. Under FZ
   none may be subnormal either. Else decline `flags`.

### 3.3 The loop (groups `g = 0..31`)
With `DU = P4(desired-u pair)`, `DW = P4(desired-w pair)`, `SC = P4(scale pair)`, `pen = PEN[g]`, `raw` = the 8 bytes
at `bytes_base + 8 + 8g` (low 64 bits, upper zero), `cu`, `cw` the current group's candidates:
- `time = armmax(TIMES[g], STEP)` (the time floored at one step)
- `ak = (K_W*cw + K_U*cu) * GAIN`; `ad = GAIN * (cu*DU + cw*DW) - BIAS`
- `second = ak < ad` (signalling); `approach = (second ? ad : ak) AND LANE_MASK` (bitwise)
- `spread = SC * (SHAPE * (cu*cu + (cw*cw) * (second ? W_FAR : W_NEAR)))`
- `lateral = SC * (AXIS_W*cw + (AXIS_U*cu + (approach - spread)))`
- `side = SIDE_W*cw + SIDE_U*cu`; `facing = time * (side * SC)`
- `urgency = (facing < THRESHOLD) ? +0 : REACH / time` (the division in every lane)
- `score = (pen + lateral) - urgency`
- next group: `cw = OFFSET + STEP*float(byte_w)`; `scaled_u = STEP*float(byte_u)`; `cu = OFFSET + scaled_u`
  (bytes from `raw`, as in 0)
- `better = BEST < score` (signalling; strictly greater replaces, so among equal scores the earliest group stays);
  `BEST_INDEX = better ? INDEX : BEST_INDEX`; `BEST = better ? score : BEST`; `INDEX = INDEX + INDEX_STEP`
  (32-bit integer lanes, wrapping).

### 3.4 Outputs (the state at the loop's exit)
All vector slots as given, except: BETTER = the last `better` mask; SCALED_U, SCORE, URGENCY = the last group's
values; INDEX; RAW_BYTES = the last `raw`; CAND_U, CAND_W = the last decode (the group after the last); PENALTY = the
last `pen`; SCALE = the last `SC`; DESIRE_U = the last `DU`; BEST; BEST_INDEX. In SCALED_U, SCORE, URGENCY, CAND_U,
CAND_W every lane whose bits are `0xffc00000` becomes `0x7fc00000` (Arm's default NaN; with no NaN read, every NaN
there is one the loop made). Integer state: the monitor value, a scratch word (`bytes_base + 248` when `stream == 0`,
else `0`), the stream value, TIMES + 512, PEN + 512, groups done = 32. Condition flags at the exit: Z and C set, N and V
clear (the hook sets them). Float flags: 3.5.

### 3.5 Float rules of this loop
Quotients by "no obstacle" times near `3.4e38` are subnormal in ordinary calls, so the "no tiny value" rule is NOT
used here. Instead:
- FZ = 0: compute with MXCSR `0x1f80`; subnormal results are kept; report Underflow as UFC; ignore Denormal.
- FZ = 1: compute with flush-to-zero and denormals-are-zero (MXCSR `0x9f80`); report Underflow as UFC.
- Either way: if any product or quotient (any lane) is exactly `+-2^-126` (bits of `|r|` = `0x00800000`), decline
  `flags` (Arm detects tininess before rounding, x86 after; only a product or quotient can round up to that value).
- `armmax` with a NaN operand: decline `flags`.
