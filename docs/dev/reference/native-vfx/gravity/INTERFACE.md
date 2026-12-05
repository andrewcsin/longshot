# Gravity kernel interface

Implement `int vfx_gravity(const GravityCall *call, GravityResult *result, int *reason)` in one C file named `vfx_gravity.c`. Entry address 0x81281850. The header is `vfx_gravity.h`. All guest floats in the interface travel as raw binary32 words. The C return value tells the hook whether to publish the result. The guest routine itself returns no value.

| Call field | Meaning |
|---|---|
| `module` | Guest address of the gravity module |
| `context` | Guest address of this emitter update's context |
| `stack_top` | Top of the private frame space for this call. Used solely for range and overlap checks |
| `time_bits` | Time interval in binary32 bits |
| `flush_to_zero` | Zero for gradual underflow, one for guest flush-to-zero |
| `resolve(a,n)` | Read-only host view of all n bytes at the unsigned guest address a, or null if unavailable |
| `writable(a,n)` | Nonzero if all n bytes may be written by the hook. Refuses an unmapped span or a span touching the image |

The mapping uses full 64-bit guest addresses in a 39-bit window. All guest reads go through a resolved range. Preserve the high address bits, validate each span before using its view, and use byte copies for potentially unaligned fields. Reject unsigned address or end overflow. Ask only for data used by the selected space. The host supplies the SPEC's ordinary scalar power as `gravity_library_power`. It has already checked the read-only power data for the ordinary power path. The sine and cosine coefficients, origin and basis data are live inputs. A cached validation must follow the lifetime of the image or the checked ranges.

On success return 1 with `GRAVITY_DONE`. Fill `result->air_multiplier` and all three `result->step` words. The hook writes these 16 bytes starting at module + 0x98 and marks the affected guest pages written. The candidate only returns the words.

On decline return 0 and set only `*reason`. Leave the result object, all guest memory and all guest state at entry. Resolve and validate the full output even when the old and new words would compare equal. Use these reasons.

| Reason | Condition |
|---|---|
| `GRAVITY_RANGE` | An input or required private frame span is unavailable, or address arithmetic cannot be validated |
| `GRAVITY_STORE` | The full output span is unwritable |
| `GRAVITY_ALIAS` | A needed input or the output overlaps private frame space, or the published air word could affect a later input read |
| `GRAVITY_CONSTANT` | The validated coefficient data or a specialized permutation or rotation row differs from the supported layout |
| `GRAVITY_POWER` | The library power cannot supply the exact multiplier in this float mode |
| `GRAVITY_VALUE` | A value or an intermediate exceeds the implementation's proven numerical domain |
| `GRAVITY_ISA` | The build lacks hardware required by the implementation |

For private-frame validation the interface uses the conservative half-open interval of 512 bytes immediately below `stack_top`, including the called power routine's temporary storage. Require it to be mapped and writable. Decline an overlap between that interval and any live input span or the output. Reading the private frame's previous contents is unnecessary. On a world call also check overlap of the four-byte air store with the context pointers, set matrix, emitter fields and pointed-to vectors, origin cell/vector, coefficient cells/tables and fixed rows/maps. On either path check that store against the pointed-to strength and direction. The final 12 bytes are written after all inputs have been read. A conservative alias decline is allowed.

Float control is nearest-even, default-NaN handling off, with traps and alternate handling disabled. The caller supplies the flush choice. Treat all six cumulative float flags as already set, independent of the guest's actual status. Report none and leave guest status untouched. Host arithmetic starts with exceptions masked, nearest-even, host flushing disabled. Preserve the host control settings. The hook preserves the host environment around the call.

Build with GNU C11, `-O2 -ffp-contract=off -fno-strict-aliasing -Wall -Wextra -Werror`. Both plain x86-64 and x86-64-v3 are checked. Ordinary finite calls outside the required decline in either coordinate space must be answered on the latter. The plain build may use a portable path or decline for missing hardware. The kernel is reentrant across workers. Use only the header, standard C and compiler intrinsics. A decline for unproved edge cases is valid provided no byte has been published.


Under flush-to-zero, return GRAVITY_VALUE if a product, fused step or the power's conversion to single has exact magnitude in [2^-126 - 2^-150, 2^-126). This includes the scale, basis, inverse, transform and component calculations in the specification. GRAVITY_POWER also applies when the power helper cannot guarantee that the narrowing is safe. A conservative numerical guard may decline a wider set where it cannot exclude that boundary. Independent applicability, memory and build checks still take precedence.
