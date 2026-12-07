# Native crowd: three collision avoidance routines, one wired

The game's Havok AI collision avoidance (the townspeople steering round obstacles and each other) has three of its
routines on host kernels: two whole functions and one loop inside a larger routine. The loop runs on its kernel behind
`HOS_NATIVE_CROWD`; the two whole functions measured slower than `main`'s lift and are left unwired (the table below):
their kernels and hooks stay in the crate, run by its tests, and the game runs them translated. The kernels were
written from a behavioural spec, and each hook hands back only what is read after it. This page says how
the kernels were made, how they are hooked, what was proven, and how to test a change. The kernels are
`game/crates/crowd/kernels/crowd_kernels.c`, C compiled into the game's Rust by the crate's `build.rs`; the hooks are
the Rust of `game/crates/crowd/src/` (`lib.rs`'s top comment is the short version).

## The pieces

| Piece | Game routine | Site | What the hook hands back |
|---|---|---|---|
| Capsule obstacles' time to impact | f_820e2520, whole | none: slower (191.65 against 155.54 ns a call, the kernel alone against `main` @ `fe0f4577d`'s lift, offline bench), left unwired | (the unwired hook) the score table and the accumulator it writes, x0 |
| A neighbour's time to collision and penalty | f_820e1d60, whole | none: slower (379.05 against 219.56 ns a call, the kernel alone against `main` @ `fe0f4577d`'s lift, offline bench), left unwired | (the unwired hook) the penalty table, the score table and the accumulator it writes, x0 |
| The best candidate's choice | the scoring loop of f_820e3140 | `crowd.choose` (a jump to the loop's way out) | the best score of each lane and its group's index (v21, v28) |

All three are routines of the collision avoidance's worker thread. What stays translated: the two whole functions
(unwired), the rest of f_820e3140 around its loop (the call before it, the pick of the best lane after it), the loop
while the Havok monitor records (its calls and stores), and any call a kernel declines.

## What a hook hands back

The rule, from the review of #2036: memory, the return value and the callee-saved registers are what a caller can see.
A hook writes those and what the rest of its own routine reads, and no other register and no flags.

- **The two whole functions** (unwired: what their hooks do when a test runs them) store what the routine stores, in
  its order (the accumulator, the penalty table, the score table), and set x0. Everything else the routine leaves (its
  scratch registers, the flags) is dead at its return: the capsule routine's one caller (f_820e2350) masks w0 and
  returns to f_820def60, which writes them before it reads them; the neighbour routine's one caller (f_820def60) does
  the same right after the call. The kernel computes none of it. A region the kernel would write must be accepted by the
  hook's `store` resolver (in the guest window, no byte in the game's loaded image: any of its modules), or the call is
  declined before anything is written. Check mode compares x0 first, then every destination the routine may write, found
  from its arguments whatever the call's path (the score table through its cell, the neighbour's penalty table through
  its cell, the accumulator through the stack argument), not from the kernel's flags or the return value, so it does not
  borrow the spec's model of which way out writes what: each must come out of the lifted routine as the kernel's answer
  leaves it, unchanged where the answer writes nothing. A destination it cannot read is left out, never the compare of
  x0 and the registers, and so are the bytes of a destination the answer does not write that lie in the routine's own
  frame (dead at its return; the kernel declines a region it writes there). A store the kernel leaves out, or one the
  lifted routine makes where the kernel makes none, shows.
- **The loop** is entered from the end of its set-up, with nothing done. The hook binds the loop's inputs (vector
  registers, x24, x25, x27 and the frame words below x29: `game/crates/crowd/src/layout.rs`) to the kernel's call by
  meaning; the kernel returns the best score of each lane and its group's index word. After the loop, f_820e3140
  reads them in v21 and v28 (the lane with the best score, then that lane's index) and calls a leaf with the frame and
  that index; the leaf reads only its arguments and memory. The loop writes no memory while the monitor is off, and
  every other register it leaves is written again before it is read, or is callee-saved and restored at the
  routine's return. So the hook sets v21 and v28 and jumps to the way out. Check mode compares v21, v28 and what
  lives through the loop and is read after it (x19, x29, SP, FPCR), and FPSR; an answer whose way out never comes is
  counted as not compared.

## Reads

On a call it answers, a hook reads guest memory only on pages the game's routine also reads on that call (or in the
game image, which is always committed). The kernels load through the hooks' `range` resolver, a range on the path
where the routine reads it (asking reads nothing); check mode's snapshots are guarded copies (`copy_out`). The
neighbour's check mode copies wider spans than the routine loads (gaps between the bytes it reads, on the same
pages): in the reproof it raised no false alarm and caught every planted fault. No hook touches a page the routine
would not, so none can commit memory or fault where the routine would not. Writes match the routine's byte for byte.

## The hooks are hook sites

[hooks.md](../hooks.md) defines the forms. The two `crowd.*` rows of `game/sites/sites.toml` say what each is and where
it is in the supported build.

- `crowd.capsule` and `crowd.agent` were `entry` sites that can return (the capsule's signature its frame's size and its
  first read of the candidate block, the frame's set-up between masked; the neighbour's its read and test of the
  neighbour's weight, with one guard word for its own frame). Their rows were taken out when the kernels measured
  slower than `main`'s lift (the table above), so the lift places nothing at either routine; the crate's tests run the
  hooks under those names without a site.
- `crowd.choose` is a `jump` at the branch from the loop's set-up to its head (the loop's first entry: no group done),
  to the loop's way out. Its signature is the loop head's first reads (two frame words and the times table; the word
  between, masked, uses the count of groups done, which is zero at this first entry: the loop's bound is not data, it
  always runs its 32 groups, SPEC.md 3.3): enough to find it once. Its guards are the head's other reads of the
  inputs the callback binds (two frame words, the penalty table, the monitor's cell), with the base register and the
  offset kept and the register loaded masked (but in the first word: a guard keeps one whole word, which the check
  starts from), and the way out's reads of v21 and v28, the registers the hook hands back (one whole word each). What
  the vector registers of the set-up hold is not checked by the site: it is the supported build's, as `layout.rs`
  binds it. A code mod and these sites: the crate's README (a patch of any word of a piece's routine runs that piece
  translated).
- `crowd.chooseEnd`, a `before` site at the way out, is check mode's compare. Its callback is installed only with
  `HOS_NATIVE_CROWD=check`. With `HOS_NATIVE_CROWD=0` no crowd callback is installed: every site costs a flag's load.

## The float status

As the cloth's: the kernels run with flush to zero as the guest thread has it (FPCR.FZ), behind the float-mode gate
(FPCR at its default but FZ). The lift computes the game's floats with none of FPSR's cumulative flags raised
(`builder/crates/sem/src/fp.rs`), so the kernels' interface tells them every flag is set already: they report none,
and FPSR is left as it was. Check mode compares FPSR against the lifted code's (both unchanged).

## How the kernels were made

A kit was written first: `SPEC.md` (what each routine computes: the data, every case, every formula, the order of the
float operations where the bits depend on it; no instruction names, registers, addresses or branch layout),
`INTERFACE.md` and a header (arguments and results by meaning, no register of the game's), and a pass / fail check
that runs the game's own routine from the user's dump under Unicorn. The kit was written on 2026-11-21 by the crowd
session (Claude Opus), which had read the routines and written the kernels before them, and amended on 2026-12-05 by
an Opus agent (results by meaning, no register files or exit flags, an output in the game's image declined,
flush-to-zero at every point a subnormal can arise). Which registers and frame words carry each input is the hooks'
(`layout.rs`), not the kit's.

The kernel was then written on 2026-12-05 by a separate, fresh run given only the amended kit (`SPEC.md`,
`INTERFACE.md`, the header, the check's description) and the check's output: pass or fail, and for a mismatch the
case's inputs, the expected bytes and the kernel's, the same feedback the cloth's kernels were written with (#2036) and
the one the project's rules name. It was given no game code and no dump; the expected bytes of a failed case are the
only game results it could see, and only through that output. The run: Codex with gpt-6.2-astra,
run `2026-12-05_083750_codex_crowd-astra-c81898cc`, session `01a246a3-d144-7421-80da-3fe35f57e2fa`. It never saw the
earlier kernels, the game's code or its disassembly. `BRIEF.md` is the prompt it received; it took about 20 minutes
and passed the check (four seeds of 20,000 cases a routine, flush-to-zero off and on, both builds, data at 64 GB and
below 2^39). The kernels of 2026-11-21 and their interface are gone; `BRIEF-2026-11-21.md` is their brief, kept as
history.

## What was proven

1. **The kernel against the game's routines** (2026-12-05): 0 mismatches over four seeds of 20,000 cases a routine,
   flush-to-zero off and on, in the x86-64-v3 and the plain x86-64 builds, data at the game's high addresses.
2. **The hooks against the game's routines**: the crate's own callbacks (on the stand-in host, through
   `game_sites::Handler`), fed the kit's cases, against Unicorn running the game's routine from the user's dump; seeds
   11 (guest data at 64 GB) and 31 (just below 2^39), 20,000 cases each, the cases' FPCR 0, FZ and other modes:
   0 mismatches. For the two whole functions every compared byte of memory, x0, x19-x30, SP and the low halves of
   v8-v15, and every other register and FPSR as given; a declined call wrote nothing. For the loop, v21 and v28 at the
   way out, every other register and all memory as at the site, and Unicorn run on from the way out with the hook's
   registers ends the routine as the game does.
3. **In the game** (2026-12-06): `HOS_NATIVE_CROWD=check`, in a build with every native area merged and every native
   switch at `check`, a few minutes each in the child Market and child Kakariko: 0 mismatches. (Check mode then
   compared each way out's own destinations; its compare of every destination has not run in the game yet.)
4. **Speed**: an A/B within one run at a 60 fps cap, the process's CPU time split by side (A/A noise about ±1 %): 2.21 %
   less CPU with the crowd on than with it off (2026-12-06, all three pieces on, before `main`'s #2235). After #2235
   (`main` @ `fe0f4577d`, its lifted float code without the per-operation NaN checks) an offline bench (main's own
   object of the unit against the kernel, 2,000 kit cases, 51 interleaved rounds, medians) found the capsule slower
   (191.65 against 155.54 ns a call, the kernel alone against `main` @ `fe0f4577d`'s lift, offline bench), left unwired,
   and the agent slower (379.05 against 219.56 ns a call, the kernel alone against `main` @ `fe0f4577d`'s lift, offline
   bench), left unwired; the choice loop stays wired.

The offline check (1 and 2) is not in this repository: it needs a dump of the game.

## Testing

1. `cargo test -p crowd`: the hooks on the stand-in host (what each stores and hands back against its kernel on the
   same bytes, the declines and their reasons, `HOS_AB`, flush-to-zero, check mode's compare and the planted faults
   it must catch (a wrong byte, a store left out, a wrong index from the loop), the counts' lines, the interface's
   layout). Where a site is placed is checked by `cargo test -p sites` and
   `longshot-builder dev sites`.
2. A build, then the game with `HOS_NATIVE_CROWD=check` where townspeople walk (the child Market): every `MISMATCHES`
   count in the `crowd` lines must be 0; the `crowd declines` lines at the close say why calls ran lifted.
3. Speed: main against the change, and the change with `HOS_NATIVE_CROWD=0` against main; `HOS_AB=HOS_NATIVE_CROWD=0`
   flips it within one run.

## Open points

- Not yet run on Linux.
