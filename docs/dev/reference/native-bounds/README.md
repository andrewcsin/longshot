# Native model bounds

Two entry hooks compute a model's bounds from the same inputs as the translated routines; only the model box is wired (see [Wired pieces](#wired-pieces)). Each routine returns through memory. The entry hooks preserve caller-visible registers and FPSR. The model box saves its caller’s register frame. Populated models also leave the final mesh data and, when a bone was transformed, both four-lane corners in the working stack. The model box includes the work of putting a mesh box under a matrix. The standalone matrix routine still runs translated.

| Piece | Output | Provenance |
|---|---|---|
| `bounds.modelBox` | Six coordinates, caller saves, last mesh data and last transformed corners. | Codex session `01a2484a-ee69-7603-9420-e2684358d2b9` implemented the stack-residue kit. Session `01a24920-eba1-79a1-b113-0cc04857d94d` optimized that kernel from the same kit. Exact gate `boxspeed-fresh-astra-1` passed 8/8. [Spec](box/SPEC.md) · [Interface](box/INTERFACE.md) · [Original brief](box/BRIEF.md) · [Speed pass brief](box/SPEED-BRIEF.md) |
| `bounds.boundingSphere` (unwired) | Centre and radius, caller saves and the last individual projection for a multi-sphere call. A whole-record replacement copies twelve incoming stack bytes. | Opus session `p1-kit-bsphere` wrote the original kit. A separate Codex session, `01a24855-f338-7410-ab7d-9ef4ec17557d`, implemented the amended kit. Exact gate `bsphere-fresh-sol-1`. [Hookshot](https://github.com/NotRexed/Hookshot) (NotRexed) and Sacrappy’s HeyListen had an earlier native version. Nothing was taken from either: the kernel was written from the kit linked here. [Spec](bsphere/SPEC.md) · [Interface](bsphere/INTERFACE.md) · [Brief](bsphere/BRIEF.md) |
| Sphere merge (unwired) | A containing sphere copied whole, or a merged centre and radius. Overlapping records retain the routine's copy order. | Separate kit-writing and implementation sessions in November. The surviving work notes identify the bounds session by name. Individual session IDs for that run and for the original model-box kit are unavailable. [Spec](sphere/SPEC.md) · [Interface](sphere/INTERFACE.md) · [Brief](sphere/BRIEF.md) |
| `bounds.rotation` (unwired) | Relative rotation axis and exit, with the absolute scalar on the arc-cosine path. | Codex session `01a248d2-57f3-7c03-b2de-c651d7393fd3` implemented the corrected kit, which supplies the threshold at run time. The November kit writer’s session ID is unavailable. Exact gate `rot-fresh-astra-1` passed 4/4. [Spec](rot/SPEC.md) · [Interface](rot/INTERFACE.md) · [Brief](rot/BRIEF.md) |

The implementers received behavioural kits and pass/fail feedback. The original model-box implementer received this [box spec](box/SPEC-as-given.md) and [interface](box/INTERFACE-as-given.md). Its kernel passed the clarified fourth-lane FZ boundary in gate `box-fresh-astra-1b`. The speed pass received that kernel and the current kit. The [bounding-sphere spec](bsphere/SPEC-as-given.md) and [interface](bsphere/INTERFACE-as-given.md) match its current kit. On 2026-12-07 the model box gained a required decline, `BOUNDS_BOX_NAN` ([interface](box/INTERFACE.md)): since #2235 (`LONGSHOT_FP_NATIVE`) main's lift gives x86's NaN bits where an operation makes a NaN, so a call that leaves such a NaN in its output box, its last mesh box or its last corners runs translated. The decline was added to the kernel directly; it only narrows which calls are answered. Its offline proof decides from Unicorn's own runs whether the routine computes a NaN into a word it leaves (a rerun with FPCR.DN set) and requires a decline there. The briefs use portable names for local paths. Checks against a developer's own dump stay local. The repository tests use synthetic inputs and the stand-in host.

## Wired pieces

Since `main` @ `fe0f4577d` (#2235, `LONGSHOT_FP_NATIVE`) main's lifted float code is much faster. The production-hook timing of 2026-12-07 (main's object against the release callback with the float-control guard, every side at the game thread's MXCSR for the case's FZ, three interleaved trials of 28 rounds on one core, the same sign in every trial; medians) decides:

| Piece | Decision |
|---|---|
| Model box | Wired |
| Bounding sphere | slower (435.57 against 427.22 ns a call, the production hook against `main` @ `fe0f4577d`'s lift), left unwired |
| Rotation | slower (308.43 against 232.30 ns a call, the production hook against `main` @ `fe0f4577d`'s lift), left unwired |
| Sphere merge | slower (67.92 against 19.61, the guarded hook against the pinned main before #2235), left unwired |

An unwired piece's sites are out of `game/sites/sites.toml`, so the lift places nothing there and the game runs its translated code, as on `main`. Bounding sphere's and rotation's kernels, callbacks and tests stay in the crate; sphere merge's callback and kernel source were dropped earlier.

## Callers and checks

The two sphere routines each have eight direct calls in four functions. No caller consumes a scratch value or the condition flags produced by either routine. On paths that carry the first argument through a caller's own return, the hook preserves it. The model-box caller uses its output box. Empty-model calls preserve the first argument. On populated calls that register is scratch. Other virtual calls at the same slot that consume a scalar result have a different interface.

`HOS_NATIVE_BOUNDS=0` leaves every callback uninstalled. The default enables model box; bounding sphere and transform-history rotation are unwired (above) and run translated in every mode. A decline leaves the original inputs in place and resumes translation. At a whole-function entry, `check` computes a private answer and runs the translated function on the real context. It compares the output, every byte of the working area below the stack top (0x300 bytes for model box, 144 for bounding sphere), preserved argument registers, callee-saved registers and FPSR. When check mode cannot copy the whole area, it compares only the predicted groups. Its copies use `host_sys::mem::copy_out`, which commits no page, and bytes it cannot copy are not compared. It logs each difference and keeps the translated answer. The A/B reader can switch the native path off between calls. The final counters include workers that exited before shutdown.

Each call uses the guest FPCR with FZ in either state. As with cloth, the lift leaves cumulative FPSR flags unchanged. Where the model-box interface takes incoming flags, the hook supplies all cumulative flags already set. The sphere kernels have no status result.

The offline Rust-callback proof uses the kit generators and Unicorn, including selected bone matrices and 64-bit guest addresses. It compares the full observable result for answered calls and checks the original state on declines. Run `cargo test -p bounds` for the game-free hook and planted-fault tests, and `cargo test -p sites` for table ownership.

### Model-box measurements

Before guarded reads, median nanoseconds per whole-model call through the production hook, compared with pinned main (`7bc53f841323`).

| Offline input set | Pinned main | Previous hook | Speed pass |
|---|---:|---:|---:|
| 64 ordinary kit models, four meshes with 16 bones each, FZ on | 2,720 | 453 | 394 |
| 2,000 mixed replay models | 2,144 | 22,966 | 16,720 |

All 64 kit models stayed on the vector path. Of 1,901 answered replay models, 953 contained meshes whose inputs fell outside the kernel’s certified numeric range. It recomputed 40,747 of 81,244 transforms using exact software arithmetic. All 99 declines were for overlapping memory. That version accessed the guest window directly.

The fourth matrix lane alone triggered the extra work on 649 models. In 648 of them, the offending values were nonzero magnitudes below `2^-54`. Changing only the out-of-range fourth lanes in copies of those 649 models brought the native time from 32.7 µs to 0.54 µs per call. On real inputs the original lane contributes to the four-lane corners left on the stack.

Across two seeds, both placements and both FZ settings, the real hook answered 131,498 of 160,000 cases. Every answer matched Unicorn, including all 768 bytes below the entry stack pointer. Declines preserved the incoming state.

### Transform-history rotation

The implementer received the [rotation spec](rot/SPEC-as-given.md) and [interface](rot/INTERFACE-as-given.md). The reference spec presents the same fused chains as nested expressions in their original evaluation order.

The fresh callback passed 162,048 Unicorn cases across seeds 11 and 31, both guest arena placements and both FZ settings. It answered 147,394 natural cases and all 2,048 constructed zero-angle cases. Both exits matched through the enclosing return. All 4,096 bytes below the incoming stack pointer matched at the exit in every answered case. Check mode detected the planted upper-lane fault.

Before guarded reads, the installed Rust callback took 115.74 ns per call against 164.04 ns for the pinned main lift on 1,965 moving or still rotations. Each side ran for 51 interleaved rounds in each of three runs on the same core. The numbers are the medians of those three medians. The PC was busy. The extracted lift also pays for loading and saving its boundary state.

### Guarded hook measurements

The table gives median nanoseconds per ordinary call across three runs pinned to one core, against the pinned main before #2235 ([Wired pieces](#wired-pieces) has the decisions since). Each run interleaved main, the disabled branch site and the installed callback for 41 rounds, with 32 repetitions per input. Every retained timing interval had total CPU below 10%. The four inventories contained 64 model boxes, 320 bounding spheres, 320 whole rotation continuations and 1,000 merges. Every case answered once and agreed with main.

| Piece | Main | Off | Earlier direct reads | Earlier guarded reads | Batched guarded reads | Decision |
|---|---:|---:|---:|---:|---:|---|
| Model box | 2,737.48 | 2,824.74 | 403.62 | 1,314.23 | 896.41 | Enabled |
| Bounding sphere | 825.40 | 820.48 | 346.31 | 655.21 | 486.13 | Enabled then; unwired since #2235 |
| Rotation through return | 404.16 | 418.17 | 395.64 | 623.74 | 398.90 | Enabled then; unwired since #2235 |
| Sphere merge | 19.61 | 19.85 | 48.52 | 70.51 | 67.92 | slower (67.92 against 19.61), left unwired |

The earlier entry kernels followed pointers from `host_sys::mem::kernel_window`, since removed. Rust field loads used `native_hook::mem::span`. The checks established window bounds. The guarded hooks copy their inputs into private buffers with `native_hook::mem::hook_read` instead. That is also a plain copy, with no lock and no probe, and it fails only outside the guest window or below `0x100000`. On Windows a reserved page it touches is committed, as the lifted load would commit it. So the hooks copy only spans whose ends the routine reads: every page they touch is one the routine reads on that call, though a span can include bytes the routine skips (the [crate's README](../../../../game/crates/bounds/README.md#guarded-production-hooks) gives the audit). Check-mode snapshots use `copy_out`, which commits nothing. Linux and Web hosts map the whole guest window.

The callbacks retain their installation-time dispatch, per-call FPCR and patch gates, and per-worker counters. They use fresh guest snapshots for each call. The model's synthetic pointer table can be reused when its size is unchanged. All guest links and values are read again. The C kernels are unchanged.

The real-hook comparisons used seeds 11 and 31, both heap placements and both FZ settings. Model box answered 131,498 of 160,000 cases, bounding sphere answered 119,990 of 160,000, and rotation answered 147,394 of 160,000. Rotation also answered 2,048 constructed zero-angle cases. All answers matched Unicorn and check mode, including 768, 256 and 4,096 bytes of working stack respectively. Both rotation continuations matched at the enclosing return.

### In the game

The in-game check run (2026-12-06), with all three pieces wired, merged every native area and set every switch to `check`. It ran in child Market and child Kakariko, a few minutes each, with 0 mismatches. The CPU A/B at a 60 fps cap, with process CPU split by side, measured bounds at +0.17%. That is within the A/A noise of about ±1%. The game shows no measurable gain or loss from bounds. The offline tables above give medians only, without their spreads. Rotation's offline margin is 1.3% (398.90 against 404.16 ns).

With `HOS_NATIVE_BOUNDS=0`, the branch's sites still cost time in the offline runs: 87.26 ns per model box (2,824.74 against 2,737.48) and 14.01 ns per rotation (418.17 against 404.16). Bounding sphere's was within 5 ns of main. The unwired pieces' sites have since left the table and cost nothing.
