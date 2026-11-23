# The lifter (new, in progress)

A rewrite of the step that turns the game's AArch64 code into the PC's: a native lifter, in Rust, with a typed SSA mid
IR where its analyses and the [hook sites](../docs/dev/reference/hooks.md) live, writing LLVM IR that the pinned clang
compiles. It replaces, once it matches them, `nx2/lift.py` and its passes over C text, and the vendored a64-kit's
translator (`third_party/a64-kit`). `nx2/make_game.py` and `nx2/build.py` stay the build's driver: they call this lifter
as one step.

It writes part of a game build when asked (`LONGSHOT_LIFTER=mix`, below); the default is still the old lifter alone.

## Why

The current lift writes about 1.5 GB of C, and every pass after the translator (`guest_locals`, `cmpflags`, `fastfp`,
`vecfp`, `fpxkeep`, `poll`, the text patches) is a rewrite of that text. C keeps from clang what it would need for the
lifted code to be fast: the lift compiles with `-fno-strict-aliasing`, so a store to guest memory may have changed any
guest register held in the CPU state, and registers go back to memory around every one. In LLVM IR the lifter says
what it knows: guest memory never aliases the CPU state, registers are SSA values between the places
that need them in memory, flags are values, and the calling convention, tail calls and branch weights are its own.

## The parts

| Crate | What |
|---|---|
| `crates/a64` | Decoder: an instruction word to a typed `Insn`; `Insn::flow()` for discovery |
| `crates/image`, `crates/plan` | The loaded image (`image.bin`, `image.json`) and the old lifter's lift plan (`nx2/lift_plan.py`) |
| `crates/cfg` | Discovery: the functions and their control flow, the same as the old lifter's on the game (`longshot-lift discover --check`) |
| `crates/sites` | The [hook sites](../docs/dev/reference/hooks.md): tables read, signatures resolved, each placed (`longshot-lift sites --check`) |
| `crates/mir` | The mid IR: a function's blocks of typed SSA values over the guest state's locations, a verifier, a text dump |
| `crates/sem` | Each instruction's semantics, from the Arm ARM, as mid IR: every integer, memory, atomic, system, floating-point and Advanced SIMD form the game uses |
| `crates/lift` | The function builder: one discovered function as mid IR (blocks, transfers, tail calls, jump tables, traps) |
| `crates/passes` | Mid IR passes: page marks shared (`marks.rs`), the guest state's dead reads and writes removed and repeated pure ops shared (`simplify.rs`) |
| `crates/llvm` | The LLVM IR writer, with the old lifter's ABI, the state synced with the context only where it must be (`sync.rs`) |
| `crates/profile` | The guest profile (below) |
| `crates/longshot-lift` | The command: `discover`, `sites`, `emit`, `profile`, `words`, `decode` |

Still to come: the hook
sites as edits of the mid IR (the functions a site or a patch touches stay the old lifter's), guest registers passed
between functions in machine registers, then the new lifter as the default and the old path deleted. That happens
only when the [parity gates](../docs/dev/reference/parity-gates.md) pass against the current one.

## In a build

| Variable | What |
|---|---|
| `LONGSHOT_LIFTER=mix` | The new lifter writes every function it can (`gen/lifted_*.ll`), the old one the rest; `nx2/build.py` compiles both and the game links them. `old`, or unset: the old lifter alone |
| `LONGSHOT_LIFT=<path>` | The `longshot-lift` to run; else `lifter/target/release/`'s, which the lift builds first with cargo where it is found |
| `LONGSHOT_GUEST_PROFILE=gen` | (with `mix`) every unit counts its blocks and branches, for a guest profile |
| `LONGSHOT_GUEST_PROFILE=<file>` | (with `mix`) the guest profile the units are built by |
| `HOS_GUEST_PROFILE=<file>` | (playing an instrumented build) where `host/guest_profile.c` writes the counts: at exit, and when `<file>.dump` appears (`<file>.reset` clears them) |

Both lifters keep the same ABI and the same symbols (`f_<entry>`, the context's layout, the runtime's calls), so their
objects link together function by function. Without a guest profile, the hot list's functions stay the old lifter's,
in `code_hot.c` at `RX_HOT_OPT`. `longshot-lift emit --only <file>` and `--except <file>` narrow the new lifter's set,
to find, by halves, a function on which the two disagree.

## The guest profile

How often each function, block and conditional branch ran in play, for the lifter to optimise and place the code by.
It replaces the old hot list and clang's profile of the hot pieces, which were tied to the lifted C (a lifter change
or another clang made them stale) and said only hot or not of a function.

- **Keyed by the guest code:** a function by its entry and a hash of its instruction words, a block by its first
  instruction's address. A function whose words changed is left out, never put on other code. Runs add up
  (`longshot-lift profile --into`). The file holds addresses and counts only, nothing of the game.
- **Recorded** with an instrumented build (`LONGSHOT_GUEST_PROFILE=gen`), played with `HOS_GUEST_PROFILE=<raw>`, then
  `longshot-lift profile --map gen/profile_map.txt --raw <raw> --out <profile>`.
- **Used** (`LONGSHOT_GUEST_PROFILE=<profile>`): branch weights and entry counts in the IR, so any clang reads them;
  the functions that never ran `cold` (laid out apart from the code that runs); the hottest, those that hold 95 % of the counted
  runs, in `lifted_hot_*.ll` units built at `RX_HOT_OPT`, the hot list's functions among them.

## What it decodes

Cortex-A78C's architecture at EL0: Armv8.2-A with LSE, RCpc, FlagM, PAuth and CRC32, and of the floating-point and
Advanced SIMD extensions FP16, RDM, the dot product, AES, SHA1, SHA256 and PMULL. A word that it leaves unallocated,
or that needs a feature the A78C lacks (MTE, SB, RCpc-immo, MOPS, LS64, AltNZCV, SVE, SME), is `None`. Should-be-one and
should-be-zero fields are decoded whatever they hold, as LLVM and the hardware do; the exceptions are the ones LLVM
checks too (CAS's and CASP's Rt2).

## Floating point

The float and vector semantics (`crates/sem/src/fp.rs`, `simd.rs`) are the Arm ARM's, built from IEEE arithmetic
rounded to nearest, in LLVM vector types, under the model the old lifter's runtime gives the game: round to nearest
(FPCR.RMode is not read), FPCR.FZ and FPCR.DN read at each instruction, Arm's NaNs (made explicitly: the host's are
not), FPSR.QC set by the saturating operations and the other cumulative flags not raised. Half-precision values are
converted and moved, not computed with (the game does no FP16 arithmetic: those forms stay with the old lifter). The
differences from the architecture this leaves are listed in `tests/test_lifter_semantics.py`, which checks every form
against Unicorn.

Each arithmetic operation, square root, rounding, min/max, conversion and FRECPS/FRSQRTS has a fast path
(`crates/sem/src/fpfast.rs`): the host's IEEE operation inline, which under the host's MXCSR (round to nearest, DAZ and
FTZ clear) is the exact result unless the result is a NaN or, with FPCR.FZ, an operand or the result is subnormal. The
check is a NaN result or any subnormal (FZ or not: rare, and it keeps the check to an `is.fpclass` per value). Then
(a branch weighted unlikely) the exact semantics run instead, in a helper written once per unit (`internal`, `noinline`,
`cold`), taking the operands and FPCR. The semantics check counts both paths and fails unless both ran.

## Building and checking

Rust 1.99.1, as `scripts/renhdrum.py` pins it. The few dependencies (serde, serde_json, thiserror, toml) are pinned
by checksum in `Cargo.lock`.

```
cd lifter && cargo build --release
python -I tests/test_lifter.py --cargo cargo --llvm-mc llvm-mc          # (tests/run_all.py runs both where their
python -I tests/test_lifter_semantics.py --cargo cargo --cxx clang++    #  tools are found)
```

- `tests/test_lifter.py` runs rustfmt's check, clippy with warnings as errors, and `cargo test`. The workspace lints
  forbid `unsafe` and ask for docs on every public item.
- `crates/a64/tests/llvm_mc.rs` checks the decoder against LLVM's disassembler (`llvm-mc -mcpu=cortex-a78c -M
  no-aliases`) word for word: random words in every encoding group, both must agree on whether each is an instruction
  and on its text. `LIFTER_WORDS=<n>` sets the words per group (40000 by default; 400000 has been run).
- `tests/test_lifter_semantics.py` runs every instruction the semantics cover against Unicorn: random words of every
  integer, memory and system group, each lifted as a function of its own (through the passes too), compiled and run
  from random registers, flags and memory, all compared after. Its docstring lists what it leaves out and why.

Every word is generated: no check reads the game. Like everything in this repository, nothing in `lifter/` holds or is
made from the game: no instruction words of it, no addresses beyond what a
[site table](../docs/dev/reference/hooks.md#what-a-table-may-hold) may hold.
