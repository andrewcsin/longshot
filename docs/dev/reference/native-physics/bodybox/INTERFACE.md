# Body box update kernel

Implement `physics_bodybox` in `physics_bodybox.c` using the C interface in `physics_bodybox.h`. One call answers one whole call of the game's routine or declines it whole. The guest routine returns no value: its results are guest memory writes. The kernel's C return value tells the hook whether it handled the call.

The file is plain C11, built with `-O2 -std=c11 -fno-strict-aliasing -ffp-contract=off` for `-march=x86-64-v3` and for plain `-march=x86-64`, exact in both. It may include `physics_bodybox.h`, the standard C headers and the x86 intrinsics headers (AVX2 only behind `__AVX2__`). No other source files.

| Call field | Meaning |
|---|---|
| `context` | Guest address of the simulation thread's context, or 0 (SPEC.md section 1, "Context") |
| `motion` | Guest address of the body's motion |
| `record` | Guest address of the solver's record for the body |
| `previous` | Guest address of the given box: eight singles, the lower corner then the upper corner |
| `body` | Guest address of the body (192 bytes) |
| `state` | Guest address of the motion's integrated state |
| `constants` | Guest address of the physics constants block, already read by the hook from the game's cell |
| `vertex_initial` | Three raw single encodings: the convex vertex box's initial lower bound (SPEC.md 5.2), copied by the hook |
| `shape_box` | Which box routine the shape's type names, resolved by the hook: `PHYSICS_BODYBOX_SHAPE_CONVEX`, `_BOX`, `_SEGMENT`, or `_OTHER`. Meaningful only when the body's inline bit is clear; ignore it otherwise |
| `flush_to_zero` | 0 for gradual underflow, 1 for the Arm's flush-to-zero. The other float controls have passed the hook's gate (round to nearest, no default NaN) |
| `status_already_set` | The hook supplies `0x9f` on every call: every cumulative IEEE float exception counts as already raised (QC is not among them: see "Float status") |
| `range` | Given a 64-bit guest address and a positive byte length, returns a host pointer to the whole span or a null pointer. The pointer may be unaligned. Guest memory is one flat mapping: within spans that `range` returned, host and guest addresses differ by the same amount |

The host supplies round to nearest, ties to even, with flush-to-zero and denormals-are-zero off and all exceptions masked. Leave the host float control (MXCSR) as it was on return. The game runs this routine on several worker threads: keep no writable state shared between calls.

## Float status

On `DONE`, set `*raised` to `0x08000000` (the saturation flag QC, bit 27 of the Arm's float status) when the call saturates (SPEC.md 6.3), and to zero otherwise. On every decline set it to zero. The hook ORs `*raised` into the guest's float status. Longshot's lift raises none of the cumulative IEEE exception flags (invalid, divide by zero, overflow, underflow, inexact, input denormal) but keeps QC, so the kernel reports no IEEE flag and reports QC exactly. No decline depends on a status flag: the domain of SPEC.md 0.1 already excludes every value that would make flush-to-zero or a NaN matter.

## Memory

Use `range` for every guest access. Guest addresses are full 64-bit values over a 39-bit window: never truncate them. Keep the vertex displacement signed and compute span lengths (12 bytes a vertex) in 64 bits. Check a span before reading it.

The call reads, on the paths where SPEC.md uses them: the body's 192 bytes; motion bytes 48 to 135; record bytes 32 to 35 and 76 to 79; the given box's 32 bytes; state bytes 0 to 87; constants bytes 80 to 103, 336 to 343, 512 to 519 and 640 to 647; for the convex vertex set the shape's bytes 56 to 63 and 104 to 109 and the vertex triples; for the oriented box the shape's bytes 104 to 107 and 128 to 191; for the segment the shape's bytes 56 to 59 and 104 to 107 and the 24 bytes of the end points; in the context the 64-bit words at 1568, 1888 and 1896; the holder's byte at 677; the entry's 64-bit word at 32; the writer's first 64 bits; and each block's 32-bit header when SPEC.md section 8 appends to it. A kernel may ask for a wider span inside one of these objects; it then declines `RANGE` where the narrower read would have succeeded, which is allowed but costs speed.

It writes: body bytes 76 to 79 and 94 to 95 (section 2), 0 to 11, 16 to 27, 32 to 43, 48 to 59 and 64 to 75 (section 3, moving bodies), 148 to 151 (section 6.3), 92 to 93 and 96 to 119 (section 9); and each appended record and its block's header (section 8).

**Overlaps.** Decline `ALIAS` when the body's 192 bytes overlap any other span the call reads (the list above), or when a span the call would write in a stream block (a record or a header) overlaps the body, any span the call reads, or another span it writes. When both streams use the same block, its header is one span, read and written twice in order (SPEC.md section 8); that is not an overlap. The game's own stack frame lies below the caller's stack pointer and holds none of these objects.

A decline leaves every guest byte untouched: check every span, the overlaps and the domain before writing anything. A done call has made every write SPEC.md lists for its path, and no other.

## Answer and decline

Return a value of `enum PhysicsBodyBoxAnswer`:

| Return | Meaning |
|---|---|
| `PHYSICS_BODYBOX_DONE` | Answered: guest memory written exactly as SPEC.md says |
| `PHYSICS_BODYBOX_RANGE` | A span the path reads or writes is unavailable; or the convex vertex set has a negative count, or a positive count with a zero displacement |
| `PHYSICS_BODYBOX_SHAPE` | The shape path is taken and `shape_box` is `_OTHER` |
| `PHYSICS_BODYBOX_CONTEXT` | The call reaches SPEC.md section 8 with a null context |
| `PHYSICS_BODYBOX_FULL` | A block that SPEC.md section 8 appends to has 4048 or more bytes used |
| `PHYSICS_BODYBOX_SWEEP` | SPEC.md 6.2 calls for the continuous sweep |
| `PHYSICS_BODYBOX_ALIAS` | An overlap as above |
| `PHYSICS_BODYBOX_FLOAT` | The call is outside the domain of SPEC.md 0.1; required under flush-to-zero for the class of SPEC.md 0.2 |

Which reason a call gets when it has several is the kernel's choice. A call that ends in SPEC.md section 7 needs no context and no stream block.

**Must answer.** Answer every call that is in the domain of SPEC.md 0.1, whose spans are all available, whose objects do not overlap, whose shape kind is one of the three (or whose inline bit is set), and that needs none of the other declines. This includes empty vertex sets with or without an array, still bodies, bodies whose box is already stored, both streams in one block, vertex arrays that end at the end of a mapped region, and data at any address in the window. A segment whose displacement is zero is the one exception: both an answer by SPEC.md 5.4 and a `SHAPE` decline are accepted. Calls with a value outside the domain may be declined `FLOAT` even where the value would not change the result. Under flush-to-zero a call with a value in the class of SPEC.md 0.2 must be declined, `FLOAT` or another reason that applies to it, even when every byte of an answer would equal the Arm's; a kernel may decline more widely, for example on any product whose operands' exponents could reach the interval.
