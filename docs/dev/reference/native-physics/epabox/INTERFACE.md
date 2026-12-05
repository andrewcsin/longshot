# EPA points-to-box kernel interface

`physics_epabox(const PhysicsEpaBoxCall *call, uint32_t *raised)` computes one pair of four-component box corners. `physics_epabox.h` declares the C interface.

| Field | Meaning |
|---|---|
| `points` | Full-width guest address of point zero. A positive count uses `12 × count` bytes. |
| `count` | Signed 32-bit point count. Zero and all negative values use the empty-set result. |
| `transform` | Full-width guest address of the coefficient and translation fields. A positive count requires the contiguous 76-byte span at offsets 0 through 75. Component 3 reads its high translation at offset 60 and its low translation at offset 72. |
| `box` | Full-width guest address of the writable 32-byte destination. |
| `initial` | Four raw binary32 bit patterns copied by the caller from the shared initial bound. |
| `flush_to_zero` | Zero for gradual underflow, one for signed-zero flushing. The caller gates all other controls to their defaults. |
| `status_already_set` | Always `0x9f`, covering Invalid, Divide-by-zero, Overflow, Underflow, Inexact and Input-denormal. |
| `range` | Resolves a guest span to a host pointer or returns null. Resolution itself has no memory side effects. The caller supplies a flat mapping with the same address differences for aliases. The destination must be writable. |

Resolve each used span before accessing it. Use the full addresses and a wide length for the points. Unaligned spans are valid. A count at or below zero requires only the destination. For a positive count, the transform and points may overlap each other or the box. Take all needed input bytes before publishing the box.

| Result | Guest effect |
|---|---|
| `PHYSICS_EPABOX_DONE` | Both corners are written, lower first in memory, upper second. |
| `PHYSICS_EPABOX_RANGE` | A required range is unavailable. |
| `PHYSICS_EPABOX_FLOAT` | The candidate declines a numerical case outside the exact class it supports. |
| `PHYSICS_EPABOX_LIFT_TINY` | A product or narrowing falls into the FZ boundary described in SPEC.md. |

Resolve the ranges before numerical changes so an inaccessible call returns `PHYSICS_EPABOX_RANGE`. Answer all mapped empty calls, including exceptional initial words. Answer ordinary finite, well-scaled positive calls, including output aliases, signed zeros and cancellation. Also answer the finite boundary probes when the FZ disagreement is absent, including exact normal products of magnitude `2^-126` and the gradual-underflow probes that round to that normal. A candidate may conservatively decline exceptional positive calls for `PHYSICS_EPABOX_FLOAT`, including when an earlier exceptional operand prevents it from evaluating a later boundary. For the isolated FZ disagreement cases in SPEC.md, give `PHYSICS_EPABOX_LIFT_TINY`.

Write zero to `*raised` on every exit. Longshot's Rust lift does not raise cumulative floating-point flags and the caller leaves guest floating status as it was. A decline makes no guest writes, including temporary writes or a store of bytes already present. The caller then runs the translated routine on the original inputs. Preserve the host floating-point environment across the call.
