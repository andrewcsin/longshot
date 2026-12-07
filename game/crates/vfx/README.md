# Native particle effects

The engine installs the declared particle sites from `callbacks()`. The `PIECES` table in `src/lib.rs` keeps each implementation's entry points, comparison sites and installation policy together. Setting `HOS_NATIVE_VFX=0` leaves all particle sites translated. The default installs the native paths. `HOS_AB` can select the translated path on each call in that mode.

| Piece | Sites | Work covered |
|---|---|---|
| Creation | `createIndex`, `createEntries` | Placement and entry tables after allocation and before release or completion |
| Velocity | `velocity` | Particle random state, velocity attribute and optional stream bounds |

Gravity (`gravity`: the whole gravity and air-resistance update, including its ordinary power calculation) is
slower (179.51 against 169.23 ns a call, the production hook against `main` @ `fe0f4577d`'s lift), left unwired: its site row is absent, so every call runs translated, as on `main`. Its kernel and callback stay for the crate's
tests and offline checks.

The site names have the `vfx.` prefix. The kernels are built with clang at the game's CPU level (`native-build`). Both creation stretches run on plain x86-64 and x86-64-v3. Every wired piece is installed on every build. Velocity answers where the kernels were built for v3 (it requires AVX2 and FMA), as gravity's callback does; at the target's baseline, as a crate's own tests build them, they decline each call (`isa`) before any guest read, and it runs translated. The closing log gives the answered calls, decline reasons, comparisons, mismatches and outstanding comparisons for each piece. Each thread keeps its own counts and adds them to the totals every 256 calls, so the closing line leaves out each worker's calls since its last 256.

## Callback cost

Installation chooses the native or comparison callback from the launch mode. Native callbacks consult the live A/B value. The
creation and emitter bookkeeping callbacks load only their input registers in native mode, except that the index
callback reads the item list, and where the header is on a page of its own the slots and keys, for the page check under
Reads. Comparisons still capture the whole context and use private output copies.

Native resolvers check the original guest ranges and image bounds with the kernel's pointer interface. The kernels
decline the routines' aliasing cases; their loads need not come in the routines' order (Reads). Check mode reads ahead of the routine: the fields that size its copies and
the copies themselves. Those reads use the guarded `host_sys::mem::copy_out`, which never commits a page, and the call
declines if one cannot be read. The host write watch marks 4 KiB pages, so consecutive output ranges on one page share one
mark after a successful answer. A decline publishes no marks. The creation kernels ask for their destinations before
they know how many records they keep, so an answer marks the table and index pages as sized for the whole list (the
pages the routine cleared, and the index's), also when no key is kept. A mark only makes the renderer collect that page
again: the bytes are the routine's. In check mode no marks are made; a kernel's wider request can miss the copies, so
check mode labels a decline "check store" only when the kernel's own reason is a refused store.

## Reads

**Reads.** On a call it answers, the hook reads guest memory only on pages the game's routine also reads on that call
(or in the game image, which is always committed). It may copy whole spans whose ends the routine reads, so it can
read some bytes the routine skips, but it never touches a page the routine would not, so it cannot commit memory or
fault where the routine would not. Writes match the routine's byte for byte.

Each piece was audited at page level offline: the data pages were made inaccessible around each call, every page the
callback and its kernel touched was recorded, and the set was checked against the pages the game's routine read on the
same case in Unicorn. Velocity, both creation stretches, and the unwired gravity, pemit, ecalc, rows and emission
callbacks read no page outside the routine's on an answered call, at both placements and both float controls.

- **Creation.** The index kernel reads the header's word before it knows whether a key is kept; the routine reads it
  only when one is. Where the word shares no page with the list or its slots and every key is zero, the call is
  declined (`page`). The entry kernel's single span over the owner's table address and counts is refused where the
  address ends a page the counts are not on; the kernel then reads each field as the routine does.
- **Check mode.** Its reads ahead of the routine go through the guarded `copy_out`. The gravity comparison also reads
  the force bytes after the translated routine has written them, on a page that routine has just written.

## Offline timings

The table reports median nanoseconds per call of the enclosing lifted routine. Each cohort ran 25 interleaved rounds
with ordinary worker-FZ inputs on x86-64-v3 and total CPU load below 10%. The on arm called the release Rust callback
through its production engine slot. The emitter-update lift for the live-list trial carried the live-list jump,
comparison and return sites.

| Site | Main | Branch off | Branch on | Verdict |
|---|---:|---:|---:|---|
| `createEntries` | 411.7 | 414.1 | 399.0 | wired |
| `createIndex` | 512.5 | 527.0 | 262.7 | wired |
| `liveList` | 209.9 | 219.4 | 265.8 | slower (265.8 against 209.9), left unwired |
| `gravity` | 220.6 | 218.4 | 177.1 | slower (179.51 against 169.23 ns a call, the production hook against `main` @ `fe0f4577d`'s lift), left unwired |
| `pemit` | 329.3 | 329.4 | not timed | kernel replaced after this run, unwired |
| `velocity` | 291.7 | 297.1 | 170.8 | wired |
| `clocks` | 206.0 | 224.6 | 265.6 | slower (265.6 against 206.0), left unwired |
| `rows1` | 191.5 | 207.0 | 218.3 | slower (218.3 against 191.5), left unwired |
| `rows2` | 197.9 | 200.9 | 223.1 | slower (223.1 against 197.9), left unwired |
| `count` | 45.0 | 49.4 | 114.5 | slower (114.5 against 45.0), left unwired |
| `packet` | 140.1 | 147.8 | 521.4 | slower (521.4 against 140.1), left unwired |
| `reschedule` | 141.4 | 153.9 | 240.2 | slower (240.2 against 141.4), left unwired |
| `advance` | 45.8 | 50.1 | 108.2 | slower (108.2 against 45.8), left unwired |

These columns were measured against `main` before #2235. Gravity's verdict comes from the production-hook timing
against `main` @ `fe0f4577d` (#2235, its lifted float code without the per-operation NaN checks): three interleaved
trials of 28 rounds, the same sign in each, medians per answered call. The unwired kernels and callbacks remain for
offline testing. Their outcome and comparison rows are absent from the site table.

## Particle buffers

The `pemit` kernel comes from a fresh implementer session that had only the amended kit (its spec, interface and
header, and the pass/fail check's output), no earlier kernel. The amendment covers the stock time-channel binding,
whose time word lies in the backing storage that a later copy reads: when those bytes only feed that copy, the call is
answered, and the hook publishes the word before it applies the copy, as the routine does. The kernel returns a
validated plan; the hook resolves every destination before the first store, then stores in the routine's order. The
piece has no site in the table: it stays unwired until it is timed against main's lift.

## Stack residue

Gravity left 280 bytes below its entry stack pointer in all 147 probe cases. The probe found no read before overwrite in 147 runs following the input data or in 588 randomized branch walks. Flipping the residual bytes produced no reproducible change to a later write. For particle buffers, none of the 94 cases wrote a frame byte below the stack pointer at the start of the stretch. The enclosing function's frame already exists there, and its continuation overwrites or discards the stretch's temporaries.

The corrected probe places the caller's frame pointer at its actual distance from the stack pointer at the call. Velocity left residue in all 150 cases. The apparent reader was velocity's caller accessing its own locals, and the corrected probe found no reader. The creation index stretch left residue in 118 of 126 cases and had no observed reader. The entries stretch left residue in 117 of 127 cases. Its two leads came from randomized walks that forced a hash down its long-input branch with a short buffer. Checking the caller showed that it initializes the buffer before hashing it.

The probe sampled up to 40 caller sites and zero-filled unknown memory. It followed each continuation for up to three returns above the caller or one million instructions, ending earlier on a fault or when all residual bytes had been overwritten. A rarer path or a reader beyond that horizon could escape detection. The larger callback comparison exercised deeper creation sort frames. It checked live state at the continuation. The reader search covered the smaller sample above.

## Guest state

The float callbacks check guest FPCR and host MXCSR at the site and pass the guest flush-to-zero bit to the kernel. A game thread's MXCSR follows FPCR.FZ (`LONGSHOT_FP_NATIVE`, `a64_fpn_mxcsr` in `host/hos_thread.c`): the default control word, with FTZ and DAZ set while FZ is. Gravity and velocity take that word, and the default word at either FZ (the switch off): gravity's entry runs its kernel at the default word; velocity, where FZ is set, sets DAZ without FTZ and the other control bits at their default around its arithmetic, and with FZ clear takes the default word only; each puts the caller's control bits back. Their offline proofs enter them at the game thread's word for each case's FZ. Any other word (a rounding mode, an unmasked exception, FTZ or DAZ alone or against FZ) declines (`mxcsr`). The unwired float pieces take the default word only. The interfaces treat the cumulative status flags as already set. The callbacks preserve FPSR, including QC. The integer creation passes accept any FPCR. Gravity verifies the power tables against the licensed library data before ordinary power calls. The other effects read their coefficients from the current guest mapping.

Each kernel checks its inputs and destinations before publication. Stores exclude the entire loaded game image and mark the guest ranges written. The hooked creation and velocity stretches hand back memory and run the original epilogues. Gravity's caller consumes its memory result.

The create-index continuation consumes its owner, table and established frame. The entries continuation consumes its owner and frame. Both preserve the low halves of the eight callee-saved vectors. Index also passes through x28, and entries passes through x26–x28. Pemit reloads those vector halves from the caller's frame. Its remaining live inputs are its list traversal state and frame. The branches at the continuations test fresh conditions. The offline proof perturbs the omitted registers and condition flags at each continuation and compares the returned state and live memory.

## Comparison

With `HOS_NATIVE_VFX=check`, the callback derives possible destinations from the entry inputs and initializes copies of those bytes. The candidate writes into the copies. The game writes into its own memory. For a stretch the callback at its continuation compares those bytes, FPSR and the register state consumed there. For gravity the hook runs the translated routine once with its own entry suppressed and compares at return. That routine's address is build e0f3ccfa's; on a build the table does not place `vfx.gravity` in, the gravity comparison declines (`lift`), and with gravity unwired no table places it. Each mismatch increments the piece's total. The run's first mismatch also logs its first difference. Comparisons are paired by thread, site and guest SP. A return discards unmatched answers from the completed frame and leaves them counted as unpaired.

## Code mods

The builder refuses an ExeFS patch that changes a matched signature, guard or site point. Other patches can apply,
anywhere in a routine, so a wired piece answers only where no patch of the build writes the code its kernel stands in
for (`game/crates/native-hook/README.md`, "Patched code runs translated"): the routine and every routine the kernel
absorbs, `*_CODE` in `src/layout.rs`. Those are creation's sort; and the velocity getters, attribute store, stream writer, random methods, the generator's
import veneer and binding cell and the SDK generator. Each wired piece asks once, on its first call
(`native_hook::Stock`), before it reads guest memory. A patched piece, or a build that does not say (no
`exefs_ranges.txt`), runs translated, in check mode too, and counts the calls as declined ("patched or unknown code").
Allocation, release and generator dispatch still execute in the game.

Velocity asks the same of the 22 fixed basis ranges, which are data: a patch there declines only the world and cone
paths. Other velocity paths read their inputs live. The build records the offsets covered by applied patch files,
including switchable files.

The numerical kernels and their independently written specifications are documented in the [particle kits](../../../docs/dev/reference/native-vfx/README.md). The crate tests use synthetic input on the stand-in host. Offline comparisons use the developer's local image.
