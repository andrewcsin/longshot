# Support point kernel interface

Implement `physics_support` in `physics_support.c` using `physics_support.h`. A successful call writes a support point through the guest result pointer. The guest has no return value. The kernel's integer return tells the hook what action to take.

| Call member | Meaning |
|---|---|
| `descriptor` | Guest address of the eight-byte relative-array descriptor. |
| `direction` | Guest address of the sixteen-byte search direction. |
| `result` | Guest address of the sixteen-byte destination. |
| `tables.first_label` | Four labels copied from the fixed initial-label table. |
| `tables.three_way` | Eight signed byte labels copied from the triangle selection table. |
| `tables.padding_block`, `tables.round_block` | Current full-width guest base addresses of the two indirect tables. The offsets and access sizes are in SPEC.md. |
| `tables.grouping_verified` | One when the grouping policy matches the supported image, zero when it has changed. |
| `flush_to_zero` | Zero for gradual underflow, one for guest flush-to-zero. |
| `status_already_set` | Always `0x9f`. The caller has accounted for every cumulative flag. |
| `range` | Accepts a 64-bit guest address and positive byte count. Returns a host pointer to the complete accessible span or null. |

Use the callback for all guest data, including the final labelled vertex. Preserve full-width signed displacement arithmetic over the 39-bit guest address window. Bounds checks must account for each complete span and address addition. Spans can be unaligned or aliased. The padding and round blocks are needed only where specified. For example, a single vertex needs neither block. A zero-displacement header denotes a null array even if the header itself is readable. The hook gates unsupported control modes and copies the fixed table fields into the call before invoking the kernel. Keep the call and its tables read-only.

The host uses round-to-nearest, ties-to-even with gradual underflow. Preserve its floating-point control settings. Set `*raised` to zero on every return, independently of the guest's actual sticky bits.

| Return | Meaning |
|---|---|
| `PHYSICS_SUPPORT_DONE` | The destination holds all sixteen specified bytes. |
| `PHYSICS_SUPPORT_COUNT` | The signed vertex count is zero or negative. |
| `PHYSICS_SUPPORT_GROUPING` | The grouping policy has changed. |
| `PHYSICS_SUPPORT_RANGE` | A required span is unavailable or outside the guest window, or the array is null. |
| `PHYSICS_SUPPORT_FLOAT` | Required under flush-to-zero, for a count above one, when a projection product has an exact magnitude in `[2^-126 − 2^-150, 2^-126)` (SPEC.md, "Required decline at the smallest single normal"). Otherwise optional: the candidate needs the translated routine for this numerical input. |

Read the descriptor before testing the count. For a positive count, check the grouping policy before accepting the geometry. Resolve all required input ranges, selection and the complete writable result before the first guest store. A decline must make zero guest stores, including stores of unchanged bytes. Fallback starts from the original inputs. A successful call may write only the sixteen-byte result.

Answer valid calls at both flush settings when the three direction components and all coordinates used for projection are finite normals or signed zeros, each product is exact zero or rounds to a finite magnitude strictly above the smallest normal, and each horizontal subtotal and final projection is zero or rounds to a finite magnitude strictly above the smallest normal. Padding in that domain may also be either infinity. The fourth direction component can have any bit pattern, including a signalling NaN. The required domain includes modified readable labels, increments, triangle choices and a readable selected vertex outside the nominal array. Coordinates copied from such a vertex need no numerical check. The caller may supply wider numerical inputs. Answer those only with the exact output bits, otherwise decline with the float reason. The flush-to-zero product class is never answered, even when the label and every output byte would equal the Arm result. A kernel may decline more widely, for example on any product whose operands' exponents could reach the interval.
