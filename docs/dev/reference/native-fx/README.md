# Native fx: the reverb and two trigger routines

This area has three host kernels. The audio engine's reverb is unwired. Of the two effect and sound trigger routines
(an effect's matrix split into unit axes and lengths, and a sound's angle against an axis of the listener as a
fraction between two limits), the emitter axes runs behind `HOS_NATIVE_FX`; the angle fraction is unwired, slower
than `main`'s lift since #2235 (below). Each is a whole
function, each kernel was written from a behavioural spec, and each hook hands back only what a caller can see. This
page says how the kernels were made, how they are hooked, what was proven, and how to test a change. The kernels are
`game/crates/fx/kernels/`, C compiled into the game's Rust by the crate's `build.rs`; the hooks are the Rust of
`game/crates/fx/src/` (`lib.rs`'s top comment is the short version).

## The pieces

| Piece (folder) | Game routine | Site | What the hook hands back |
|---|---|---|---|
| Reverb (`reverb`) | f_8372a5a0 with its sample helper f_8372af30, whole | unwired after both play checks declined every call | the six (or four, or two) sample buffers, the effect object's state, the delay lines |
| Emitter axes (`triggers`, section 1) | f_8012ba70, whole | `fx.emitterAxes` (entry, can return) | the matrix's copy and the 80 bytes of axes and lengths in the effect link |
| Angle fraction (`triggers`, section 2) | f_806fe5f0, whole | slower (65.04 against 49.49 ns a call, the kernel alone against `main` @ `fe0f4577d`'s lift, offline bench), left unwired | the fraction in v0 (its low float; the rest of the register zero) |

The lift runs the reverb on the audio engine's workers and the angle fraction on the game's workers. The native
emitter axes runs on the game's workers; its declined calls run lifted, with reasons in its `fx declines` line.

Each piece stands alone: its own kernel file (the two trigger routines share `fxt_kernels.c`), its own module in
`src/` and, when wired, a row in `lib.rs`'s `ENGINE`, so one can be left out (its row there and its site's row in
`game/sites/sites.toml`) without touching the others.

## What a hook hands back

The rule, from the review of #2036: memory, the return value and the callee-saved registers are what a caller can see.
A hook writes those, and no other register and no flags.

- **The reverb** (unwired: its hook as written, installed nowhere) writes, in place, what the routine writes (SPEC.md
  section 9): the buffers in use, and unless the effect is muted the object's state fields and the delay lines of each
  stage that runs. It returns nothing. Its
  callers reach it through the audio effect table (four call sites, in the audio engine's workers), and each reads
  memory and its own preserved registers after it; the two calls of the sample helper are inside the routine and go
  with it. A call that does nothing (an effect that is off, a channel count other than 2, 4 or 6, a count below 1) is
  answered by the hook itself, as the routine does it: nothing written.
- **The emitter axes** stores the matrix's plain copy and the kernel's 80 bytes (three unit axes, the position row,
  the three lengths and a zero word) where the routine does, and returns nothing.
- **The angle fraction** (unwired: its hook as written, installed nowhere) sets v0 to the result. The routine also
  writes its own frame below the stack pointer, which no code may read after it returns; the hook does not.

Everything else the routines leave (their scratch registers, the flags) is dead at their return. The emitter axes has
nine callers, the angle fraction six, all direct calls (no pointer to either is stored anywhere in the image). A
forward walk from each return address over the caller's code (both ways of every branch, through the caller's own
return into its callers, a call ending the walk as AAPCS64 lets a callee change every caller-saved register) finds no
read of a register either routine changes, or of the flags, before it is written, but for reads a compiler cannot
mean: write-only instructions a disassembler lists as reading their destination, a variadic callee saving its
argument registers into its own frame, and a path through the angle fraction's caller's loop that passes another call
first (the caller cannot rely on a scratch register across that call). The reverb's continuations were traced the
same way by the kit's writer.

The hooks check, before anything is written, what each kernel's interface leaves to its caller: every range read or
written in the guest window (64-bit addresses, by the host's range check), nothing written in the game's loaded
image, inputs that the routine would read after its own first stores apart from those stores (the emitter's matrix and
the copy's early word; the angle routine's inputs and its frame; the reverb's object, buffer block, buffers and lines
apart from each other and from its frame), and for the reverb each line's length and places in range and the lines at
one bias from guest to host. A call that fails a check runs lifted.

**Reads.** On a call it answers, a hook reads guest memory only on pages the game's routine also reads on that call
(or in the game's image, which is always committed). It may copy whole spans whose ends the routine reads, so it can
read some bytes the routine skips, but it never touches a page the routine would not, so it cannot commit memory or
fault where the routine would not. Writes match the routine's byte for byte.

A hook reads guest memory three ways. Data the routine itself reads on the call goes through `hook_read` (the
emitter's matrix) or the kernel's host pointers (the angle's point, frame and table row), whole spans on the pages the
routine reads. A heap field the routine may not read on the call goes through `host_sys::mem::copy_out`, a guarded
copy that fails instead of faulting (the reverb's flag, buffer block and object; check mode's copies of the emitter's
destinations). A word of the game's image the routine may not read on the call (the angle's table cell, which the
routine reads only for a point off the axis's origin; the reverb's constants) is copied from the window by
`image_read`: the image is committed whole when the game starts and never given back, so that read cannot fault or
commit a page either, and costs no system call. The angle's near limit is read only on the spread's path, where the
routine reads it; the kernel does not use it on the others.

## The hooks are hook sites

[hooks.md](../hooks.md) defines the forms. The one `fx.*` row in `game/sites/sites.toml`, `fx.emitterAxes`, places a
return-capable entry site in the supported build. The emitter's signature covers its first matrix reads. Its guard
identifies the first store checked for overlap. The angle fraction's row (its signature on its first read of the
listener's frame, with guards on its frame size, first read of the point, and reads of the spread, axis numbers and
two limits) was removed with its callback when it was left unwired. The callback names this build's addresses
(`src/layout.rs`), so it is installed only when the game's build is the one it names: for another, the site runs
lifted. With `HOS_NATIVE_FX=0` no fx callback is installed: the site costs a flag's load.

## The float status

As the cloth's: the kernels run with flush to zero as the guest thread has it (FPCR.FZ), behind the float-mode gate
(FPCR at its default but FZ). The lift computes the game's floats with none of FPSR's cumulative flags raised
(`builder/crates/sem/src/fp.rs`), so the reverb's kernel is told every flag is set already and reports none, the
trigger kernels' report of the flags they raise is not used, and FPSR is left as it was, as main's lifted code leaves
it, whether IXC was set or clear. An Arm CPU would raise flags the lift does not (an inexact result, for one): the
hooks follow the lift, as the merged cloth does. Check mode compares FPSR and FPCR against the lifted code's (both
unchanged).

## How the kernels were made

A kit was written first for each: `SPEC.md` (what the routine computes: the data, every case, every formula, the
order of the float operations where the bits depend on it; no instruction names, registers, addresses or branch
layout), `INTERFACE.md` and a header (arguments and results by meaning, no register of the game's), and a pass / fail
check that runs the game's own routine from the user's dump under Unicorn. Both kits were written in November 2026 by
the November effect-triggers session, which had read the routines and written earlier kernels (no id of that session
was recorded). The reverb's kit was amended on 2026-12-05 by a separate run to answer calls under flush-to-zero,
which the game's worker threads always use (the earlier kernel declined every one): Codex with gpt-6.2-astra, run
`2026-12-05_085936_codex_reverb-fz-astra-7554f930`, session `01a246b7-bcea-7971-bf8e-7da723e1b798`. Which registers
carry each input is the hooks' (`src/layout.rs`), not the kits'.

The kernels were then written on 2026-12-05, each by a separate, fresh run given only its kit (`SPEC.md`,
`INTERFACE.md`, the header, the check's description) and the check's output: pass or fail, and for a mismatch the
case's inputs, the expected bytes and the kernel's, the same feedback the cloth's kernels were written with (#2036).
Neither was given game code, its disassembly, a dump or an earlier kernel; the expected bytes of a failed case are the
only game results either could see, and only through that output. What each saw, from the runs' records: the reverb's
run never had a failing check (every run passed), so it saw no expected bytes; the triggers' run had three failing
checks, whose output showed it the expected result word (one float) of three angle cases, repeated for its three
builds, beside its own; no emitter case failed. `BRIEF.md` in each folder is the prompt the run received.

| Kernel | Run | Session | Time | The check |
|---|---|---|---|---|
| `reverb_kernel.c` | Codex gpt-6.2-sol, `2026-12-05_092150_codex_reverb-sol-807b59e9` | `01a246cc-1a4f-7803-9ce8-75f62e4cd24c` | 23 min | pass: four seeds of 20,000 calls, FPCR 0 and FZ, data at 64 GB and below 2^39, the x86-64-v3 and plain builds (the plain build declines every call) |
| `fxt_kernels.c` | Codex gpt-6.2-sol, `2026-12-05_085846_codex_triggers-sol-e57b9fc4` | `01a246b6-fa97-7700-95b1-96722f7e9e37` | 14 min | pass: four seeds of 20,000 cases a routine, FPCR 0 and FZ, the x86-64-v3, v2 and plain builds |

The kernels went into this crate as the runs left them; the only change is the header `fxt_kernels.h`'s first comment,
which named the November hook file and switch (the object code is the same).

Each folder holds the kit as it stands (`SPEC.md`, `INTERFACE.md`) and, beside it, the wording the kernel's writer was
given (`SPEC-as-given.md`, `INTERFACE-as-given.md`). After the kernels were written, spec reviews clarified the kits'
wording (the reverb's on 2026-12-05 at 10:21: the read position's 32-bit arithmetic, where flush-to-zero's boundary test
applies to a fused operation, how a decline may report its reasons; the triggers' later that morning: the angle
constants named, the input ranges an ordinary call needs, which inputs may overlap and which outputs are separate).
Those edits change no behaviour and no check: the kernels pass the same checks against the game's routines under
either wording.

## What was proven

1. **The kernels against the game's routines** (2026-12-05): 0 mismatches in the kits' checks (above).
2. **The hooks against the game's routines**: the crate's own callbacks (on the stand-in host, through
   `game_sites::Handler`), fed the kits' cases, against Unicorn running the game's routine from the user's dump; seeds
   11 (guest data at 64 GB) and 31 (just below 2^39), 20,000 cases a piece and seed (the reverb's at FPCR 0 and at FZ;
   the triggers' with the generators' mix of FPCR 0, FZ and other modes): 0 mismatches. Answered: every compared byte
   of memory, x19-x30, SP, the low halves of v8-v15 and the angle's v0 equal to the Arm's; every other register as
   given; FPSR as given, which is what main's lifted code leaves (the Arm's new flags are counted, not compared).
   Declined: nothing written.
3. **In the game** (2026-12-06): `HOS_NATIVE_FX=check`, with every native area of the run merged and at check, in the
   child Market and child Kakariko, a few minutes each: 0 mismatches. CPU at a 60 fps cap, `main` against the change
   with the process's CPU split by A/B side (A/A noise about ±1 %): -0.52 %.

The checks are not in this repository: they need a dump of the game.

## Testing

1. `cargo test -p fx`: the hooks on the stand-in host (what each stores and hands back against its kernel on the same
   bytes, the declines and their reasons, `HOS_AB`, flush-to-zero and FPSR, check mode's compare and the planted
   faults it must catch (a wrong byte of the axes, a fraction one unit off, a reverb kernel that drops a state write, a
   lifted routine that leaves a destination unwritten or one of x19, x29, SP, the low half of v8, the upper half of
   v0, FPSR or FPCR otherwise), another thread's parameter update left in place, the FZ each kernel is given, a CPU
   without AVX2 and FMA, another game build, the counts' lines, the interface's layout). Where a site is
   placed is checked by `cargo test -p sites` and `longshot-builder dev sites`.
2. A build, then the game with `HOS_NATIVE_FX=check` where sounds and effects play (the child Market: its crowd, its
   torches, its music): every `MISMATCHES` count in the `fx` lines must be 0; the `fx declines` lines at the close say
   why calls ran lifted, a line for the wired trigger.
3. Speed: main against the change, and the change with `HOS_NATIVE_FX=0` against main; `HOS_AB=HOS_NATIVE_FX=0` flips
   it within one run.

## Open points

- The angle fraction's hook is not installed (no row in `ENGINE`, no site row): every call runs lifted. Since
  `LONGSHOT_FP_NATIVE` (#2235) its kernel is slower (65.04 against 49.49 ns a call, the kernel alone against `main` @
  `fe0f4577d`'s lift, offline bench), left unwired; that is before the hook's own cost and the float-control guard.
- The reverb's hook is not installed (no row in `ENGINE`, no site row): every reverb call runs lifted. Wired again,
  its kernel would need AVX2 and FMA, and on a CPU without them every reverb call would still run lifted.
- In the play check runs made while it was wired, the reverb declined every call before comparison. The [crate
  README](../../../../game/crates/fx/README.md) gives the counts, interface limits and offline timings.
