# Convex vertex-set box kernel

Implement `physics_vbox` in `physics_vbox.c` using the C interface in `physics_vbox.h`. An answered call produces a box with four single-precision components per corner. The guest function has no return value. The kernel's C return value tells the hook whether it handled the call.

| Call field | Meaning |
|---|---|
| `descriptor` | Guest address of the two signed 32-bit fields describing the vertex array. |
| `transform` | Guest address of the orientation coefficients and high and low translation components. |
| `box` | Guest address of the 32-byte result. |
| `initial` | Four initial lower-bound words copied by the hook, in component order. |
| `flush_to_zero` | Zero for gradual underflow, one for Arm flush-to-zero. Other controls have already passed the hook's gate. |
| `status_already_set` | The hook supplies `0x9f` for every call. This makes every cumulative floating-point exception already accounted for. |
| `range` | Given a 64-bit guest address and positive byte length, returns a host pointer to the complete span or a null pointer. The mapping can be unaligned. |

The host supplies round-to-nearest, ties-to-even. The checker calls the kernel with gradual underflow enabled on the host for either guest mode. Preserve the host rounding mode, flush-to-zero and denormals-are-zero controls, and exception masks on every return. Host sticky exception flags may change during arithmetic.

Set `*raised` to zero on every return. Longshot's lift raises no cumulative floating-point exception for this routine. The host never needs a guest condition or scratch value from the kernel.

## Memory

Use the callback for guest byte access. For an unsigned 64-bit start address `a` and a mathematical byte length `n`, a required span fits the guest window exactly when `a < 2^39` and `0 < n <= 2^39 - a`. This includes a span whose last byte is at `2^39 - 1`. A span outside that window or refused by the callback gives `PHYSICS_VBOX_RANGE`.

Zero displacement denotes a null array. For a nonzero displacement, vertex zero is at `(descriptor + sign_extend_64(displacement)) modulo 2^64`, where the displacement is a signed 32-bit byte count. For a positive vertex count the array length is `12 × count` bytes, calculated in 64 bits. The caller has already copied the four initial bounds.

For a positive count the kernel may read the eight-byte descriptor, the required vertex triples and the 76-byte transform. An empty set needs just the descriptor, the four initial bounds, and bytes 48 through 75 of the transform. Its coefficient prefix may be inaccessible. Every result uses exactly 32 writable bytes at the destination. The call may alias any of its guest inputs. Finish reading those inputs before making any observable change. A decline must leave all guest bytes untouched, including the destination. A successful call writes the entire box.

## Answer and decline

| Return | Meaning |
|---|---|
| `PHYSICS_VBOX_DONE` | All eight words equal the specification, including signs and NaN payloads. |
| `PHYSICS_VBOX_COUNT` | Negative vertex count. |
| `PHYSICS_VBOX_RANGE` | Required data is unavailable, including a null array for a positive count, an address outside the window, or a refused span. |
| `PHYSICS_VBOX_LIFT_NARROW` | Flush-to-zero is enabled and at least one biased double corner has magnitude in `[2^-126 − 2^-150, 2^-126)`. Decline the whole call before writing the box. |
| `PHYSICS_VBOX_FLOAT` | Required when flush-to-zero is enabled and a product of the local extrema has an exact magnitude in `[2^-126 − 2^-150, 2^-126)` (SPEC.md, "Required decline for a product at the smallest single normal"). Otherwise optional: the implementation needs the translated routine to obtain the specified floating-point values for these inputs. |
| `PHYSICS_VBOX_NAN` | Required (2026-12-07, after main's #2235) when a product or sum makes a NaN of its own: both operands NaNs, or neither and the operation invalid (infinity times zero, opposite infinities added). Main's lift gives such a NaN x86's bits. A NaN that comes through from one operand alone is answered as specified. The narrowing and product declines take precedence. |

If the eight-byte descriptor is unavailable, return `PHYSICS_VBOX_RANGE`. If it is readable and the count is negative, return `PHYSICS_VBOX_COUNT` without accessing any other guest span. For a nonnegative count, first establish that all spans required for that count are available, including the destination. For a valid call the mandatory narrowing decline takes precedence over a numerical decline elsewhere in the box. It applies even if every destination byte already equals the Arm result. Without it, the mandatory product decline returns `PHYSICS_VBOX_FLOAT`, again even if the answer's bytes would equal the Arm result. A kernel may decline more widely, for example on any product whose operands' exponents could reach the interval; it must never answer a call with a product in that interval under flush-to-zero. Report zero new flags, as on every return.

In each supported float mode, answer a valid call when all used input values are finite normals or signed zero, every product and sum is exact zero or rounds to a finite magnitude strictly above the smallest normal of its precision, and each biased corner converts under both flush settings to identical single-precision bits encoding either zero or a finite normal of magnitude strictly above the smallest single normal. This includes unaligned data, backward displacement, overlapping spans, and empty sets with unused coefficients of any bit pattern. For other valid calls outside the two mandatory declines, the kernel may answer with the specified bits for the requested mode or return `PHYSICS_VBOX_FLOAT`.
