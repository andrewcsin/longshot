# Relative placement kernel interface

Implement `physics_relxf` in `physics_relxf.c` with the declaration in `physics_relxf.h`. An answered call writes the relative placement into the guest result. The guest routine returns no separate value. The C return code selects the hook action.

| Member of `PhysicsRelXfCall` | Meaning |
|---|---|
| `result` | Full-width guest address of the 80-byte writable output. |
| `reference` | Full-width guest address of the 76-byte frame in which the answer is expressed. |
| `subject` | Full-width guest address of the 76-byte frame whose placement is requested. |
| `range` | Given a 64-bit address and positive length, supplies a host pointer covering the complete accessible span, or null. The hook verifies output write permission if required by the memory service. |
| `flush_to_zero` | Zero for gradual underflow, one for guest flush-to-zero. |
| `status_already_set` | Always `0x9f`. The hook accounts for all cumulative flags. |

Use the range service for guest data. Preserve all 64 address bits and use overflow-safe span arithmetic over the 39-bit guest window. Any byte alignment is valid. Keep the call structure read-only. The host supplies round-to-nearest, ties-to-even and gradual underflow. Preserve the host floating-point control settings. The hook filters other guest controls before entry.

Set `*raised = 0` on every return, including a decline. This reports the cumulative flags the lift would add. The guest's actual sticky flags can have any initial value.

| Return, in precedence order | Condition and effect |
|---|---|
| `PHYSICS_RELXF_RANGE` | An input span or the complete output span is unavailable. |
| `PHYSICS_RELXF_OVERLAP` | At least one byte of the final four output bytes lies in either 76-byte input span. |
| `PHYSICS_RELXF_FLOAT` | Required under flush-to-zero when a basis product or a narrowing operand has an exact magnitude in `[2^-126 − 2^-150, 2^-126)` (SPEC.md, "Required decline at the smallest single normal"). Otherwise optional: outside the required numerical domain below, the candidate cannot guarantee the specified results. |
| `PHYSICS_RELXF_NAN` | Required (2026-12-07, after main's #2235) when the call's products or sums make a NaN of their own (with every participating input finite: products overflowing to opposite infinities in a basis row). Main's lift gives such a NaN x86's bits. Where a participating input is not finite, `PHYSICS_RELXF_FLOAT` serves. |
| `PHYSICS_RELXF_DONE` | Write exactly the result from SPEC.md. Only the 80 output bytes may change. |

Resolve all ranges, overlaps and numerical checks before any guest store. A decline must perform zero guest writes, even if the previous bytes would be restored. The hook can then resume the translated routine with its original arguments, flags and memory. Other overlap, including equal inputs, partially shared inputs, in-place output and unaligned output inside an input, must work on the required numerical domain.

**Required numerical domain.** Answer at both flush settings when every participating input single is a finite normal or signed zero, and the following conditions hold for the separately rounded operations in SPEC.md under gradual underflow.

- Every sum and difference is zero or finite with magnitude strictly greater than the smallest normal in its destination precision.
- Each product is finite with magnitude strictly greater than the smallest normal in its precision, or is zero with at least one zero operand.
- Every narrowing gives a signed zero or a finite single with magnitude strictly greater than the smallest normal. A nonzero double may narrow to zero.

The smallest normal is two to the power minus 126 in binary32 and two to the power minus 1022 in binary64. The finiteness requirement applies to arithmetic inputs identified in SPEC.md. Unused words may contain arbitrary bit patterns, including signalling NaNs. Outside this domain an answer must still be bit-identical or the call must take the float decline. The flush-to-zero class is never answered, even when every output byte would equal the Arm result. A kernel may decline more widely, for example on any product or narrowing whose operands' exponents could reach the interval.
