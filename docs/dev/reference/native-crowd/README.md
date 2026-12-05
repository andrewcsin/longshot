# Native crowd: three collision avoidance routines

The game's Havok AI collision avoidance (the townspeople steering round obstacles and each other) runs three of its
routines on host kernels behind `HOS_NATIVE_CROWD`: two whole functions and one loop inside a larger routine. The
kernels were written from a behavioural spec, and each hook hands back only what is read after it. This page says how
the kernels were made, how they are hooked, what was proven, and how to test a change. The kernels are
`game/crates/crowd/kernels/crowd_kernels.c`, C compiled into the game's Rust by the crate's `build.rs`; the hooks are
the Rust of `game/crates/crowd/src/` (`lib.rs`'s top comment is the short version).

## The pieces

| Piece | Game routine | Site | What the hook hands back |
|---|---|---|---|
| Capsule obstacles' time to impact | f_820e2520, whole | `crowd.capsule` (entry, can return) | the score table and the accumulator it writes, x0 |
| A neighbour's time to collision and penalty | f_820e1d60, whole | `crowd.agent` (entry, can return) | the penalty table, the score table and the accumulator it writes, x0 |
| The best candidate's choice | the scoring loop of f_820e3140 | `crowd.choose` (a jump to the loop's way out) | the best score of each lane and its group's index (v21, v28) |

All three run on the collision avoidance's worker thread. What stays translated: the rest of f_820e3140 around its
loop (the call before it, the pick of the best lane after it), the loop while the Havok monitor records (its calls and
stores), and any call a kernel declines.

## What a hook hands back

The rule, from the review of #2036: memory, the return value and the callee-saved registers are what a caller can see.
A hook writes those and what the rest of its own routine reads, and no other register and no flags.

- **The two whole functions** store what the routine stores, in its order (the accumulator, the penalty table, the
  score table), and set x0. The kernel's interface also reports the flags the routine ends with and, for the
  neighbour routine, that the upper halves of v8 and v9 end zero (its restore of their lower halves clears them).
  Both are dead at the return: the capsule routine's one caller (f_820e2350) masks w0 and returns to f_820def60, which
  writes the flags before it reads them; the neighbour routine's one caller (f_820def60) writes the flags right after
  the call, and uses neither register as a vector (only d8, which it saves and restores itself). So the hook writes
  neither. An output inside the game's main module is declined before any store. Check mode compares every
  destination the routine may write, found from its arguments (the two tables' cells, the stack argument), not from
  the kernel's answer: a store the kernel leaves out shows.
- **The loop** is entered from the end of its set-up, with nothing done. After the loop, f_820e3140 reads v21 and v28
  (the lane with the best score, then that lane's index) and calls a leaf with the frame and that index; the leaf
  reads only its arguments and memory. The loop writes no memory while the monitor is off, and every other register
  it leaves is written again before it is read, or is callee-saved and restored at the routine's return. So the hook
  sets v21 and v28 and jumps to the way out. (The kernel gives the loop's whole exit state, as its interface asks; the
  rest is not handed back.) Check mode compares v21, v28 and what lives through the loop and is read after it (x19,
  x29, SP), and FPSR; an answer whose way out never comes is counted as not compared.

## The hooks are hook sites

[hooks.md](../hooks.md) defines the forms. The four `crowd.*` rows of `game/sites/sites.toml` say what each is and where
it is in the supported build.

- `crowd.capsule` and `crowd.agent` are `entry` sites that can return: their signatures are words of each routine's
  start (the capsule's frame size, whose stack bytes the kernel's reads may not meet; the neighbour's test of its
  weight).
- `crowd.choose` is a `jump` at the branch from the loop's set-up to its head, to the loop's way out. Its signature is
  the loop head's reads of the frame, the group count, the tables and the monitor's cell; its two guards are the way
  out's first reads of v21 and v28, the registers the hook hands back. The kernel itself declines a loop already under
  way. What the vector registers of the set-up hold is not checked by the site: it is the supported build's, as the
  kernel's interface says. A code mod and these sites: the crate's README.
- `crowd.chooseEnd`, a `before` site at the way out, is check mode's compare. Its callback is installed only with
  `HOS_NATIVE_CROWD=check`. With `HOS_NATIVE_CROWD=0` no crowd callback is installed: every site costs a flag's load.

## The float status

As the cloth's: the kernels run with flush to zero as the guest thread has it (FPCR.FZ), behind the float-mode gate
(FPCR at its default but FZ). The lift computes the game's floats with none of FPSR's cumulative flags raised
(`builder/crates/sem/src/fp.rs`), so each kernel is taken to start with every flag set already and nothing it reports
goes into FPSR; check mode compares FPSR against the lifted code's (both unchanged). The kit's interface asked the
hook to OR the flags in and to call a kernel only when FPSR.IXC was set already; both were the earlier lift's model.

## How the kernels were made

A kit was written first: `SPEC.md` (what each routine computes: the data, every case, every formula, the order of the
float operations where the bits depend on it; no instruction names, registers, addresses or branch layout),
`INTERFACE.md` and a header (arguments and results by meaning), and a pass / fail check that runs the game's own
routine from the user's dump under Unicorn. The kit writer was the crowd session (Claude Opus), which had read the
routines and written the earlier kernels. The kernels were then written on 2026-11-21 by a separate, fresh session
given only the kit: not the earlier kernels, not the game's code, not its disassembly. `BRIEF.md` is the instruction it
received; it took about 23 minutes and passed the check the first time. The two sessions' ids were not recorded.

What changed in the kit's files since: the header's and the interface's fields named after registers are named by
meaning (`result`; `monitor`, `scratch`, `stream`, `times_end`, `pen_end`, `groups`; the argument `stack`), in the
kernel too (a mechanical rename of those names, nothing else); `INTERFACE.md`'s paragraphs on the hook describe these
hooks; `SPEC.md`'s introduction names this folder.

## What was proven

1. **The kernels against the game's routines** (2026-11-21, and again 2026-12-05): 0 mismatches over four seeds of
   20,000 cases a routine, in the x86-64-v3 and the plain x86-64 builds.
2. **The hooks against the game's routines**: the crate's own callbacks (on the stand-in host, through
   `game_sites::Handler`), fed the kit's cases, against Unicorn running the game's routine from the user's dump; seeds
   11 (guest data at 64 GB) and 31 (just below 2^39), 20,000 cases each, built for x86-64-v3 and plain x86-64:
   0 mismatches. For the two whole functions every compared byte of memory, x0, x19-x30, SP and the low halves of
   v8-v15, and every other register and FPSR as given; a declined call wrote nothing. For the loop, v21 and v28 at the
   way out, every other register and all memory as at the site, and Unicorn run on from the way out with the hook's
   registers ends the routine as the game does. A planted fault in each kernel (an operand order, a store left out, a
   tie rule) is reported by that check.
3. **In the game**: not run yet (`HOS_NATIVE_CROWD=check`, below).

The check is not in this repository: it needs a dump of the game.

## Testing

1. `cargo test -p crowd`: the hooks on the stand-in host (what each stores and hands back against its kernel on the
   same bytes, the declines and their reasons, `HOS_AB`, check mode's compare and a planted fault it must catch, the
   counts' lines, the interface's layout). Where a site is placed is checked by `cargo test -p sites` and
   `longshot-builder dev sites`.
2. A build, then the game with `HOS_NATIVE_CROWD=check` where townspeople walk (the child Market): every `MISMATCHES`
   count in the `crowd` lines must be 0; the `crowd declines` lines at the close say why calls ran lifted.
3. Speed: main against the change, and the change with `HOS_NATIVE_CROWD=0` against main; `HOS_AB=HOS_NATIVE_CROWD=0`
   flips it within one run.

## Open points

- A code mod that changes these routines away from the words the sites check is not seen at run time: the kernels
  would still answer for them.
- Not yet run in the game or on Linux.
