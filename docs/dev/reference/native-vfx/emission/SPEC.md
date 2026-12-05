# Emitter emission step

The module accumulates a fractional particle credit. Whole particles can be submitted with a packet containing the emitter's transform. After submission a fresh random sample selects the next interval. There are four independent operations below. Count runs after any rate sample, packet runs before submission, reschedule runs after the interval sample, and advance handles frames that only need to move carried time forward. Every input belongs to the current operation.

## Number conventions

All memory is little-endian. Floats are IEEE binary32. Copies, row permutations, conditionally selecting a value and flipping its sign bit preserve all other bits, including NaN payloads and signed zeros. Each arithmetic operator rounds separately to nearest, ties to even. Parentheses give the grouping. Only `fused(a,b,c)` evaluates the exact sum of the addend `a` and the product `b*c` with a single rounding. Operations on four-word rows are lane-wise, with the operands in the written order. A sign flip applies even to a NaN.

With flush-to-zero enabled, each nonzero subnormal arithmetic or comparison operand becomes signed zero before use. Each nonzero result whose exact magnitude is below the smallest positive normal becomes signed zero **before** rounding. With flushing disabled, round through subnormals. Overflow at the nearest-even overflow threshold produces a signed infinity. Exact cancellation produces positive zero. Adding zeros of the same sign preserves their sign. Subtraction uses the original operands for NaN selection and reverses the second sign for numeric subtraction. Multiplication and division give a zero or infinity the exclusive-or of the operand signs.

For binary arithmetic, quiet the first signalling NaN in operand order by setting fraction bit 22. Otherwise propagate the first quiet NaN. Fused arithmetic uses the order addend, first factor, second factor. When the addend is a quiet NaN and the factors are zero and infinity, return the default NaN. Other invalid numeric forms (zero times infinity, opposite infinities added, zero divided by zero, infinity divided by infinity) produce the default quiet NaN, bits `0x7fc00000`. All ordered comparisons with a NaN are false. Floor, nearest-even integral rounding and nearest-away integral rounding return floats, preserve the input sign on zero, preserve infinities and quiet a signalling NaN.

Conversion to a signed particle or period count maps NaN to zero, rounds in the specified direction and clamps to the signed 32-bit endpoints, including for infinities. Converting an unsigned particle count to float rounds once to nearest even. These conversions have their own invalid and inexact conditions. Out-of-range or NaN to integer can signal invalid. In-range fractional to integer and loss of precision converting an integer to float can signal inexact. Integral rounding to a float here does not request an inexact exception.

Signalling NaNs, invalid numeric forms and ordered vector angle comparisons with any NaN can signal invalid. A finite nonzero dividend with a zero divisor can signal divide-by-zero. Rounded arithmetic can signal inexact, overflow with inexact, or underflow on a tiny inexact result. Input flushing can signal input denormal. Flushing a tiny nonzero output signals underflow and bypasses the usual inexact rounding test. The lift treats these cumulative indicators as already set for eligibility and publishes none. None of these operations changes the sticky saturation bit, including an out-of-range float-to-integer conversion. The optional binary32 helpers in the public header cover arithmetic used across these formulas.

## Count

The module's rate variation, current interval, particle credit and elapsed interval time are four consecutive floats at offsets `0x58`, `0x5c`, `0x60` and `0x64`. Bit zero of the byte at `0x68` records whether emission has started. Elapsed interval time and the incoming carry are distinct values. The carry and optional sample have already been supplied by the caller.

Let **periods** be the signed integer conversion of `elapsed / interval`, rounding toward zero. For positive periods the weight is `(sample * (variation / -100)) + 1`. The amount per unweighted period is `unit = rate * rate_multiplier`. Count evaluates this product even with zero completed periods on an already-started frame. Starting with increment positive zero, accumulate `fused(increment, weight, unit)` once for each completed period. Zero or negative periods leave the increment at positive zero. The period limit in the interface applies even on the first frame.

On an already-started frame keep this increment and the incoming carry. Also keep the entire started byte. On the first frame replace the byte with exactly one and apply the following rule.

- If `interval < step`, use `until = step + clock`. When bit zero of end mode is set and `end < until`, select the raw end value instead. Form `ratio = (until - start) / interval`. The outgoing carry is `carry + (ratio - floor(ratio))`. Form `partial = unit * ratio`. With end-mode bit zero clear, the increment is partial. With that bit set, select partial if `partial > unit`, otherwise unit.
- For every other comparison outcome, keep the incoming carry. Use the larger number of the accumulated increment and one. This number-selection operation returns one for a quiet NaN increment and quiets a signalling NaN increment.

Store `increment + old_credit` as the new credit, with increment first. The requested count is that credit converted to signed 32-bit, rounding down. Its public representation is the resulting 32 bits. The next operation may use the final increment, carry and the original step.

## Packet

The packet is a 176-byte object at frame offset `0x70`. Its layout follows. Row indices and lanes start at zero.

| Packet bytes | Contents |
|---|---|
| 0–43 | Exact copy of the first 44 bytes of the current update context, including the emitter pointer at byte 16 |
| 44–47 | Preserve the existing bytes |
| 48–111 | Four 16-byte basis rows copied from frame offsets 96, 80, 64 and 48, in that order |
| 112–159 | Three scaled rotation rows as defined below |
| 160–175 | The three translation input words in order, followed by positive zero |

The angles are the three supplied degrees in axis order. For each angle, the radian value is `a = degrees * radians_per_degree`. The factor has bits `0x3c8efa35`. Reduce by whole turns using `u = fused(a, -tau, nearest_even(a * inverse_tau))`. The positive tau and inverse tau have bits `0x40c90fdb` and `0x3e22f983`. The positive pi and half pi have bits `0x40490fdb` and `0x3fc90fdb`.

If `u > half_pi`, reflect to `pi - u`. Test the **result of this reflection** (or the original value if it was retained) against negative half pi. If strictly smaller, reflect it to `(-pi) - u_reflected`. Denote the final reduced value by `y`. The cosine sign flips exactly when either reflection was taken. Equality at either endpoint retains the sign.

Each coefficient cell in the header contains a 64-bit guest pointer to five float coefficients in ascending byte order. For either coefficient array `t`, use `z = y * y` and the polynomial below. The explicit sign flips bind to the indicated operands, which matters when they hold a NaN.

| Polynomial term | Definition |
|---|---|
| Inner pair | `inner = fused(t[1], -z, t[0])` |
| Next pair | `middle = fused(-t[2], z, inner)` |
| Next pair | `outer = fused(t[3], z, middle)` |
| Last coefficient | `last = fused(-t[4], z, outer)` |
| Polynomial | `P(t) = fused(1, z, last)` |

For axis `i`, let `sin[i] = y * P(sine_coefficients)` and `cos[i] = P(cosine_coefficients)` with the cosine sign correction above. These are polynomial results even for very large inputs.

The four numeric fields named FIRST_PAIR, SECOND_PAIR, SECOND_SIGNS and THIRD_SIGNS in the header hold two floats, two floats, four floats and four floats respectively. Read their current contents. Define the following rows, where each literal zero is positive zero.

| Row | Four lanes in order |
|---|---|
| latitude | `[cos[1], cos[1], sin[1], 0]` |
| tilt | `[sin[1], sin[1], cos[1], 0]` |
| plane | `[sin[2], cos[2], 0, 0]` |
| longitudinal | `[cos[2], sin[2], FIRST_PAIR[0], FIRST_PAIR[1]]` |
| cross | `[cos[2], sin[2], SECOND_PAIR[0], SECOND_PAIR[1]]` |

Use `mixed = tilt * cross`. Scale factors for rows zero, one and two are single floats at frame offsets 0, 16 and 32. A row times a scalar uses the row lane as first operand, including on a zero lane.

| Packet rotation row | Value |
|---|---|
| First | `(latitude * longitudinal) * scale[0]` |
| Second | `((mixed * sin[0]) + ((plane * cos[0]) * SECOND_SIGNS)) * scale[1]` |
| Third | `((mixed * cos[0]) + ((plane * sin[0]) * THIRD_SIGNS)) * scale[2]` |

The packet, the emitter pointer copied in its prefix, and the previously requested particle count are the submission inputs. Particle submission executes outside this operation.

## Reschedule and advance

Reschedule receives a newly sampled random value and the base interval captured immediately before that sample. Read the interval variation at module offset `0x54` for this pass. The provisional interval is `interval_base + nearest_away(sample * interval_variation)`, where halfway integral values round away from zero. The updated interval at `0x5c` is `interval_scale * provisional`. The interval scale is the float at offset `0x398` in the set pointed to by the current context's eight-byte field at offset 8. The provisional interval becomes visible before looking up this scale. The interface declines overlaps where a single final publication cannot preserve that dependency.

The new credit at `0x60` is `old_credit - float(unsigned_emitted)`. Reschedule also produces the time below. Advance alone produces only this time.

When end mode is zero, use the input step as the duration. When **any** bit is set, form `left = end - (step + clock)`. Replace left with positive zero only if it compares strictly less than zero. Use the step if `left > step`, otherwise use left. The outgoing time at module offset `0x64` is `carry + duration`, with carry first. This preserves the selected NaN and signed-zero behavior at both comparisons.

## Required flush-to-zero decline

For an executed product, fused step or quotient, an exact magnitude in [2^-126 - 2^-150, 2^-126) requires an untouched decline under flush-to-zero. Both signs are included. The Arm returns signed zero throughout this interval while main rounds up to the smallest normal. Count covers the period and first-frame ratios, weight and unit products, fused credit increments and partial product. Packet covers degree conversion, trigonometric products and fused polynomial steps, row products and final scales. Reschedule covers the sample product and the scale times the provisional interval. A later integer rounding, selection or addition can hide the value and still requires the decline. Advance only adds, subtracts and selects singles. Their exact finite sums and differences lie on the 2^-149 grid, which misses the interval.
