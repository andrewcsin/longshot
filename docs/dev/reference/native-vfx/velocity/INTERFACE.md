# Particle velocity interface

Implement the C11 entry point in `vfx_velocity.h` in one file named `vfx_velocity.c`. Build targets are x86-64-v3 and baseline x86-64, at `-O2 -ffp-contract=off -fno-strict-aliasing`. Only the header and standard C or target-intrinsic headers are needed. Concurrent calls must be independent.

```c
int vfx_velocity(const VelocityCall *call, VelocityResult *result, int *reason);
```

## Inputs

| Field | Meaning |
|---|---|
| `module`, `particle_context`, `emission` | Three 64-bit guest addresses. SPEC.md gives their complete layouts. |
| `stack_top` | Upper exclusive bound of the call's private workspace. The outer activation uses 0x120 bytes and the nested random helpers can use 0x20 more. |
| `flush_to_zero` | Zero for gradual underflow, one for input and result flushing. The host gates rounding to nearest-even, with alternate modes, default NaN and traps off. |
| `stock_basis` | Nonzero when the fixed selectors and basis vectors belonging to this build have been verified unchanged. A world or cone computation requires this bit. Read live origins and trigonometric coefficients separately. |
| `read(address,bytes)` | Returns a read-only host view of the whole guest range, or null. Check the result before any dereference. Guest memory may be unaligned. |
| `writable(address,bytes)` | Nonzero when the whole range admits a guest write. Query it for private workspace and every proposed destination before returning success. |

The host supplies the equivalent of all cumulative status flags already set (mask `0x9f`). No status output is required. Keep the host floating-point control mode unchanged. It enters at nearest-even with input and result flushing disabled and all exceptions masked. The guest flushing bit still applies. Saving and restoring the host environment is valid.

All address arithmetic uses the complete guest pointer. The supported window is 39 bits. Validate extents through the callbacks, including any accesses to the top of the window. Each nonempty accepted range is contiguous. Views that overlap in the guest overlap in the host. The lifetime of a view and each permission decision extends only through this call. A checked read-only view grants no authority to write.

Prove that the private workspace from `stack_top - 0x140` through `stack_top - 1` is readable and writable and does not overlap live inputs or outputs. Unknown random methods may have arbitrary effects. Decline those calls before any publication. A simple sufficient alias rule also keeps the four mutable generator words disjoint from every other live input, and keeps the generator, velocity and dirty-index writes pairwise disjoint. Outside those overlaps, a velocity store may replace a parameter whose final read precedes the store. Read-only inputs may freely overlap. A kernel may conservatively decline unresolved overlaps.

## Success and decline

Return **one** with `*reason=VELOCITY_DONE` and fill the following publication plan. Preserve guest memory in both outcomes. The host commits the plan only on success, after validating it.

| Result | Meaning |
|---|---|
| `random_at`, `random_state[4]` | Required guest address of the first generator word and the final four unsigned words, in increasing address order |
| `velocity_at`, `velocity[3]` | Address and three binary32 words when the binding requires a store. An unchanged stream entry has address zero. |
| `bounds_at`, `lowest`, `highest` | Address of the stream's low bound and the two final signed indices. Set this address to zero for a direct binding or unchanged stream. |
| `continue_emission` | The module's ordinary integer answer, one. The function's own success indicator is separate. |

Write zero to unused result fields. Dirty bounds are a pair even when only one value changes. An unsupported or unrepresentable destination, including an actual required write at the optional-address sentinel, requires a decline.

On decline return **zero**, set `*reason` to one of the following and leave every byte of `*result` unchanged, including padding. Resolve inputs and construct candidate results privately. The host can then execute the original computation from its original state.

| Reason | Condition |
|---|---|
| `VELOCITY_ISA` | Required host arithmetic support is unavailable. The plain build may decline all calls. |
| `VELOCITY_RANGE` | A needed read or workspace range is inaccessible. |
| `VELOCITY_STORE` | A required write has no permission or representation. |
| `VELOCITY_ALIAS` | An overlap prevents proof of the load and store order. |
| `VELOCITY_CONSTANT` | The fixed world or cone basis constants could not be validated. |
| `VELOCITY_GENERATOR` | Generator table or a required method is unrecognized. |
| `VELOCITY_VALUE` | The exact numerical result cannot be established for this input. |

Ordinary finite calls on all seven timed paths must be answered on the x86-64-v3 build. Exceptional arithmetic may be declined where the host cannot reproduce the specified bits. For instance, proving all operands and rounded intermediates are zero or of magnitude in [2^-63,2^63) avoids most exceptional cases. Check the actual arguments to each estimate, divide and square root as well. A decline preserves the generator.

Return VELOCITY_VALUE under flush-to-zero when a velocity product, fused step or cone quotient has exact magnitude in [2^-126 - 2^-150, 2^-126). The generator, velocity and dirty bounds all remain at entry. A conservative numerical guard may decline a wider set where it cannot exclude that boundary. Independent applicability, memory and build checks still take precedence.
