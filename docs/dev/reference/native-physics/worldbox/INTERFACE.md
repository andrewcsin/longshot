# World box kernel

Implement `physics_worldbox` in `physics_worldbox.c` with the C ABI in `physics_worldbox.h`. Its arguments describe one call. The C result selects the hook action. The guest result is the box in memory.

| Field | Meaning |
|---|---|
| `shape`, `transform`, `box` | Full-width guest addresses of the oriented shape, body transform and destination. |
| `constants` | Guest address of the physics constants block read by the hook from its shared pointer cell at entry. |
| `stack_top` | 16-byte-aligned guest stack position at entry. The 112 bytes immediately below it are the routine's private workspace. |
| `range`, `writable` | Resolve a complete readable or writable guest byte span, respectively, to a host pointer. A refused span gives a null pointer. Asking for a writable span changes no byte. |
| `flush_to_zero` | Zero for gradual underflow or one for Arm flush-to-zero. |
| `status_already_set` | The hook always supplies the six cumulative status bits set, mask `0x9f`. Set `*raised` to zero on every return. |

The host supplies masked exceptions, gradual underflow and round-to-nearest-even. Preserve the host rounding mode, exception masks and flush controls on return. Host sticky exception bits may change.

## Memory and decisions

The required readable spans are the four radius bytes at shape +104, the 64 local frame bytes at shape +128, the full 80 bytes of the transform, and 16 bytes at constants +80. The shape prefix, the gap after its radius, and the prefix of the constants block may be inaccessible. Some readable words are unused by the mathematics. A full word at the end of the transform and two at the end of the padding must still be accessible.

Require a writable destination of 32 bytes and a writable private frame of 112 bytes. Calculate span endpoints in full width. Each required byte must be within the 39-bit guest window. A span ending exactly at its upper exclusive limit is valid. Do not wrap an offset into the window. The kernel writes only the destination. On a decline every guest byte must still be untouched, including write-then-restore attempts.

Apply these decisions in order.

1. Return `PHYSICS_WORLDBOX_RANGE` if a required span falls outside the window or its resolver refuses it. The hook handles a missing constants pointer cell before calling.
2. Return `PHYSICS_WORLDBOX_ALIAS` when the private frame intersects any required input span or the destination. Other overlaps are supported. Finish reading the inputs and deciding the answer before writing the destination.
3. Return `PHYSICS_WORLDBOX_FLOAT` when flush-to-zero is enabled and a product or an adjusted endpoint has an exact magnitude in `[2^-126 − 2^-150, 2^-126)` (SPEC.md, "Required decline at the smallest single normal"). This decline is required even if the answer's bytes would equal the Arm result. A kernel may decline more widely, for example on any product whose operands' exponents could reach the interval; it must never answer such a call.
4. Return `PHYSICS_WORLDBOX_DONE` for a supported numerical call, with all eight words equal to SPEC.md. For another call outside the required numerical domain, either return the exact answer for the requested float mode or return `PHYSICS_WORLDBOX_FLOAT`.

Both builds must answer a call when the used input numbers are finite normals or signed zero, and each needed sum, difference or product has an exact zero result or rounds to a finite magnitude strictly above the smallest normal of its precision. The adjusted endpoints must convert under both modes to the same single bits, either signed zero or a finite magnitude strictly above the smallest normal single. This requirement includes overlap with the destination, unaligned fields, cancellation and arbitrary bits in unused input words. Exceptional values still require exact semantics wherever the kernel chooses to answer.
