# One model's animation pass

A model owns an animation state. A separate binding source maps group numbers to live objects. The pass brings the bound skeletons up to the current clip times and, if requested, services two further sets of animation bindings. The caller observes the resulting memory. There is no return value. The native decision covers this entire operation, including the other two passes when their bits are set.

## Entry decision and publication

Compute the decision from the entry memory, read in bulk through the interface, and the pass's own private copy of what it has written so far. Later reads see earlier proposed writes: that is the kernel's own bookkeeping, since the interface's views always show the entry bytes. On any decline discard the entire proposal. Publish once, only after the last requested pass has succeeded. No observer, resource rebinder, initializer or unknown method can be invoked during this decision. An accepted pass consists entirely of computations with the meanings below. If the work would require any of the other operations described below, the translated **whole pass** must start with its original inputs. This includes an unsupported call in the last bone of the last group.

All pointers, including pointer-table entries, are little-endian unsigned 64-bit guest byte addresses. Arrays here are contiguous, offsets and strides are in bytes, scalars can be unaligned. Verify spans and multiplication/addition of offsets before using host pointers. Explicitly manufactured pointers into a live guest stack, a write to the image, an unavailable span, insufficient private room or conflicting uses of an allocation may decline the whole pass. Keep old bytes for everything outside the described writes, including padding.

**The writes are exact to the byte.** The pass writes exactly the bytes its described stores cover, and no others. A described store writes its bytes even when the new value equals the old one; such a byte must be published like any other. Setting, clearing or replacing bits of a field stores the whole field at its stated width (a 16-bit flags field: both bytes; a 32-bit word: all four), even when no bit changes. Wherever this specification says a byte keeps, retains or preserves its value, or is never touched, the pass does not write it, and an answer must not publish it, not even with its old value: on the game's worker threads a same-value write can undo another thread's change. An answer lists the bytes it writes as runs that the caller publishes (INTERFACE.md), so the runs cover the written bytes only, in as many pieces as the writes take.

**Reads stay on the pass's pages.** On an answered call, every guest byte read lies on a 4 KiB page the pass reads or writes on that same call, or in the game image. A read may take in bytes the pass skips, as long as every page it touches is one the pass reads or writes. Scalars named signed below are sign-extended at their field width. A bounded index selects element zero when its unsigned comparison with the count fails, including a negative signed index.

## Objects and masks

| Object | Fields used |
|---|---|
| Model | +64 pointer to animation state. Null completes with no writes and no access to the binding source. |
| Binding source | +40 pointer to an array of 8-byte pointers to object cells, indexed by group ordinal (entry g serves group g, with no bound test). Each cell holds an object pointer. +72 observer pointer. The model and binding source may be identical. |
| Animation state | +8 group count, +16 group array, +24 embedded pose header, +56 layer count, +64 layer array. +72 secondary record count, +80 secondary records. +104 material record count, +112 material records. +128 pending capacity, +136 pending data. +144 primary descriptor count, +152 primary descriptors. +160 secondary descriptor count, +168 secondary descriptors. +192 material descriptor count, +200 material descriptors, +208 optional pose observer. |
| Selection fields in state | +232 selected object (pointer), +244 selected group (unsigned halfword), +252 selected layer (unsigned halfword), +254 mode byte, +255 pending count (byte). |
| Group, 24 bytes | +0 number of indices (32 bits), +8 array of unsigned 16-bit layer IDs, +16 active count (16 bits). |
| Layer, 176 bytes | +2 signed 16-bit descriptor index, +8 optional resource binding, +16 float weight, +24 embedded clip, +168 saved 32-bit revision, +172 16-bit flags, +174 16-bit linked layer ID. |
| Primary descriptor, 40 bytes | +8 binding mode, +24 optional binding resource, +32 flags byte. |
| Resolved object and skeleton | Object +0 method table, +18 16-bit status, +248 skeleton pointer. Skeleton +24 output records, +72 unsigned 16-bit bone count. |
| Pose, embedded at state +24 | +0 record pointer, +10 unsigned 16-bit count, +12 32-bit flags, +24 optional auxiliary pointer. An accumulator record occupies 80 bytes and an output bone occupies 96. |
| Clip | +0 method table, +8 pointer to current float clock, +48 cache array, +56 signed capacity, +60 signed used count, +64 last sampled float clock. +72 result array, +88 binding words, +100 unsigned 16-bit result count, +112 per-bone header array, +124 32-bit selectors. |

Unless otherwise specified counts in the state and descriptors are 32-bit. A negative traversal count is outside the native class. A binding-source observer is considered even if the pass mask is zero. Its initial method can alter later inputs. Decline whenever the pointer at binding-source +72 is nonzero. Otherwise process mask bits zero, one, two in that order. Ignore all higher bits.

## Primary skeleton groups (mask bit zero)

Only a strictly positive signed primary descriptor count enables this part. Visit groups in array order. Ignore an inactive group. For each active group, resolve the object through the binding source and read the ready flag with acquire semantics, from the byte addressed by the pointer in the ready cell. A clear low bit requires synchronized initialization of class metadata, even for a null object. Decline. Once ready, a null object is skipped. For a nonnull object, compare its first method (the first pointer in its method table) to the value in the primary-class method cell. An unequal value requires a class-query callback which can substitute a different object or return null. Decline. The recognized method yields the original object.

For an accepted object set bit 8 of its 16-bit status, store its pointer in the selected-object field and its group ordinal in the selected-group field. Resolve the current group by bounded ordinal. The following two cases use this group's active count.

### Eligibility shared by both cases

To select a layer, use its ID as a bounded index into the layer array. Clear bits 6 through 10 of its flags. If bit 1 is set, if bits 2 and 5 differ, or if the nonnull resource binding's revision at +24 differs from the layer's saved revision, rebinding is needed. Decline before anything is published. Rebinding may rebuild the clip's skeleton mapping and call a resource method, then update its revision and activity bits. The old clip contents cannot be used for that path.

A layer is eligible if bit 2 of its bounded primary descriptor's flag byte is set. Eligibility and all following tests use the private current state. A repeated layer ID is visited for each occurrence.

### Exactly one active layer

Use the first ID in the group's index list, including when the separate index count is zero. Update eligibility. On an eligible layer sample its clip if changed, check for the pose observer and scatter its rows into the selected skeleton. A nonnull pose observer can intervene between sampling and output and requires a decline, including when its current method is the default. A disabled descriptor omits sampling and output. This path does not update the selected-layer field.

### Several active layers

Copy the skeleton's bone count into the pose, set bit 3 of the pose flags and clear the entire array of 80-byte accumulators to zero. Use the first min(index count, active count) IDs in group order. For each, record the **unbounded original ID** in the selected-layer field and update the corresponding bounded layer's eligibility. Eligible layers with flag bit 3 request linked, paired blending. Decline the whole pass. The linked path can suppress an earlier ordinary layer, change pose mode, combine two clips and renormalize. For each other eligible occurrence retain the original layer ID for ordinary blending. Also retain its **position in the group's index list** for later direct output if layer flag bit 0 is set.

With at least one ordinary layer, the desired rotation mode is 2 when (pose flags AND 6) equals 4, otherwise it is twice bit 0 of the state's mode byte. Compare it with the two-bit value at pose flag bits 1 and 2. A change requires a conversion callback on the accumulated pose. Decline. Otherwise replace the full pose flags word by 16 plus twice the desired mode. Process the retained ordinary IDs in order. Set the selected-layer field to each ID and add that layer's clip using its float weight. Normalize the pose after all retained layers. With no retained layers omit mode selection and normalization.

A nonnull pose observer requires a decline before publication. Build the local bone matrices using the pose and the skeleton output pointer, as specified in Appendix C. Then, for each retained direct-output **position** in order, use the position itself as a bounded layer index. Sample that clip if changed and scatter its rows, regardless of which ID originally occurred in that position. These writes may replace a just-built bone. Do not deduplicate repeated destinations.

## Sampling a clip

Compare the value at the current clock pointer with the last sampled clock using binary32 ordered equality. Equal signed zeros are equal. Equal clocks leave the entire clip and its caches alone. For an unordered pair decline, including a signalling NaN. Under flush-to-zero a nonzero subnormal clock operand may decline.

On change, the low two clip selector bits index the sampling table, whose address is in the sample-table cell. Entries are 16 bytes, with the callable identity in the first eight. Only the cached-sampling identity is supported. It takes the current frame once, then reads the clip's count of bone results. One binding word, one 56-byte header and one 48-byte result correspond to each bone. Binding bit 30 inhibits sampling for that bone independently of the output-suppression bit 31.

When used is at least 1 and at most capacity, the cache address for bone number k is the cache base plus 32 times the sum of the unsigned bytes at header +46 of **all preceding bones**, including suppressed bones. For each unsuppressed bone evaluate the per-bone curves at the saved frame, in order, with the supplied curve operation (Appendix A). A zero curve count contributes no changes. For each proposed curve result, first apply its changed 32-byte cache record, if any, then its four output bytes at the indicated offset of this bone's result. Later bones and layers see the changes. Output offsets above 44 and unsupported aliasing are whole-pass declines. When used is outside that closed interval, each unsuppressed bone needs the other per-bone sampler. Decline if any exists. After successful sampling reread the clock pointer and store its current four clock bytes as the clip's last sampled time. A zero bone count still updates this clock.

## Direct output

Use bits 2 and 3 of the clip selector as an unsigned selector from zero through three. Three is unsupported and requests an error path. Selectors zero through two obtain an identity from the corresponding rotation cell. For each result in order, skip it if bit 31 of its binding word is set or the low 15 bits equal 32767. Otherwise those low bits give the destination output bone index. A destination that needs a different rotation identity from the supplied row operation requires a decline.

Replace bits 23 through 27 of the destination's first word with the same bits of the result's first word. Copy 12 scale bytes from result +4 to bone +16 and 12 translation bytes from result +16 to bone +80. Set the fourth word following each of these triples to all zero bits. Put the three rotation rows computed from that same result at bone +32, using Appendix B. The angle case uses five coefficients apiece from the sine- and cosine-polynomial pointers. The quaternion case reads neither array. Unmentioned bytes retain their previous bits and are not written: each scattered bone gets its whole first word and bytes +16 through +95, never +4 through +15, and output bones no result names are not written.

## Adding a weighted clip

The threshold is the nearest binary32 value to one hundred-thousandth. An unordered weight can decline. A weight with magnitude strictly below the threshold contributes nothing and does not sample. Otherwise clear pose flag bit 3. The clip's method at table byte offset 24 must equal the supplied sample-if-changed identity. Apply its sampling semantics above. A different method can alter the graph and requires a decline.

The blend table base comes from its cell. The byte offset is 96 if the pose's auxiliary pointer is nonnull, else zero, **plus** 48 times pose flag bit 2 **plus** 16 times the clip's two-bit rotation selector. Read the function identity at that address. Use only the supplied additive angle and additive quaternion identities. Decline any other method and unsupported multiplicative pose flags. Walk the results in increasing bone order. Skip the same bindings as in direct output. Each remaining low-15-bit index selects an 80-byte pose record. Require it to be within the pose count. Add the result into that record, with the layer weight, using Appendix B's operation selected by identity. The angle calculation takes the table referenced by the sine-table cell (4096 bytes); a quaternion-form result needs no table. The quaternion blend with angle-form input does use the table. This is a sum of successively rounded contributions in visitation order. Reassociation across layers or repeated bindings changes the result.

### Normalizing the pose

For every accumulator, weight is the float at +68. Skip when its magnitude is strictly below the threshold. For other records, if pose flag bit 0 is clear and the magnitude of the separately rounded difference (weight minus 1) is at least the threshold, compute the separately rounded binary32 reciprocal 1 / weight. Multiply the first eight floats at +0 through +28 **independently by that rounded reciprocal**, rounding once per product. Then store float 1 in the weight field for every non-skipped record, whether or not it needed rescaling. The other bytes are not written: a skipped record gets no write, and a record that needs no rescaling gets only its weight field. On completion clear pose flag bits 3 and 4 and set bit 3. Build the bone records from these exact intermediate bytes, including the disabled and zero-weight cases in Appendix C.

## Secondary bindings (mask bit one)

The pending list is nonempty if the minimum of its unsigned capacity and byte count is positive. Its entries request guest work before the secondary records can be evaluated. Decline on a nonempty list. Otherwise set the pending count byte to zero, even if there are no secondary records.

A secondary record is 32 bytes. Clear bits 3, 4 and 5 of its 16-bit flags at +24. The signed 16-bit type at +0 or index at +2 equal to minus one makes the record inactive. For other records, add the unsigned 16-bit offset at state +174 + twice the signed type to the signed index if the type is nonzero. Use the resulting index, bounded by the secondary descriptor count, to select a 24-byte descriptor. Its 32-bit count at +8 must be zero. Otherwise the record dispatches through per-target clip and binding methods (including refresh, sampling, weighted application and optional notification). These may mutate the next record's inputs. Decline the whole pass.

## Material bindings (mask bit two)

Only a strictly positive signed material descriptor count enables this part. Each record is 168 bytes. Clear bits 1, 2 and 3 of its 16-bit flags at +160. Skip when the signed 16-bit type or index at +0 and +2 equals minus one. Otherwise the bounded signed index selects a 32-byte material descriptor. Its signed count at +8 must be zero or negative. A positive count requires resolving a target, possible resource rebinding, material sampling and application. Decline the whole pass. When eligible records are empty or inactive, only the specified flag bits are changed.

## Floating-point boundaries and status

All arithmetic in the outer pass uses binary32, round-to-nearest with ties to even. The appendices specify operation and operand order for the supplied leaf functions. Counts, pointer and bit-field operations are integral. Copying a float field copies all its bits. An untouched value, even a signalling NaN, never needs to be canonicalized. Under flush-to-zero an arithmetic subnormal operand becomes a signed zero. The Arm chooses the sign of a flushed result from the exact value before rounding.

Let N be the smallest positive normal binary32. If an exact nonzero result under flush-to-zero has magnitude in [N minus half a subnormal unit, N), decline the entire pass, even if a subsequent operation hides that intermediate difference. The translated result rounds to a signed N while the Arm supplies signed zero. A product, quotient or fused operation in sampling, rotation, blending, normalization or building a bone may require this test. For the curve and rotation operations the acceptable-value and zero-result tests in Appendices A and B reject that entire interval; delegating requires honoring every negative answer. Appendix C gives its own mandatory boundary and unreachable cases. For normalization require weight, reciprocal, multiplicands and rounded results to be signed zero or finite with magnitude at least twice N. A product of nonzero inputs rounded to zero also declines. Comparisons, absolute value and copies do not create rounded arithmetic results. Sums or differences of two binary32 values are multiples of the subnormal unit; no such multiple lies in the interval. A reciprocal of a binary32 value could reach the interval only for a divisor strictly above 2^126 but no greater than 2^126 / (1 minus 2^-24); no binary32 value lies there. The fourth lanes of both accumulated rotation rows start at zero and only receive weighted zeros, so they cannot create a hidden boundary product in the two-row matrix calculation. There is no binary64 guest arithmetic or floating-point narrowing on an answered path. Exact wider host intermediates used by a leaf to classify a result do not change these rules.

A signalling NaN consumed in arithmetic or in an ordered comparison can raise invalid. An invalid arithmetic form without a NaN operand gives the default quiet NaN. The first signalling NaN in operand order takes priority, quieted, followed by the first quiet NaN. The matrix appendix specifies the sign and operand order of fused subtractions. The native outer pass declines unordered clocks and weights as indicated above. Overflow, underflow and inexact are possible in the nested arithmetic; flushing an input can set input-denormal. Zero or very small blend weights bypass division. The supplied operations' flag-sensitive declines still apply when called from this unit. Main's translation accumulates none of these arithmetic exception bits. Treat them as already set for admission and report none. No accepted computation saturates an integer result; the incoming saturation bit is preserved. The host's private float status must not leak into the guest.

The three appendices specify the supplied library operations by meaning. Section numbers within an appendix are local to that appendix. A decline anywhere returns control to the translated model pass at its original entry.

# Appendix A. Per-bone curve evaluation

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
(Why: under this rule the game raises no float status flag but "inexact", which the outer status contract treats as set.)

### 1.3 Builds without fused arithmetic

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
   same offset overwrites an earlier one). Those are the right values, but not the pass's writes: the pass writes the
   record bytes section 5.5 lists, whether or not `changed[i]` is set, and every curve's 4 value bytes.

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

### 5.5 Which record bytes a curve stores

Every assignment to a field of `r` in sections 4 and 5 is a store of that field to the guest record, made even when
the field's value does not change. So a curve's record writes are, in bytes from the record's start:

- when the cached segment is not current (section 4, step 4), whichever way the search goes (one key a frame, at or
  past the last key, a neighbour, the full search): `f0`, `f1` and `idx`, +0x00 .. +0x0b, and `valid`, +0x1c;
- when the evaluator fills the values (sections 5.1 to 5.3 with `r.valid` zero after the search and `r.idx` not the
  last key): its values and `valid`: cubic +0x0c .. +0x1b, linear (and one key a frame) +0x0c .. +0x13, step
  +0x0c .. +0x0f; and +0x1c. Which applies follows the evaluator found (section 5), not the curve type;
- nothing else: a current segment with `valid` nonzero stores no record byte, an evaluation at the last key stores
  none, and +0x14 .. +0x1b (linear), +0x10 .. +0x1b (step) and +0x1d .. +0x1f are never written.

Then the curve's 4 value bytes at `result + off`, always.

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

# Appendix B. Rotation rows and additive contributions

## 1. The arithmetic and the acceptance rule

### 1.1 Operations

Every operation below is one binary32 operation rounded to nearest, ties to even:

- `a + b`, `a - b`, `a * b`: the sum, difference or product rounded once. A product and the sum that uses it are two
  roundings unless the formula uses `fma`.
- `fma(a, b, c)` rounds the exact product plus the addend once. Exact cancellation of nonzero terms gives `+0`.
  If the product and addend are both zero, use the product's exclusive-or sign and the addition rule for two zeros.
- Unary `-` flips the sign bit, including on zero.
- Multiplying by exactly 1 or -1 and adding a number to itself (doubling) are exact.
- Signed zeros follow IEEE: `+0 + -0 = +0`, `-0 + -0 = -0`, `x - x = +0`, the sign of a zero product is the exclusive
  or of the signs. Where a formula adds a zero on purpose (the fourth float of a row, sections 2.4 and 4.3), that
  addition is part of the result: it turns a `-0` into `+0` in the cases IEEE says.

The kernels run on the host in its default float mode (round to nearest, no flush to zero, no denormals-are-zero). The
game runs with flush to zero on or off; the acceptance rule below makes both give the same bits, so the kernels never
look at the game's float mode.

### 1.2 The acceptance rule (when a kernel may answer)

A value is ACCEPTABLE when it is a zero of either sign, or finite with a magnitude of at least 2^-125 (biased exponent
2 or more). So no NaN, no infinity, no subnormal, nothing in [2^-126, 2^-125).

A call is DONE only when all of these hold, else it is DECLINED (the kernel returns 0 and writes nothing at all):
- every value listed as CHECKED for the routine (inputs read, and the result of every operation listed) is acceptable;
- every product `a * b` listed whose result is zero has a zero operand (a zero product of two nonzero factors
  underflowed);
- every fused result listed that is zero has an exact value `a * b + c` of zero (compute it in binary64: the product of
  two floats is exact there, and the sum is zero only if the exact sum is);
- the routine's own extra conditions (2.2).

The checks are all or nothing: the order in which a kernel tests them does not matter, but it must not write before it
knows the call is done. (Why: under this rule the game's routine raises no float status flag but "inexact", which the
outer status contract treats as set, so a done call needs no status reported.)

Values that are always zero by construction (the fourth float of a vector that the text sets to zero) need no test.

## 2. The additive blend, rotation as three angles (`anim_blend_euler`)

### 2.1 Data

The bone's animation RESULT, 48 bytes at `res`:

| offset | type | meaning |
|---|---|---|
| +0x00 | u32 | flags |
| +0x04, +0x08, +0x0c | float | scale x, y, z |
| +0x10, +0x14, +0x18 | float | translation x, y, z |
| +0x1c | | not read |
| +0x20, +0x24, +0x28 | float | rotation: three angles `a0`, `a1`, `a2` (radians) |
| +0x2c | float | not read by the angle path (the quaternion's fourth value, section 4) |

The bone's blended RECORD at `rec`, of which the routine reads and writes the first 0x48 bytes:

| offset | type | meaning |
|---|---|---|
| +0x00 | 4 floats | the scale sum (the fourth float carried along) |
| +0x10 | 4 floats | the translation sum |
| +0x20 | 4 floats | rotation row U sum |
| +0x30 | 4 floats | rotation row V sum |
| +0x40 | u32 | flag word |
| +0x44 | float | the weight sum |

The library's SINE TABLE at `sincos`: 256 entries of 16 bytes, entry `e` at `sincos + 16 e` holding four floats in this
order: `C[e]` (cosine at the entry), `S[e]` (sine at the entry), `dC[e]` (the cosine's step to the next entry), `dS[e]`
(the sine's step). The table is data the game owns: read whatever it holds.

The weight `w` is a float argument.

### 2.2 Cosine and sine of each angle

For each angle `a` (k = 0, 1, 2; `a = a_k`):
1. `t = a * K`, with the constant `K` = 683565248.0 (the float nearest 2^32 / 2 pi, bits 0x4e22f983).
2. If `|t| >= 2^63` (or `t` is NaN) the call is declined. Otherwise `n` = `t` truncated toward zero to a signed 64-bit
   integer.
3. The entry `e = (n >> 24) mod 256`, taking `n` as a 64-bit two's complement integer (bits 24 to 31 of `n`).
4. The fraction `f = (n mod 2^24) / 2^24`: the low 24 bits of `n` as an unsigned integer, times 2^-24 (exact).
5. `c_k = fma(dC[e], f, C[e])`, `s_k = fma(dS[e], f, S[e])`.

### 2.3 The two rotation rows

With `cos0, sin0` (from `a0`), `cos1, sin1` (from `a1`), `cos2, sin2` (from `a2`), seven products:

    pA = sin0 * sin1    pB = cos1 * cos2    pC = cos0 * cos2    pD = cos0 * sin2
    pE = cos1 * sin2    pF = sin0 * sin2    pG = cos2 * sin0

and four fused results:

    U1 = fma(pA, cos2, -pD)      U2 = fma(pC, sin1, pF)
    V1 = fma(pA, sin2, pC)      V2 = fma(pD, sin1, -pG)

Row `U = (pB, U1, U2, 0)`, row `V = (pE, V1, V2, 0)`.

### 2.4 The tail: adding the weighted result into the record (shared with section 3)

With `Sc = (scale x, scale y, scale z, 0)` and `Tr = (translation x, y, z, 0)` from the result, and the record's four
4-float vectors `R0` (+0x00), `R1` (+0x10), `R2` (+0x20), `R3` (+0x30), lane by lane (lanes 0 to 3):

    new R0[j] = R0[j] + (Sc[j] * w)
    new R1[j] = R1[j] + (Tr[j] * w)
    new R2[j] = R2[j] + (U[j]  * w)
    new R3[j] = R3[j] + (V[j]  * w)

Each line is a product rounded, then a sum rounded (not fused). Lane 3 is the record's own fourth float plus
`(+0 * w)`: a zero with the sign of `w`, which turns a record's `-0` into `+0` when `w` is positive or `+0`.

    new flag word   = old flag word | ~(result flags)       (32-bit bitwise or with the complement)
    new weight sum  = w + old weight sum

All 0x48 bytes are stored (the new R0, R1, R2, R3, flag word, weight sum). The result, the table and the record do not
overlap (the caller guarantees it).

### 2.5 CHECKED (the acceptance rule of 1.2 applies to each)

- inputs: the three angles; all four floats of each of the three table entries used (12 values); `w`; the three scale
  and three translation floats; all 16 record floats at +0x00 .. +0x3c; the old weight sum.
- products (also the zero-product rule): `a_k * K` (three); `pA` .. `pG`; every `Sc[j] * w`, `Tr[j] * w`, `U[j] * w`,
  `V[j] * w` for lanes 0 to 2.
- fused results (also the zero rule for fused results): `c_k`, `s_k` (six); `U1`, `U2`, `V1`, `V2`.
- sums: the 16 new record floats; the new weight sum.
- and the decline of 2.2 step 2.

The fraction `f` and the integer steps need no check.

## 3. The additive blend, rotation as a quaternion or three angles (`anim_blend_quat`)

If bits 4 and 5 of the result's byte 2 (`res[2] & 0x30`) are both clear, the call is exactly section 2.

Otherwise the rotation is the quaternion `(x, y, z, q)` at +0x20, +0x24, +0x28, +0x2c (`q` its real part). The sine
table is not read. With the doubled values `dx = x + x`, `dy = y + y`, `dz = z + z`, `dq = q + q`:

    products:  xx = x * dx   yy = y * dy   zz = z * dz
               yx = y * dx   zy = z * dy   zx = z * dx
               yq = y * dq   zq = z * dq   xq = x * dq
    t0 = 1 - yy             t1 = 1 - xx
    U = (t0 - zz,  yx - zq,  zx + yq,  0)
    V = (yx + zq,  t1 - zz,  zy - xq,  0)

(each `-` and `+` one rounded operation, in the order written: `(1 - yy) - zz`, not `1 - (yy + zz)`). Then the tail of
2.4 with these rows.

CHECKED: `x, y, z, q`; `dx, dy, dz, dq`; the nine products (also the zero-product rule); `t0`, `t1`; the six row values;
then everything section 2.5 lists for the tail (w, scale, translation, the 16 record floats, the old weight sum, the 12
tail products, the 16 sums, the new weight sum).

## 4. The rotation as three rows of a local matrix (`anim_rot_rows`)

Input: the result at `res` (section 2.1). Output: three rows of four floats (48 bytes) at `out`. The routine returns 1.
`res`, `out`, `sin_coef` and `cos_coef` may overlap in any combination. Every input used has its value at entry,
including coefficients covered by the output. The quaternion path uses no coefficients.

### 4.1 From a quaternion (bits 4-5 of `res[2]` not both clear)

The quaternion `(x, y, z, q)` at +0x20 .. +0x2c. Products, each then doubled (added to itself):

    XX = 2(x * x)   YY = 2(y * y)   ZZ = 2(z * z)
    YX = 2(y * x)   ZY = 2(z * y)   XZ = 2(x * z)
    ZQ = 2(z * q)   XQ = 2(x * q)   YQ = 2(y * q)

    D0 = 1 - (ZZ + YY)    D1 = 1 - (ZZ + XX)    D2 = 1 - (YY + XX)
    P0 = YX + ZQ          P1 = ZY + XQ          P2 = XZ + YQ
    M0 = YX - ZQ          M1 = ZY - XQ          M2 = XZ - YQ

    row 0 = (D0, P0, M2, +0)
    row 1 = (M0, D1, P1, +0)
    row 2 = (P2, M1, D2, +0)

CHECKED: `x, y, z, q`; the nine products before doubling (also the zero-product rule); the nine doubled values; the
three sums `ZZ + YY`, `ZZ + XX`, `YY + XX`; `D0, D1, D2`; `P0 .. P2`; `M0 .. M2`.

### 4.2 From three angles (bits 4-5 of `res[2]` both clear)

The angles `a0, a1, a2` at +0x20, +0x24, +0x28 (+0x2c not read). The library's polynomial coefficients: five floats
`SC[0..4]` at `sin_coef` and five `CC[0..4]` at `cos_coef` (data the game owns: read whatever they hold). Constants
(floats): `INV2PI` = 0.159154937 (bits 0x3e22f983), `TWOPI` = 6.28318548 (0x40c90fdb), `HALFPI` = 1.57079637
(0x3fc90fdb), `PI` = 3.14159274 (0x40490fdb).

For each angle `a` (k = 0, 1, 2):
1. `t = a * INV2PI`. Round `t` to the nearest integer-valued float `m`, ties to even. A zero `m` keeps the sign of `t`.
2. `r = fma(-TWOPI, m, a)`.
3. `f1 = PI - r`. If `r > HALFPI`, replace `r` with `f1`.
4. `f2 = (-PI) - r` uses the `r` from step 3. If `r < -HALFPI`, replace `r` with `f2`.
   (`f1` and `f2` are computed and CHECKED whether or not they are used.)
5. `q = r * r`.
6. Sine: `u1 = fma(-q, SC[0], SC[1])`, `u2 = fma(q, u1, -SC[2])`, `u3 = fma(q, u2, SC[3])`,
   `u4 = fma(q, u3, -SC[4])`, `u5 = fma(q, u4, 1)`, `s_k = r * u5`.
7. Cosine: `k1 = fma(-q, CC[0], CC[1])`, `k2 = fma(q, k1, -CC[2])`, `k3 = fma(q, k2, CC[3])`,
   `k4 = fma(q, k3, -CC[4])`, `k5 = fma(q, k4, 1)`. If either step 3 or step 4 folded the angle, `c_k = -k5`
   (one sign flip even when both folded). Otherwise `c_k = k5`.

### 4.3 The rows from the angles

With `(sin0, cos0)`, `(sin1, cos1)`, `(sin2, cos2)` (products rounded one at a time, in the order the brackets give):

    row 0 = ( cos1 * cos2,                 cos1 * sin2,                  -sin1,               +0 )
    row 1 = ( (sin1 * cos2) * sin0 - (sin2 * cos0),   (sin1 * sin2) * sin0 + cos2 * cos0,   cos1 * sin0 + Z(cos0),   Z(sin0) + Z(cos0) )
    row 2 = ( (sin1 * cos2) * cos0 + sin2 * sin0,     (sin1 * sin2) * cos0 - cos2 * sin0,   cos1 * cos0 + Z(sin0),   Z(cos0) + Z(sin0) )

where `Z(v)` is a zero with the sign of `v` (`+0 * v`), and each `+` / `-` between the bracketed terms is one rounded
operation whose operands are the rounded products (row 1, lane 0 is `((sin1*cos2)*sin0) - (sin2*cos0)`). The added zeros are
real operations: `cos1 * sin0 + Z(cos0)` is `+0` when `cos1 * sin0` is `-0` and `cos0` is positive.

CHECKED for the angle path: the three angles; all ten coefficients; per angle `t`, `m`, `r`, `f1`, `f2`, `q`, `u1 .. u5`,
`s_k`, `k1 .. k5` (products `t`, `q`, `s_k` also under the zero-product rule; `r` and the `u`, `k` under the fused
zero rule); the products of 4.3 (`cos1*cos2`, `cos1*sin2`, `sin1*cos2`, `sin1*sin2`, `sin2*cos0`, `cos2*cos0`, `cos1*sin0`, the four products
by `sin0` / `cos0` of `sin1*cos2` and `sin1*sin2`, `cos1*cos0`, `sin2*sin0`, `cos2*sin0`; zero-product rule); and the twelve row values.

## 5. Summary of what each entry point writes

| entry point | done | declined |
|---|---|---|
| `anim_blend_euler`, `anim_blend_quat` | `rec[0x00 .. 0x47]` (all of it) | nothing |
| `anim_rot_rows` | `out[0 .. 47]` | nothing |

# Appendix C. Accumulated records to local bone matrices

## 1. The data

### 1.1 The pose header (at `pose`)

| Offset | Type | Meaning |
|---|---|---|
| +0x00 | u64 | `records`: the guest address of input record 0 |
| +0x0a | u16 | `count`: the number of records |
| +0x0c | u8 | `mode`: bits 1 and 2 choose the way (below); the other bits mean nothing here |

Bytes +0x08, +0x09 and +0x0d on are not read.

- `mode & 6` nonzero: the **quaternion way** (section 4): the rotation is a quaternion.
- `mode & 6` zero: the **two-row way** (section 3): the rotation is given by two blended matrix rows.

### 1.2 An input record (80 bytes, record `i` at `records + 80 i`)

| Offset | Meaning |
|---|---|
| +0x00 | `scale`: 16 bytes (four floats), moved as bits |
| +0x10 | `translation`: 16 bytes (four floats), moved as bits |
| +0x20 | the two-row way: `u`, the first row sum (four floats `u[0..3]`); the quaternion way: the quaternion `(x, y, z, w)` |
| +0x30 | the two-row way: `a`, the second row sum (four floats `a[0..3]`); not read by the quaternion way |
| +0x40 | `flags`: a 32-bit word (its bits 23 to 27 are the bone's transform flags) |
| +0x44 | `weight`: the blend's weight sum (a float) |
| +0x48 | 8 bytes not read |

In play, `u` and `a` are sums of weighted rotation-matrix rows (their lane 3 a zero), and `weight` is the sum of the
weights; a record with a weight near zero was not blended this frame.

### 1.3 An output record (96 bytes, record `i` at `out + 96 i`)

| Offset | Meaning |
|---|---|
| +0x00 | a 32-bit header word (bits 23 to 27 written, the others kept) |
| +0x04 | 12 bytes never written |
| +0x10 | the scale (16 bytes) |
| +0x20, +0x30, +0x40 | the matrix rows 0, 1, 2 (four floats each) |
| +0x50 | the translation (16 bytes) |

## 2. The routine

For `i` from 0 while `i < count`, record by record in order (input record `i`, output record `i`):

1. **Skip test.** If `|weight| < T`, with `T` the float of bits `0x3727c5ac` (1e-5 rounded to binary32), the record is
   *skipped*: nothing is read but the weight and nothing is written; its output record keeps every byte. The test is an
   ordinary ordered comparison: a NaN weight is **not** skipped (the record is computed), an infinite one is not
   skipped, a zero or subnormal one is (with flush-to-zero on or off: the result is the same either way, and the
   weight never decides a decline).
2. **Moves** (a record not skipped, both ways). Bit for bit, no float operation, nothing flushed:
   - the header word: bits 23 to 27 become the complement of bits 23 to 27 of the input's `flags`; the word's other 27
     bits keep the output record's old bits. That is `new = (old AND NOT m) OR ((NOT flags) AND m)` with the mask
     `m = 0x0f800000`;
   - output +0x10 .. +0x1f = input +0x00 .. +0x0f (the scale);
   - output +0x50 .. +0x5f = input +0x10 .. +0x1f (the translation, all four lanes; the two-row way may then set lane
     3 to `+0`, section 3).
3. **The matrix**, by the way (sections 3 and 4).

`count` is the u16 at `pose + 0x0a`, read with the header (an answered call has its output records apart from the
header, so the count cannot change during the call). With `count = 0` nothing is read but the header and nothing is
written. The routine returns no value.

## 3. The two-row way (`mode & 6` zero)

The rows `a` (input +0x30) and `u` (input +0x20), all four lanes of each. In words: the second row is normalised;
the third axis is the normalised cross product of the first row with the second; the first axis is rebuilt as the
cross product of those two. The output matrix has these three axes as its columns:
`row j = (e[j], n[j], m[j], +0)` for `j = 0, 1, 2`, with `n` the normalised `a`, `m` the normalised third axis and `e`
the rebuilt first axis.

Every step, in order, each operation rounded once (round to nearest, ties to even) unless it says *fused*:

| Step | Value | How |
|---|---|---|
| 3.1 | `pa[k]`, k = 0..3 | `a[k] * a[k]`: four products, lane 3 included |
| 3.2 | `sa` | `(pa[2] + pa[0]) + (pa[3] + pa[1])`: the two inner sums first, then their sum |
| 3.3 | (test) | if `sa == 0` (a NaN is not equal to 0), the record stops here: its moves are done, its rows (+0x20 .. +0x4f) keep their old bytes and +0x50 keeps all 16 copied bytes |
| 3.4 | `g[k]` | the products `g = (u[1] * a[2], u[2] * a[0], u[0] * a[1], u[3] * a[3])` |
| 3.5 | `c[k]` | fused: `c[0] = fused(g[0] - a[1] * u[2])`, `c[1] = fused(g[1] - a[2] * u[0])`, `c[2] = fused(g[2] - a[0] * u[1])`, `c[3] = fused(g[3] - a[3] * u[3])`: the exact value of `g[k]` minus the exact product, rounded once |
| 3.6 | `pc[k]` | `c[k] * c[k]`, lane 3 included |
| 3.7 | `sc` | `(pc[2] + pc[0]) + (pc[3] + pc[1])` |
| 3.8 | (test) | if `sc == 0`, the record stops here, as at 3.3 |
| 3.9 | `la`, `lc` | `la = sqrt(sa)`, `lc = sqrt(sc)`: correctly rounded square roots |
| 3.10 | `ia`, `ic` | `ia = 1 / la`, `ic = 1 / lc`: correctly rounded divisions |
| 3.11 | `n[k]`, `m[k]` | `n[k] = a[k] * ia`, `m[k] = c[k] * ic` (products, not divisions) |
| 3.12 | `h[k]` | the products `h = (n[1] * m[2], n[2] * m[0], n[0] * m[1])` |
| 3.13 | `e[k]` | fused: `e[0] = fused(h[0] - m[1] * n[2])`, `e[1] = fused(h[1] - m[2] * n[0])`, `e[2] = fused(h[2] - m[0] * n[1])` |
| 3.14 | (stores) | output +0x20 = `(e[0], n[0], m[0], +0)`, +0x30 = `(e[1], n[1], m[1], +0)`, +0x40 = `(e[2], n[2], m[2], +0)`; output +0x5c (the translation's lane 3) = `+0` |

Notes:
- `c[0..2]` is the cross product `u x a`. `c[3]` is the rounded product `g[3]` minus the same product taken exactly:
  the amount its rounding added (exactly zero when that product is exact, as it is in play, where both lanes are
  zeros); it still enters `sc` through `pc[3]`. `a[3]` enters `sa` through `pa[3]`.
- Grouping of the sums is exactly as written: `(pa[2] + pa[0])` and `(pa[3] + pa[1])` first, each rounded, then their
  sum. Within one addition or multiplication the operand order changes nothing here (a NaN is never answered, section
  5).
- The fused steps are true fused multiply-adds: one rounding of the exact `g - p * q`. A product rounded first and then
  subtracted gives different bits.
- Lane 3 of `n` and of `m` (and a fourth lane of `h` and `e`, were one computed) is not stored and decides nothing.
- Signed zeros follow IEEE: `x - x` is `+0`; `+0 * -1` is `-0`; a fused result that is exactly zero is `+0` unless
  both `g` and `-(p * q)` are `-0` (then `-0`).
- A record whose `sa` or `sc` is a NaN is outside what a kernel answers: it is a value decline (section 5).

## 4. The quaternion way (`mode & 6` nonzero)

The quaternion `(x, y, z, w)` at input +0x20 (lanes 0 to 3). Each value below is one rounded operation, in the order
listed; "doubled" means the value added to itself (one rounded addition).

| Value | Lanes 0, 1, 2 |
|---|---|
| `A` | the products `(y * x, z * y, x * z)`, then doubled |
| `B` | the products `(y * y, x * x, x * x)`, then doubled |
| `C` | the products `(z * z, z * z, y * y)`, then doubled |
| `S` | `C + B`, lane by lane (C's lane first) |
| `D` | `1 - S`, lane by lane |
| `W` | the products `(z * w, x * w, y * w)`, then doubled |
| `P` | `A + W`, lane by lane |
| `M` | `A - W`, lane by lane |

Stores: output +0x20 = `(D[0], P[0], M[2], +0)`, +0x30 = `(M[0], D[1], P[1], +0)`, +0x40 = `(P[2], M[1], D[2], +0)`.
The translation (+0x50) keeps all 16 copied bytes. Every record that is not skipped gets its three rows (there is no
zero test on this way). The second row slot (input +0x30) is not read.

## 5. The Arm's float rules, and the class a kernel answers

The game runs these operations with round to nearest, default NaN off, and flush-to-zero either on or off (the call's
`fz`). For values that are zeros, normal numbers or infinities, and results that are not NaNs, every operation above
gives the same bits on the Arm as IEEE-754 arithmetic on the host with flush-to-zero off. Two Arm rules differ:

- **Flush to zero** (`fz` = 1): an operand that is subnormal is read as a zero of its sign; a result whose exact value
  (before rounding) is nonzero and below `2^-126` in magnitude becomes a zero of its sign. This holds for every
  arithmetic operation: products, sums, the fused steps (their operands flushed, the exact product kept, the final
  result flushed), square roots, divisions, and the zero tests 3.3 and 3.8 (a subnormal sum compares equal to 0). The
  moves of section 2 are not arithmetic and flush nothing.
- **NaNs**: a result is a NaN when an operand is one or the operation is invalid (`inf - inf`, `0 * inf`, the square
  root of a negative number). The Arm keeps the first signalling NaN operand (made quiet), else the first quiet NaN
  operand, in operand order; an invalid operation without a NaN operand gives the default NaN (bits `0x7fc00000`).
  A fused step `fused(g - p * q)` (as written in sections 3.5 and 3.13, `p` the factor right after the minus) is the
  addend `g` plus the product of `-p` and `q`: its operand order is `g`, then `-p`, then `q`; a NaN taken from `p`
  comes out with its sign bit turned, one taken from `g` or `q` keeps its sign; and a quiet NaN `g` with a product of
  zero and infinity gives the default NaN. An ordinary difference `x - y` (section 4's `1 - S` and `A - W`) has
  operand order `x`, then `y`, and turns no sign: a NaN taken from `y` keeps its sign. The host's rules differ.

What a kernel may decline, for its values (the whole pass reports a value decline; for the flush boundary class of
5.1 it must): a computed record (one that is not
skipped and reaches a step) in which a value that decides stored bytes is a NaN, or, with `fz` = 1, a value that is
nonzero with a magnitude below `2^-125`. Nothing else is a value decline: not the weight (a NaN weight's record is
computed, section 2), not the moved bits (scale, translation, header word: stored as read, NaN or subnormal, flushed
or not). "A value that decides stored bytes" means, on the two-row way: `a[0..3]`, and
if the record goes past 3.3, `u[0..3]`, `g`, `c`, `pc`, the two inner sums and `sa`, `sc`, and if it goes past 3.8,
`la`, `lc`, `ia`, `ic`, lanes 0 to 2 of `n` and `m`, `h`, `e`; on the quaternion way: `x`, `y`, `z`, `w` and lanes 0 to
2 of every product, doubled value, `S`, `D`, `P` and `M`. Outside those declines the answer must be exact.

Why the rule is enough: with every operand and result zero or at least `2^-125` in magnitude, nothing is flushed (a
host result of zero has an exact value of at most `2^-150`, which flush-to-zero also makes a zero of the same sign, and
a host result of at least `2^-125` has an exact value above `2^-126`); with no NaN, no NaN rule applies. Then the host's
IEEE results are the Arm's bits, `fz` on or off. A kernel may answer more (by applying the two rules itself) as long as
it stays exact.

### 5.1 The flush boundary class (a required decline)

Longshot's lift, which the translated code runs, does not flush as the Arm does at one boundary. The Arm decides
flush-to-zero on the exact value, before rounding (section 5's first rule); the lift rounds first and flushes only a
result that is subnormal once rounded. They differ for an operation, under `fz` = 1, whose exact value is nonzero with
a magnitude in `[2^-126 - 2^-150, 2^-126)`: below the smallest normal, but rounding (to nearest, ties to even) up to
it. There the Arm's result is a zero of the value's sign and the lift's is `2^-126` of that sign. With `fz` = 0 both
give `2^-126`.

In this routine the class can be met, in a computed record, by a product or a fused step whose result decides stored
bytes: on the two-row way `g`, `c` (fused), `n`, `m` (lanes 0 to 2), `h` and `e` (fused), and the products `pa`, `pc`
(squares of one float, which in fact never land in the class); on the quaternion way the products of lanes 0 to 2.
Two examples: `g[0] = u[1] * a[2]` with `u[1] = 2^-126 (1 + 2^-23)` and `a[2] = 1 - 2^-23`; `c[0]` with `g[0] = 2^-125`
and `a[1] * u[2] = (1 - 2^-24) * 2^-126 (1 + 2^-23)`. Not reachable: sums and differences of two floats (their exact
values are multiples of `2^-149`, and the interval holds none), the doubled values, the square roots (under flush-to-
zero their operand is zero or at least `2^-126`, so the root is zero or at least `2^-63`) and the reciprocals `1 / la`,
`1 / lc` (they would need a divisor in `(2^126, 2^126 / (1 - 2^-24)]`, where no float lies).

A call in which an operation of a computed record meets the class under `fz` = 1 is not answered: the kernel declines
it (whole-pass value decline), even though the Arm's bytes are known, and the translated code stores the lift's values.
Section 5's value rule already covers every such call (a class value is below `2^-125`); here the decline is required,
not optional.

## 6. The float status

A kernel reports no float status. Longshot runs the game with a lift that raises none of the Arm's cumulative status
flags, so the host raises none either: a kernel is told every flag is set already, and its answer leaves the guest's
status as it was. The routine's operations raise Inexact on most records, Invalid for a signalling NaN weight in the
skip test or a NaN reaching an operation, Overflow and Underflow at the extremes, Input-denormal for a flushed operand;
none of these decides a decline beyond section 5's value rule.
