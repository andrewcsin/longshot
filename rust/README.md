# The new builder (in progress)

A rewrite of the whole builder in Rust, from the player's dump to the game folder: reading the game files, a native
lifter with a typed SSA mid IR where its analyses and the [hook sites](../docs/dev/reference/hooks.md) live, writing
LLVM IR that the pinned clang compiles, the compile, the assets. It is a command of its own (`longshot-build`) beside
the old builder (`nx2/make_game.py`, `nx2/build.py`, the Python lift and a64-kit's translator), which it replaces
once it passes the [parity gates](../docs/dev/reference/parity-gates.md). The plan is in Longshot-notes'
builder-rust-plan.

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
| `crates/game-files` | The builder's read stage: the .nup (listed, verified, its exefs unpacked, its romfs indexed for the game to read in place: `longshot_romfs.idx`, format in `src/romfs.rs`, read by `host/romfs_index.c`), the code modules (LZ4 and ZBIC, `src/zstd.rs`), the dump's checks, the mods' ExeFS patches, the game's title, the disk |
| `crates/image-build` | The image (`image.bin`, `image.json`): the modules laid out where Eden loads them, patched, relocated and bound |
| `crates/longshot-lift` | The command: `discover`, `sites`, `emit`, `profile`, `words`, `decode` |

Still to come: the hook
sites as edits of the mid IR (the functions a site or a patch touches stay the old lifter's), guest registers passed
between functions in machine registers, then the new lifter as the default and the old path deleted. That happens
only when the [parity gates](../docs/dev/reference/parity-gates.md) pass against the current one.

## Two builders, side by side

The old builder (`nx2/make_game.py`, `nx2/build.py`, the Python lift and a64-kit's translator) is untouched and stays
what players build with until the new one replaces it. The new builder is this workspace alone: a command of its own,
`longshot-build`, that reads the player's dump, lifts, compiles and writes the game folder, with nothing of `nx2/` in
its path. The two share only the game's own sources (`host/`, `gpu/`, the hook site tables). Being separate, either
can be run, measured and compared against the other at any time, and the old one is deleted in one step when the new
one has passed the parity gates.

## The guest profile

How often each function, block and conditional branch ran in play, for the lifter to optimise and place the code by.
It replaces the old hot list and clang's profile of the hot pieces, which were tied to the lifted C (a lifter change
or another clang made them stale) and said only hot or not of a function.

- **Keyed by the guest code:** a function by its entry and a hash of its instruction words, a block by its first
  instruction's address. A function whose words changed is left out, never put on other code. Runs add up
  (`longshot-lift profile --into`). The file holds addresses and counts only, nothing of the game.
- **Recorded** with an instrumented build, played with `HOS_GUEST_PROFILE=<raw>` (`host/guest_profile.c` writes the
  counts), then `longshot-lift profile --map gen/profile_map.txt --raw <raw> --out <profile>`.
- **Used**: branch weights and entry counts in the IR, so any clang reads them;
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

Every word is generated: no check reads the game. Like everything in this repository, nothing in `rust/` holds or is
made from the game: no instruction words of it, no addresses beyond what a
[site table](../docs/dev/reference/hooks.md#what-a-table-may-hold) may hold.
