# Emitter bookkeeping interface

Implement `vfx_ecalc` in one file, `vfx_ecalc.c`, using the declaration in `vfx_ecalc.h`. The function answers one pass selected by `call->pass`. Its only guest results are the memory effects in SPEC.md. Other game code runs between the passes.

| Argument field | Meaning |
|---|---|
| `pass` | `ECALC_CLOCKS` or `ECALC_LIVE_LIST` |
| `emitter` | Guest address of the emitter record |
| `step_bits` | Frame step as raw binary32, used by the clock pass |
| `update_flags` | Unsigned 32-bit update flags, used by the live-list pass |
| `fz` | One for flush-to-zero, zero for gradual underflow |
| `read_range` | Resolves a complete readable guest interval to a host pointer |
| `write_range` | Resolves a complete permitted writable guest interval to a host pointer |

Each resolver takes a 64-bit address and 64-bit byte count. A null result refuses the interval. Resolving a range has no guest side effect. Consult the appropriate resolver before access and use the resulting pointer. Ranges may be unaligned. Keep all address and length calculations at full width, including the last accessed byte. Each successful resolution covers a contiguous range of guest bytes. The write resolver also excludes the game image. Each invocation has exclusive access to its working record and list for the duration of the pass.

**Clock pass.** Require readable emitter metadata from offset zero through 0xe7 inclusive. Obtain write permission for the mask and primary clock, and for the secondary clock only when used. The three fields are the only permissible writes.

**Live-list pass.** Require readable emitter metadata from offset zero through 0x977 inclusive. Check the signed counts and active indices as specified. An active scan requires a readable span of `8 * capacity` bytes at the time-table address. It may stop inspecting rows at the first live row. In all cases require write permission for the published count. Require permission for the first index only for an active scan.

The used list span is the longer of the cleared prefix and the prefix through the end of the last index word written, each in bytes. An empty prefix has length zero. Resolve a nonempty used list span for writing. The used list span must be disjoint from the emitter metadata and, for an active scan, from the full time table. The active time table must also be disjoint from the emitter metadata. Adjacent ranges are disjoint. Regard a zero-length interval as empty even when its address is zero or equals another address. Apply these constraints before changing guest data. A clear prefix overlapping protected inputs can be declined immediately.

**Answer.** Return one and set `*reason` to `ECALC_DONE` after the pass has made exactly the specified writes. Return zero on a decline and leave every guest byte as it was on entry, including earlier destinations if a later validation fails. Set the reason as follows. When several preconditions fail, any applicable reason is sufficient.

| Reason | Condition |
|---|---|
| `ECALC_RANGE` | Required readable interval refused |
| `ECALC_STORE` | Required writable interval refused |
| `ECALC_RING` | Negative clear count, or active scan with either endpoint outside the ring |
| `ECALC_ALIAS` | A required separation fails |

All values, including NaNs, are supported under the specified float modes. The caller enforces round-to-nearest, default NaN disabled, traps disabled and the default control settings apart from optional flushing. As in Longshot's cloth kernel, the constant cumulative status input is all six flags set. There is no status argument or result. The caller retains its guest status word. The host enters with round-to-nearest, masked exceptions and both host flushing modes off. Preserve its float-control and sticky status bits on return.

Build as GNU C11 with `-O2 -ffp-contract=off -fno-strict-aliasing -Wall -Wextra -Werror` for plain x86-64 and x86-64-v3. The candidate may include the supplied header, C standard headers and x86 intrinsics. The same source must answer the supported inputs on both builds. Keep the kernel reentrant across worker threads.
