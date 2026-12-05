# The audio engine's reverb: what it computes

One call processes `count` consecutive samples (`count >= 1`) of an audio buffer of two, four or six channels through
one reverb effect, in place: it reads the samples, runs them through the reverb, writes the results back over them, and
carries the reverb's state (delay lines, filters, places) from sample to sample and from call to call. Everything here
must come out bit for bit as specified: every output sample, every byte of state, and the float status (section 7).

The field names are those of `reverb_kernel.h` (`ReverbEffect`, `ReverbConstants`).

## 0. Notation and arithmetic

- All float arithmetic uses IEEE 754 binary32, round to nearest, ties to even. The call selects
  gradual underflow (`fz = 0`) or flush-to-zero (`fz = 1`). The mode applies to every scalar and every vector lane.
- With gradual underflow, arithmetic consumes and produces subnormal numbers normally.
  With flush-to-zero, replace each subnormal **arithmetic operand** with zero of its sign. Compute the exact
  operation on those operands. If its nonzero magnitude is below `2^-126`, the result is zero of its sign,
  even when nearest-even rounding would have reached the smallest normal. Otherwise round once normally.
  An exact zero follows IEEE signed-zero rules. Exact cancellation gives +0, two like-signed zeros added
  keep their sign, and a product zero has the exclusive-or of its operands' signs.
- Copies, lane permutations, loads and stores preserve bits. Unary negation flips just the sign. A tiny
  coefficient or history word keeps its stored representation until the routine actually overwrites it.
  Flushing an operand never writes zero back to its source. In a fused sum or difference the product
  has no separate rounding or flush. Apply the operand rule to both factors and the addend, then the result
  rule to the complete expression.
- `a ⊕ b`, `a ⊖ b`, `a ⊗ b`: one IEEE addition, subtraction, multiplication, each rounded once. Addition and
  multiplication are commutative here (no NaN ever reaches a result that is kept: section 8), so the order of the two
  operands does not matter; the GROUPING of several does, and is always given by the brackets.
- `fma(a, b, c)` = `a * b + c` computed exactly and rounded ONCE (a fused multiply-add). `fms(c, a, b)` = `c - a * b`,
  likewise rounded once. These are not interchangeable with a multiplication followed by an addition.
- On four-component vectors (`[4]` arrays, component 0 first) every operation is component by component:
  `(a ⊗ b)[k] = a[k] ⊗ b[k]`, `(a ⊗ s)[k] = a[k] ⊗ s` for a single value `s`, `fma(A, s, c)[k] = fma(A[k], s, c[k])`.
- `float(n)`: the s32 integer `n` converted to binary32, rounded to nearest (exact when `|n| <= 2^24`).
- `trunc(v)`: the binary32 value `v` converted to s32, rounding toward zero. Defined only when the result fits in s32;
  otherwise decline (section 8). Under FZ this conversion consumes a subnormal as signed zero.
- Integer arithmetic on the 32-bit fields (places, delays) is two's complement and wraps modulo 2^32; comparisons of
  them are signed. `>>` on them is an arithmetic (sign-copying) shift.
- `x mod n` (for the delay-line indices) is the mathematical remainder in `[0, n)`.

## 1. The call

Inputs: the effect object `e`, the channel count (2, 4 or 6), `count`, and the sample buffers (section 2). The caller
calls the kernel only when `e.on` is not 0, the channel count is 2, 4 or 6 and `count >= 1`. (For any other value of
`on`, of the channel count or of `count` the routine writes nothing and changes no status: the caller answers those
itself.)

**The parameters are constant for the whole call.** Every field of `e` that is not marked "state" in the header, the
constants, and the delay lines' addresses and lengths are the same at every sample of a call; they may be read once at
the start of the call. (Another thread may change a parameter between calls; a change during a call need not be seen
before the next call.)

**Memory does not overlap.** The object, the sample buffers in use and the delay lines in use are separate blocks of
memory: no line overlaps another line, a sample buffer or the object.

The samples are processed in order `n = 0, 1, ..., count - 1`. All reads of sample `n` (its input samples, the delay
line cells it reads, the state fields) happen before any write of sample `n`; the writes of sample `n` are seen by
sample `n + 1`. The only memory written is listed in section 9.

## 2. The channels

`FL`, `FR`, `C`, `LFE`, `RL`, `RR` denote sample `n` of the buffers `io[REVERB_FRONT_LEFT]` ... `io[REVERB_REAR_RIGHT]`
(s32 each; sample `n` is at `io[k] + n`).

- **Six channels**: all six buffers are written. The LFE input is ignored.
- **Four channels**: `FL`, `FR`, `RL`, `RR` are read and written; `C` and `LFE` do not exist.
- **Two channels**: `FL`, `FR` are read and written. Wherever the steps below read `RL` or `RR`, the value is 0 (at
  every sample). Wherever they write `RL` or `RR`, the value is discarded, but the conversion that produces it still
  happens (and must be in range, section 8).

## 3. One sample: the way in

### 3.1 Mute

If `e.mute == 1` (exactly 1): the sample's channels are all set to 0 (six channels: all six; four: `FL FR RL RR`; two:
`FL FR`), and nothing else happens for this sample: no state changes, no float operation.

Otherwise the steps 3.2 to 6 run.

### 3.2 The centre into the fronts (six channels only)

`c = trunc(e.centre_gain ⊗ float(C))`; then `FL = FL + c` and `FR = FR + c` (s32, wrapping), and `C = 0`, `LFE = 0`
(stored). The new `FL` and `FR` are what the next step reads.

### 3.3 The four inputs

With `fl = float(FL)`, `fr = float(FR)`:
- `e.mode == 2`: `x = (fl, fr, float(RL), float(RR))` (two channels: `float(0) = +0` for the last two).
- any other mode: `x = (e.gain_direct ⊗ fl, e.gain_direct ⊗ fr, e.gain_cross ⊗ fl, e.gain_cross ⊗ fr)`.

### 3.4 The input mix

Define `mix(rows, input)` for four rows and four scalar components. Start with the four-lane
product `rows[0] ⊗ input[0]`. For each of components 1, 2 and 3 in that order, accumulate
`fma(rows[j], input[j], previous)`. Each of the four lanes has its own accumulator.

Define `fold(value)` by broadcasting its component 0 to all lanes, accumulating component 1 with
`k.fold[0]`, then component 2 with `k.fold[1]`, each a fused multiply-add.

The first mix is `t = mix(k.mix, x)`. The effect's input matrix gives `u = mix(e.in_matrix, t)`.
Its dry signal is `d = fold(u)`. Compute all four components of each mix, including an unused fourth component.

## 4. Stage 1 (only when `e.stage1_on != 0`)

Let `N = e.s1_len`, `p = e.s1_pos`, `W = e.s1_wrap`, and `line_j` (j = 0..3) the line of `N` floats at
`e.s1_line[j]`.

### 4.1 The four modulated reads

For each line `j = 0, 1, 2, 3`:

1. The delay moves at most 16 toward its target: with `D = e.s1_delay[j]`, `T = e.s1_target[j]`:
   if `D >= T`, `D' = max(T, D - 16)`; else `D' = min(T, D + 16)` (32-bit wrapping `D - 16`, `D + 16`; signed
   comparisons). `e.s1_delay[j] = D'` (state).
2. To express `p` in units of 1/1024 cell, shift its unsigned 32-bit representation left by 10 and keep the low
   32 bits. For example, `p = 2^22` gives zero at this step. Subtract `D'` modulo 2^32 and interpret the result
   as signed 32-bit `r`. If `r < 0`, add `W` once, again wrapping to signed 32 bits.
3. The cell index is `i = r >> 10` and the table row is `f = (r >> 3) & 127`. Both right shifts copy the sign of `r`.
   `w = k.table[f]` (four weights).
4. If `i < 0` or `i >= N` decline the call (`REVERB_OUTSIDE`; reading outside the line is not specified).
   Otherwise, with `a0 = line_j[i]`, `a1 = line_j[(i - 1) mod N]`, `a2 = line_j[(i - 2) mod N]`,
   `a3 = line_j[(i - 3) mod N]`:

   `y[j] = ((w[0] ⊗ a0) ⊕ (w[1] ⊗ a1)) ⊕ ((w[2] ⊗ a2) ⊕ (w[3] ⊗ a3))`

`y = (y[0], y[1], y[2], y[3])`.

### 4.2 The all-pass on the cell line

The cell line holds `e.s1_cells_len` cells of four floats at `e.s1_cells`. Let `R` be the cell at the read place
`e.s1_cells_read` and `O` the cell at the write place `e.s1_cells_write`, both read before the write below. Then the
cell at the write place becomes `y`, and

```
z = fma(e.s1_gain_read, R, y)        (z[k] = fma(gain_read[k], R[k], y[k]))
z = fma(e.s1_gain_old, O, z)
```

### 4.3 The one-pole filter

With `S` = `e.s1_filter` (its value before this sample):

```
z = z ⊗ e.s1_filter_in
z = fma(S, e.s1_filter_keep, z)
```

`e.s1_filter = z` (state). `z` is stage 1's output.

### 4.4 The feedback and the line writes

The feedback signal is `g = mix(e.s1_feedback, z)`, using the same row order as the input mix.

At the common write place `p`, line `j` receives `d[lane[j]] ⊕ g[j]`, where
`lane = (0, 3, 1, 2)`. Keep `h = d ⊕ g[3]` for section 6. Its component 2 is the value written to line 3.

### 4.5 The places move on

`e.s1_pos`, then `e.s1_cells_write`, then `e.s1_cells_read` each move on by one: `q = q + 1`; if `q >= length`,
`q = 0` (length `e.s1_len` for the first, `e.s1_cells_len` for the other two). (State.)

## 5. Stage 2 (only when `e.stage2_on != 0`)

Stage 2 has its own cell line (`e.s2_cells`, `e.s2_cells_len` cells of four floats, place `e.s2_cells_pos`) and eight
lines of floats: `A_j` at `e.s2_a_line[j]` with length `e.s2_a_len[j]` and place `e.s2_a_pos[j]`, and `B_j` at
`e.s2_b_line[j]` with length `e.s2_b_len[j]` and place `e.s2_b_pos[j]` (j = 0..3). It reads the dry signal `d` of
3.4, not stage 1's output.

1. Reads (all before the writes): the cell `cell` at the cell line's place; `a[j] = A_j[pos of A_j]`;
   `b[j] = B_j[pos of B_j]` (j = 0..3).
2. The filter, with `history` = `e.s2_filter` (before this sample):
   ```
   q = a ⊗ e.s2_filter_in
   q = fma(history, e.s2_filter_keep, q)
   ```
3. Writes:
   - the cell at the cell line's place becomes `(d[0], d[3], d[1], d[2])`;
   - `A_0[pos] = cell[0] ⊕ (q[2] ⊕ q[3])`
   - `A_2[pos] = cell[2] ⊕ ((-q[0]) ⊖ q[1])`  (the negation of `q[0]` first, then the subtraction)
   - `A_1[pos] = cell[1] ⊕ (q[2] ⊖ q[3])`
   - `A_3[pos] = cell[3] ⊕ (q[0] ⊖ q[1])`
   - `e.s2_filter = q` (state);
   - `v = fma(e.s2_b_gain, b, q)` (`v[k] = fma(b_gain[k], b[k], q[k])`), and `B_j[pos] = v[j]`.
4. The places move on (each as in 4.5, against its own length): the four `B` places, the four `A` places, then the
   cell line's place. (State.)
5. Stage 2's output: `m = fms(b, e.s2_b_gain, v)` (`m[k] = b[k] - b_gain[k] * v[k]`, rounded once), then
   `o2 = m ⊗ e.s2_wet`. Under FZ, apply section 7's boundary test to the complete fused difference in each lane.

## 6. The way out

The sum `s = P ⊕ Q` (component by component), where:

- `P` = stage 1's output `z` (4.3) when stage 1 ran, else `u` (3.4).
- `Q`:
  - when stage 2 ran: its output `o2`;
  - when stage 2 did not run, six channels: `h` (4.4) when stage 1 ran, else the fourth row of `e.in_matrix`;
  - when stage 2 did not run, two or four channels: `d` (3.4).

For the output mix take the components of `s` in order 0, 2, 3, 1.
With `permuted = (s[0], s[2], s[3], s[1])` and `t\' = mix(k.mix, permuted)`,
the output matrix gives `w = mix(e.out_matrix, t\')`. Apply the output fold
and level as `o = fold(w) ⊗ e.level`.

The samples written (all four components of `w` are computed, section 7):

- `e.mode == 2`: `FL = trunc(o[0])`, `FR = trunc(o[1])`, `RL = trunc(o[2])`, `RR = trunc(o[3])`.
- `e.mode == 0`: `one = trunc(k.mono ⊗ (o[3] ⊕ (o[2] ⊕ (o[0] ⊕ o[1]))))`; `FL = FR = one`; `RL = RR = 0`.
- any other mode: `FL = trunc(o[0] ⊕ o[2])`, `FR = trunc(o[1] ⊕ o[3])`; `RL = RR = 0`.

(Two channels: the values for `RL` and `RR` are discarded, after their conversion.)

## 7. Float status

The hook supplies all six cumulative exception bits as already set. The kernel reports zero new flags.
The caller preserves the actual guest status, including when inexact, underflow and input-denormal were
clear on entry. This matches Longshot's lift for both float modes.

On Arm, an arithmetic read of a subnormal under FZ signals input-denormal. A nonzero tiny result under FZ
signals underflow, including an exactly representable tiny result. With gradual underflow, a tiny inexact
result signals underflow and inexact. Tininess is tested before rounding. Rounding a nonrepresentable
value or discarding a fractional part in an integer conversion can signal inexact. These flags alone
never require a decline. There is no division. Overflow of finite arithmetic, an invalid operation or an
out-of-range integer conversion takes the decline in section 8. A nonfinite input, including any NaN,
can be declined before its payload or signalling status affects later operations.

**FZ at the smallest normal.** Longshot flushes the rounded result. Arm flushes the exact tiny result
before rounding. For each standalone product, fused multiply-add (`fma`) and fused multiply-subtract
(`fms`), consider the exact result after applying the FZ operand rule. For a fused operation this is
the value of the whole expression. If its magnitude is below `2^-126` but nearest-even binary32 rounding
gives magnitude `2^-126`, decline with `REVERB_BOUNDARY`. This applies to either sign, including the
halfway tie. An exact smallest normal, and an exact magnitude above it rounding down to it, are normal
answers. Standalone additions and subtractions of binary32 numbers cannot straddle this rounding boundary:
their tiny differences are exactly representable. With FZ clear both models retain the rounded value.

**Where tiny values matter.**

- Integer samples cannot themselves be subnormal. The centre, direct and cross gains can be tiny, as
  can their scaled results before conversion or mixing. The first product and each fused accumulation
  of both input matrices and the dry fold use the selected mode independently.
- In the modulated reads, apply the mode to both the table weight and line sample, each of the four
  products, both pair sums and the final sum. The value stored in the cell is the final result.
  The two all-pass accumulations, the filter input product, and the fused contribution of the old filter
  each have their own result. The new filter history is that last result, sign included. The feedback
  matrix and every dry-plus-feedback sum for the scalar lines follow the same rule.
- In stage 2, old cells, both banks of delay samples, filter gains and prior filter history may all
  supply tiny operands. The input product rounds before the history is accumulated. Store the fused result
  as the next history. Each inner and outer sum for bank A is separate. The cell permutation simply
  copies the dry lanes. Bank B stores its fused sum. Its fused difference and the following wet gain
  multiplication each produce their own result.
- The final dry/wet sum, both output matrices, output fold, level, mono or stereo sums and the mono
  scale use the same arithmetic rule. Conversion writes integer zero for either signed zero.
  Muting, switching off a stage and leaving cells outside the write span preserve the previous bytes
  of any untouched history or delay cell.

The routine also forms some sums whose values are discarded; they matter only because an overflow in them would set
OFC (so the call must then be declined, section 8):
- stage 1's writes: the routine forms `d[k] ⊕ g[k]`, `d[3] ⊕ g[k]`, `d[k] ⊕ g[2]` and `d[k] ⊕ g[3]` for all four `k`
  (the values written and `h` are among them);
- mode 0: `o[k] ⊕ o[1]` for all `k`, then `o[2] ⊕ (o[k] ⊕ o[1])`, then `o[3] ⊕ (o[2] ⊕ (o[k] ⊕ o[1]))` for all `k`
  (`k = 0` is the value used);
- other modes but 2: `o[k] ⊕ o[2]` and `o[k] ⊕ o[3]` for all `k`.

## 8. What the kernel must decline

The kernel answers a call only when its result is the routine's exactly. It must decline (return a reason, section
"Declining" of INTERFACE.md) when, during the call:

- a float it reads and uses is a NaN or an infinity (a parameter, a state field, a delay line cell, a constant)
  (`REVERB_NONFINITE`; declining on any NaN or infinity actually read is allowed). A muted sample
  reads no floats, so a NaN in its delay line supplies no reason to decline;
- any operation of sections 3 to 7 (the discarded ones of section 7 included) is invalid or overflows, or a `trunc`
  is out of the s32 range (`REVERB_INVALID`);
- the FZ smallest-normal boundary in section 7 is reached (`REVERB_BOUNDARY`);
- a stage 1 read index falls outside its line (4.1, `REVERB_OUTSIDE`).

Ordinary finite calls, including quiet tails, must be answered in both modes on the vector build.
The interface describes build availability, scratch exhaustion and the caller's memory checks.

## 9. What the routine writes

Nothing else than:
- the sample buffers in use (section 2): `count` samples each;
- when stage 1 runs: `e.s1_pos`, `e.s1_delay[0..3]`, `e.s1_cells_write`, `e.s1_cells_read`, `e.s1_filter`; the four
  lines at the places `p, p + 1, ...` (wrapping), one cell each per sample; the stage 1 cell line at its write places;
- when stage 2 runs: `e.s2_cells_pos`, `e.s2_a_pos[0..3]`, `e.s2_b_pos[0..3]`, `e.s2_filter`; the cell line and the
  eight lines at their places, one cell per sample each.

A muted call (`e.mute == 1`) writes only the sample buffers.

## 10. Constants

`ReverbConstants` holds game data the caller provides: the mixing vectors `M0..M3`, the fold vectors `F1`, `F2`, the
interpolation table (128 rows of four weights, row `f` used for the fractional position `f / 128` of a cell), and the
mono scale. They are ordinary finite floats; the kernel treats them as given values (it must not assume their
values).
