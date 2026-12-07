# Native animation: seven pieces of the skeletal animation

The game's skeletal animation (NintendoWare g3d's, under every animated model: the player, the townspeople, the
enemies) runs one piece on host kernels behind `HOS_NATIVE_ANIMATION`, the bone matrices. The two additive blends, the
rotation rows, the curves, the palette and the world matrices have kernels and hooks but are unwired: each is slower
than `main`'s lift (below, "Unwired").
The kernels were written from behavioural specs, and each hook hands back only what is read after it.
This page says how the kernels were made, how they are hooked, what was proven, and how to test a change. The kernels
are `game/crates/animation/kernels/anim_*.c`, C compiled into the game's Rust by the crate's `build.rs`; the hooks are
the Rust of `game/crates/animation/src/` (`lib.rs`'s top comment is the short version).

## The pieces

| Piece (folder) | Game routine | Site | What the hook hands back |
|---|---|---|---|
| Additive blend of one bone, rotation as three angles (`rotations`) | f_814f6c60, whole | unwired | the bone's blended record (its first 0x48 bytes) |
| The same blend, rotation a quaternion or three angles (`rotations`) | f_814f7080, whole | unwired | the same |
| A bone's rotation as its local matrix's three rows (`rotations`) | f_814f5430, whole | unwired | the 48 bytes of rows, x0 = 1 |
| One bone's curves at a frame (`curves`) | f_814f0620, whole | unwired | each curve's cache record (where it changes) and value |
| A model's skinning matrix palette (`palette`) | the two loops of f_81500200 | unwired | the palette, x10 |
| The bones' world matrices (`world`) | f_81501180, whole | unwired | the world matrices of the bones given |
| The bones' records to local matrices (`bones`) | f_814f9460, whole | `animation.bones` (entry, can return) | the output records |

These routines run on the game's worker threads (the animation stage and the NPC jobs). The unwired pieces and any
call the bone matrices' kernel declines run lifted.

## Unwired

Since `main` @ `fe0f4577d` took #2235 (`LONGSHOT_FP_NATIVE`) its lifted float code is two to five times faster. The
offline bench (`main`'s own object of the routine against the kernel, 2,000 kit cases, 51 interleaved rounds, median
ns a call, before the hook's own cost and the float-control guard):

- the blend: slower (38.10 against 16.52 ns a call, the kernel alone against `main` @ `fe0f4577d`'s lift, offline
  bench), left unwired;
- the blend with a quaternion: slower (28.64 against 19.67 ns a call, the kernel alone against `main` @
  `fe0f4577d`'s lift, offline bench), left unwired;
- the curves: slower (275.30 against 267.24 ns a call, the kernel alone against `main` @ `fe0f4577d`'s lift, offline
  bench), left unwired;
- the world matrices: slower (596.74 against 488.31 ns a call, the kernel alone against `main` @ `fe0f4577d`'s lift,
  offline bench), left unwired.

In that bench the rotation rows' kernel alone is faster (29.91 against 44.78 ns a call). The production-hook timing
(`main`'s object against the release callback with the float-control guard, every arm at the game thread's MXCSR for
the case's FZ; three interleaved trials of 28 rounds, the same sign in every trial; median ns per answered call):

- the rotation rows: slower (51.20 against 41.92 ns a call, the production hook against `main` @ `fe0f4577d`'s lift),
  left unwired;
- the palette: slower (297.57 against 97.07 ns a call, the production hook against `main` @ `fe0f4577d`'s lift), left
  unwired.

The bone matrices stay wired. An unwired piece has no site and no callback: the game runs its translated code, as on `main`. Its kernel, its hook and their
tests stay in the crate, the tests calling the hook directly.

## What a hook hands back

The rule, from the review of #2036: memory, the return value and the callee-saved registers are what a caller can see.
A hook writes those and what the rest of its own routine reads, and no other register and no flags.

- **The whole functions' hooks** (wired: the bone matrices alone; the unwired ones' hooks alike) store what the
  routine stores, in its order, and set x0 where the routine returns a value (the rotation rows' 1; the others return
  nothing, and the world matrices never write x0). A range the answer writes must be accepted by the hook's `store`
  resolver (in the guest window, no byte in the game's loaded image) or the call is declined before anything is
  written.
- Everything else a routine leaves (its scratch registers, the flags) is dead at its return. How that was found: every
  call site of each routine (its direct calls and tail branches, and the data words that hold its entry: the g3d tables
  it is reached through), then a data-flow walk over the game's code from each return, both ways at each branch, up
  through the callers' own returns to their callers (one to three levels), each register a routine may leave otherwise
  marked: no read of one before a write. The blends: their four direct callers (f_814f59a0, f_814f5a60, f_814f63a0,
  f_814f64a0, which the g3d blend tables reach from f_802c83c0's tail jump, called from f_802c6ac0 and f_802c7420) and
  f_814f9000's three calls through the blend table. The rotation rows: the two calls through the converter slot, in
  f_802c8520 and f_814f5000. The curves: their twelve calls in f_814f3500, f_814f3620, f_814f3900 and f_814f3d80, and
  those routines' callers through the calc table (f_802c73c0, then f_802c6ac0 and f_802c7420). The world and bone
  matrices: their kits' port notes found the same by the same method (f_81501180 is a tail branch of f_81500960, reached
  from f_802ca820, f_802ce300 and f_802cf7f0; f_814f9460 a tail branch of f_802c8380, called from f_802c6ac0 and
  f_802c7420). At a later call an argument register not written since the return is not that call's argument (each
  callee reads only the arguments its caller sets).
- **The palette's loops** are entered just after the call that returns the palette's buffer, nothing done. The hook
  binds the model object (x19) and the buffer (x0) to the kernel's call; the kernel computes every matrix of the
  palette into a buffer of the thread's, and the hook stores them at the palette's buffer. After the loops f_81500200
  reads one value they leave: x10, the model's index (w20) sign-extended, which every way through the loops sets and
  which the hook sets. The other registers the loops write are written again before they are read, or reach the
  routine's return unread (its callers, through the thunk f_8002a5a0 from three places, write them first).

**Reads.** On a call it answers, the hook reads guest memory only on pages the game's routine also reads on that call
(or in the game image, which is always committed). It may copy whole spans whose ends the routine reads, so it can
read some bytes the routine skips, but it never touches a page the routine would not, so it cannot commit memory or
fault where the routine would not. Writes match the routine's byte for byte. The bone matrices' hook copies its
inputs in three spans in the usual call (the header's two words, the weights through the last, the output records'
header words), and reads bytes between them that the routine skips; an audit against the routine in Unicorn found
every page they touch read by the routine on that call. The rotation rows' hook reads only bytes the routine reads,
audited the same way. The crate's README says how each hook reads.

## The hooks are hook sites

[hooks.md](../hooks.md) defines the forms. The one `animation.*` row of `game/sites/sites.toml`, `animation.bones`,
says what it is and where it is in the supported build.

- The wired whole function is an `entry` site that can return. Its signature is a short unique run of the routine's
  words (two) at a read of an argument its callback binds; its guard is its read of the output records. Three words
  in all.
- The callback is installed only in the game build whose addresses `layout.rs` names (e0f3ccfa): the row could place
  the routine in another build, but the hook's addresses are that build's. With `HOS_NATIVE_ANIMATION=0` no animation
  callback is installed: the site costs a flag's load.
- The unwired pieces' rows are gone from the table. As they were: the rotation rows an `entry` site (signature and
  guards at its reads of the two coefficient cells and its first store of the rows), `animation.palette` a `jump` just
  after the call that returns the palette's buffer, to the loops' way out, and `animation.paletteEnd`, a `before` site
  at the way out, check mode's compare of the palette.

A code mod and these sites: the crate's README.

## The float status

As the cloth's: the kernels run behind the float-mode gate (FPCR at its default but FZ), FZ as the guest thread has it
(the world and bone kernels take it; the other specs decline every call whose bits it could change). The lift computes
the game's floats with none of FPSR's cumulative flags raised (`builder/crates/sem/src/fp.rs`), so the kernels'
interfaces tell them every flag is set already: they report none, and FPSR is left as it was. (The specs of the
blends, the rows, the curves and the palette say the caller calls them only with FPSR's "inexact" already set: that is
this, and nothing they compute reads FPSR.) Check mode compares FPSR against the lifted code's (both unchanged).

## How the kernels were made

Five kits, one a kernel file. A kit is `SPEC.md` (what the routine computes: the data, every case, every formula, the
order of the float operations where the bits depend on it; no instruction names, registers, addresses or branch
layout), `INTERFACE.md` and a header (arguments and results by meaning, no register of the game's), and a pass / fail
check that runs the game's own routine from the user's dump under Unicorn (its `HARNESS.md` and `check.py`, not in the
repository: they need the game).

- The kits of the blends and the rotation rows (`rotations`), the curves and the palette were written in November by
  the animation session (Claude Opus), which had read the routines and written kernels for them before; they were
  cleaned in December (everything about an earlier kernel taken out), and those earlier kernels are gone. The world
  and bone matrices' kits were written on 2026-12-05 by Opus agents of the project's run, each from the routine alone,
  and reviewed by a second model (Grok). The session ids of the kit writers were not recorded.
- Each kernel was then written on 2026-12-05 by a separate, fresh run given only its kit (`SPEC.md`, `INTERFACE.md`,
  the header, the check's description) and the check's output: pass or fail, and for a mismatch the case's inputs, the
  expected bytes and the kernel's, the same feedback the cloth's kernels were written with (#2036). It was given no
  game code, no dump, no earlier kernel. `BRIEF.md` in each folder is the prompt it received.
- The curves' kit as first given told the kernel's writer how many read ranges a reference implementation keeps, an
  implementation's detail, not the routine's, and that first kernel took the same capacity. The detail was taken out
  of the kit, the first kernel retired, and the curves kernel written again on 2026-12-05 by a second fresh run that
  saw only the corrected kit (`curves/SPEC.md` and `INTERFACE.md` as they stand, so the folder has no as-given copy).
- The world kit was amended on 2026-12-05 after a review found a class where the lift and the Arm differ: under
  flush-to-zero the Arm flushes an operation whose exact value lies below the smallest normal, the lift rounds first
  and flushes only a subnormal result (`builder/crates/sem/src/fp.rs`), so an exact value in [2^-126 - 2^-150, 2^-126)
  gives zero on the Arm and 2^-126 in the lift (a copied parent column of 2^-126 times a scale of 1 - 2^-24). The hook
  must give the lift's bytes, so the kit now declines that class (`world/SPEC.md` 0.5, `ANIM_WORLD_NARROW`). The first
  world kernel was retired, and so was an amendment of it: that run was given the first kernel along with the amended
  kit, which the project's rules forbid (a kernel's writer sees the kit and the check's output only). The kernel in the
  crate was written by a fresh run from the amended kit alone (`world/BRIEF.md`) and passed its check; the folder's
  `SPEC.md` is the kit as that run saw it, and `INTERFACE-as-given.md` its interface.
- On 2026-12-07 the world interface gained a required decline, `ANIM_WORLD_NAN`: since #2235 (`LONGSHOT_FP_NATIVE`)
  main's lift gives x86's NaN bits where an operation makes a NaN, not the Arm's that SPEC.md 0.3 describes, so a call
  in which an operation gives a NaN must run lifted. The decline was added to the crate's kernel directly (it only
  narrows which calls are answered, and every other path of the kernel is as written), and proven offline against the
  game's routine in Unicorn, which decides from its own runs whether the routine computes a NaN into the matrices it
  writes (a rerun with FPCR.DN set) and requires a decline there.
- Each other folder holds the kit as it stands (`SPEC.md`, `INTERFACE.md`) and, beside it, the wording the kernel's
  writer was given (`SPEC-as-given.md`, `INTERFACE-as-given.md`). After those kernels were written, spec reviews
  clarified their kits' wording on 2026-12-05 (and the headers' comments, in the kits; the crate keeps the headers the
  kernels were built with, whose declarations are the same). The rotations' check also gained a case it had missed (both
  of the angle path's cosine folds on one angle, where the game flips the sign once); the kernel passes it. Those edits
  change no behaviour: the kernels pass their kits' checks under either wording.

| Folder | Kernel | Run (model) | Session |
|---|---|---|---|
| `rotations` | `anim_rotations.c` | `2026-12-05_071838_codex_anim-a-astra-e5a7113c` (Codex, gpt-6.2-astra) | `01a2465b-4e87-7851-a05f-0d11d22ec980` |
| `curves` | `anim_curves.c` | `2026-12-05_112702_codex_anim-b-2-sol-d19e58db` (Codex, gpt-6.2-sol) | `01a2473e-b6dd-76a2-a32c-3607ab3f74da` |
| `palette` | `anim_palette.c` | `2026-12-05_084726_codex_anim-c-sol-1e39916f` (Codex, gpt-6.2-sol) | `01a246ac-99c6-7352-aa22-3ab29ec457c1` |
| `world` | `anim_world.c` | `2026-12-05_162955_codex_world-fresh-astra-ced550ef` (Codex, gpt-6.2-astra) | `01a24854-0687-7d62-b77a-cc7f8da0548b` |
| `bones` | `anim_bones.c` | `2026-12-05_093205_codex_bones-sol-9a6a2dda` (Codex, gpt-6.2-sol) | `01a246d5-7ba9-7a62-a066-232f8fa5d77f` |

Each took 8 to 21 minutes and passed its check (four seeds of 20,000 cases a routine, flush-to-zero off and on, every
build the interface names, data at 64 GB and just below 2^39). The kernels are in the crate as they were written (line
endings aside).

## What was proven

1. **Each kernel against the game's routine**: its kit's check, above.
2. **The hooks against the game's routines**: the crate's own callbacks (on the stand-in host, through
   `game_sites::Handler`), fed each kit's own cases and its Unicorn run of the game's routine on the user's dump: seed
   11 with the data at 64 GB and seed 31 just below 2^39, 20,000 cases a piece, the cases' FPCR 0, FZ and other modes:
   0 mismatches, each piece answering between 60 % (the curves) and 86 % (the world matrices) of its cases (at least
   12,000 a seed). A case the hook answered: the routine returned in Unicorn, every byte of the regions it may write
   (found from its arguments) equal to Unicorn's, the hook's registers as given but what it hands back (x0 = 1 for the
   rows, x10 for the palette, equal to Unicorn's), Unicorn's callee-saved registers as given, and the hook's FPSR
   unchanged. Unicorn's FPSR is not compared: the Arm raises cumulative flags the lift does not (on 5 to 35 % of the
   answered calls); the hook leaves FPSR as the lift does, and check mode compares the two in the game. A declined case:
   nothing written, every register as given. (This proof predates the hooks' narrower writes and frame guard of the
   review's round, the palette resolver, accounting and bone weight changes, and the bone and rotation-row reads of
   the fix round; it has not been run again on the current head, but for the bone matrices: their hook on its current
   reads, 2026-12-06, the same seeds and placements, FZ on and off: 0 mismatches, 15,938 to 16,036 cases answered a
   run.)
3. **In the game**: the check run of 2026-12-06 on `native/all` (all nine native areas merged), every native switch
   at `check`, child Market and child Kakariko, a few minutes each: 0 mismatches. It predates the fix round's bone
   and rotation-row reads.
4. **CPU time**: an in-game A/B at a 60 fps cap, process CPU split by A/B side (A/A noise about ±1 %): animation
   −0.95 %, against `main` before #2235 and with the rotation rows, the curves, the palette and the world matrices
   wired; owed again.

The checks are not in this repository: they need a dump of the game.

## Testing

1. `cargo test -p animation`: the hooks on the stand-in host (what each stores and hands back against its kernel on
   the same bytes, the declines and their reasons, `HOS_AB`, flush-to-zero, check mode's compare and the planted faults
   it must catch (a wrong byte, a write left out, a write added, a wrong x10), the counts' lines, the interfaces'
   layout). Where a site is placed is checked by `cargo test -p sites` and `longshot-builder dev sites`.
2. A build, then the game with `HOS_NATIVE_ANIMATION=check` where many models move (the Market): every `MISMATCHES`
   count in the `animation` lines must be 0; the `animation declines` lines at the close say why calls ran lifted.
3. Speed: main against the change, and the change with `HOS_NATIVE_ANIMATION=0` against main;
   `HOS_AB=HOS_NATIVE_ANIMATION=0` flips it within one run.

## Open points

- A code mod that changes these routines away from the words the sites check is not seen at run time: the kernels
  would still answer for them.
- On by default, as the cloth. The in-game check (0 mismatches) and the CPU A/B (−0.95 %) above were run before the
  fix round's bone and rotation-row reads; both are owed again on the current head, with the hook-level proof.
- The Rust not yet built on a Linux system (its C compiled for Linux, the crate's build checked with Linux's target on
  this PC).
