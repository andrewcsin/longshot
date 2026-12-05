# Triangle set-up kernel

Implement `physics_triangle` in `physics_triangle.c` with the C ABI in `physics_triangle.h`. Its arguments describe one call. The C result selects the hook action. The guest results are the memory writes of SPEC.md and the shape's address, which the hook returns to the game on an answered call.

| Field | Meaning |
|---|---|
| `work`, `shape` | Full-width guest addresses of the collision work buffer and the triangle shape. |
| `unit` | Guest address of the unit pair (two singles). |
| `range`, `writable` | Resolve a complete readable or writable guest byte span, respectively, to a host pointer. A refused span gives a null pointer. A writable span is also readable. Asking for a span changes no byte. |
| `flush_to_zero` | Zero for gradual underflow or one for Arm flush-to-zero. |
| `status_already_set` | The hook always supplies the six cumulative status bits set, mask `0x9f`. Set `*raised` to zero on every return. |

The host supplies masked exceptions, gradual underflow and round-to-nearest-even. Preserve the host rounding mode, exception masks and flush controls on return. Host sticky exception bits may change.

## Memory

The spans a call needs, each with its length in bytes:

| Span | Start | Length | Access |
|---|---|---|---|
| Work fields | `work` + 2384 | 62 | readable |
| Shape fields | `shape` + 26 | 82 | readable and writable |
| Unit pair | `unit` | 8 | readable |
| Vertex array | its address | 48 | writable |
| Plane array | its address | 64 | writable |
| Marks | mark array + 3 | 5 | writable |

The shape span holds the three displacements and the four fields the call writes; the bytes between them are not used, and the bytes of the shape before offset 26 may be inaccessible. The first three bytes of the mark array may be inaccessible. A kernel may ask for the unit pair on every call.

Calculate span endpoints in full width. Each required byte must lie in the 39-bit guest window: a span is valid when its start is below 2^39 and its end, start plus length, is at most 2^39. A span ending exactly at 2^39 is valid. Do not wrap an address into the window. The kernel writes only the vertex array, the plane array, the two mark bytes and the four written shape fields. On a decline every guest byte must be untouched, including write-then-restore attempts.

**Overlap.** The written spans are the vertex array (48 bytes), the plane array (64), the marks (5 bytes from mark array + 3), and the shape's flags (2 bytes at `shape` + 26), tag (8 at + 48), count (4 at + 60) and extra word (4 at + 104). The read spans are the work fields (62 bytes from `work` + 2384), the three displacement fields (4 bytes each at `shape` + 56, + 64 and + 80) and the unit pair (8). A call overlaps when two written spans intersect, or a written span intersects a read span. The shape's own fields never intersect one another.

## Decisions

Apply these decisions in order.

1. Return `PHYSICS_TRIANGLE_RANGE` if a span falls outside the window or its resolver refuses it, or if a displacement is zero (no array).
2. For an overlapping call, either return the exact result of SPEC.md's ordered effects or return `PHYSICS_TRIANGLE_ALIAS`.
3. Under flush-to-zero, decline a call in which an operation of SPEC.md's "Required decline at the smallest single normal" has an exact magnitude in `[2^-126 − 2^-150, 2^-126)`: return `PHYSICS_TRIANGLE_FLOAT`, or `PHYSICS_TRIANGLE_ALIAS` for an overlapping call. Never answer such a call, even when every byte would equal the Arm result. A kernel may decline more widely, for example on any product whose operands' exponents could reach the interval.
4. Return `PHYSICS_TRIANGLE_DONE` for a supported numerical call, with every byte equal to SPEC.md. For a call outside the required numerical domain, either return the exact answer for the requested float mode or return `PHYSICS_TRIANGLE_FLOAT`.

Both builds must answer a call that passes the range decision, does not overlap, is not in the decline of decision 3, and lies in the required numerical domain: each of these values is zero or finite with magnitude at least 2^-125:

- the nine coordinates of **A**, **B** and **C**;
- the six edge components, the six products of the normal, the three normal components, the three squares, the partial sum and **L**;
- when **L** is scaled: **k0**, **k1**, the root and both inverses;
- the three products with **A**, the inner sum and **dot**, and the four plane words.

**D**, the copied words and the bits of unused fields may hold any value in a required call. This requirement includes unaligned fields, cancellation, degenerate faces (a zero normal) and quads as well as triangles. Exceptional values still require exact semantics wherever the kernel chooses to answer.
