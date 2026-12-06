# Native particle effects

The engine installs the particle hooks from `callbacks()`. The `PIECES` table in `src/lib.rs` keeps each piece's entry points, comparison sites and installation policy together. Setting `HOS_NATIVE_VFX=0` leaves all particle sites translated. The default installs the native paths. `HOS_AB` can select the translated path on each call in that mode.

| Piece | Sites | Work covered |
|---|---|---|
| Gravity | `gravity` | Whole gravity and air-resistance update, including its ordinary power calculation |
| Particle buffers | `pemit` | Buffer updates, marks and draw constants before module dispatch |
| Emitter bookkeeping | `clocks`, `liveList` | Emitter clocks and published particle list |
| Emitter rotation | `rows1`, `rows2` | Two alternative rotation-row blocks in the same update as the bookkeeping |
| Creation | `createIndex`, `createEntries` | Placement and entry tables after allocation and before release or completion |
| Velocity | `velocity` | Particle random state, velocity attribute and optional stream bounds |
| Emission | `count`, `packet`, `reschedule`, `advance` | Particle count, submission packet, interval and elapsed time |

The site names have the `vfx.` prefix. Emitter bookkeeping and both creation stretches run on plain x86-64 and x86-64-v3. Both creation stretches measured faster than the lift on each target. Gravity, particle buffers, rotation, emission and velocity install on v3. Velocity requires AVX2 and FMA. The closing log gives the answered calls, decline reasons, comparisons, mismatches and outstanding comparisons for each piece.

## Stack residue

Gravity left 280 bytes below its entry stack pointer in all 147 probe cases. The probe found no read before overwrite in 147 runs following the input data or in 588 randomized branch walks. Flipping the residual bytes produced no reproducible change to a later write. For particle buffers, none of the 94 cases wrote a frame byte below the stack pointer at the start of the stretch. The enclosing function's frame already exists there, and its continuation overwrites or discards the stretch's temporaries.

The corrected probe places the caller's frame pointer at its actual distance from the stack pointer at the call. Velocity left residue in all 150 cases. The apparent reader was velocity's caller accessing its own locals, and the corrected probe found no reader. The creation index stretch left residue in 118 of 126 cases and had no observed reader. The entries stretch left residue in 117 of 127 cases. Its two leads came from randomized walks that forced a hash down its long-input branch with a short buffer. Checking the caller showed that it initializes the buffer before hashing it.

The probe sampled up to 40 caller sites and zero-filled unknown memory. It followed each continuation for up to three returns above the caller or one million instructions, ending earlier on a fault or when all residual bytes had been overwritten. A rarer path or a reader beyond that horizon could escape detection. The larger callback comparison exercised deeper creation sort frames. It checked live state at the continuation. The reader search covered the smaller sample above.

## Guest state

The float callbacks check FPCR at the site and pass its flush-to-zero bit to the kernel. The interfaces treat the cumulative status flags as already set. The callbacks preserve FPSR, including QC. The integer creation passes accept any FPCR. Gravity verifies the power tables against the licensed library data before ordinary power calls. The other effects read their coefficients from the current guest mapping.

Each kernel checks its inputs and destinations before publication. Stores exclude the entire loaded game image and mark the guest ranges written. The emission count supplies the count, step, carry and increment to the continuation. The packet supplies the three submission arguments. The other stretches hand back memory. The original epilogues run for every stretch. Gravity's caller consumes its memory result.

The create-index continuation consumes its owner, table and established frame. The entries continuation consumes its owner and frame. Both preserve the low halves of the eight callee-saved vectors. Index also passes through x28, and entries passes through x26–x28. Pemit reloads those vector halves from the caller's frame. Its remaining live inputs are its list traversal state and frame. The branches at the continuations test fresh conditions. The offline proof perturbs the omitted registers and condition flags at each continuation and compares the returned state and live memory.

## Comparison

With `HOS_NATIVE_VFX=check`, the callback derives possible destinations from the entry inputs and initializes copies of those bytes. The candidate writes into the copies. The game writes into its own memory. For a stretch the callback at its continuation compares those bytes, FPSR and the register state consumed there. The two rotation paths share a comparison, as do the two clock-advance paths in emission. For gravity the hook runs the translated routine once with its own entry suppressed and compares at return. Each mismatch increments the piece's total and logs its first difference. Comparisons are paired by thread, site and guest SP. A return discards unmatched answers from the completed frame and leaves them counted as unpaired.

## Code mods

The builder refuses an ExeFS patch that changes a matched signature, guard or site point. Other patches can apply. A native answer bypasses modified code inside the replaced stretch and any callee work the kernel absorbs. This includes the gravity getters and power helpers, the particle-buffer getters and copies, the live-list zero fill, creation's sort, the emission interval getter, and the velocity getters, attribute writer and random methods. `HOS_NATIVE_VFX=0` runs the patched translated routines. Allocation, release, generator dispatch and particle submission still execute in the game.

Velocity queries the host for ExeFS patch coverage of the 22 fixed basis ranges. Unknown coverage or any intersection declines the world and cone paths. The build records the offsets covered by applied patch files, including switchable files, in its patch list. Other velocity paths read their inputs live.

The numerical kernels and their independently written specifications are documented in the [particle kits](../../../docs/dev/reference/native-vfx/README.md). The crate tests use synthetic input on the stand-in host. Offline comparisons use the developer's local image.
