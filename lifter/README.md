# The lifter (new, in progress)

A rewrite of the step that turns the game's AArch64 code into the PC's: a native lifter, in Rust, with a typed SSA mid
IR where its analyses and the [hook sites](../docs/dev/reference/hooks.md) live, writing LLVM IR that the pinned clang
compiles. It replaces, once it matches them, `nx2/lift.py` and its passes over C text, and the vendored a64-kit's
translator (`third_party/a64-kit`). `nx2/make_game.py` and `nx2/build.py` stay the build's driver: they call this lifter
as one step.

It is not part of a game build yet. Today the tree holds the decoder.

## Why

The current lift writes about 1.5 GB of C, and every pass after the translator (`guest_locals`, `cmpflags`, `fastfp`,
`vecfp`, `fpxkeep`, `poll`, the text patches) is a rewrite of that text. C keeps from clang what it would need for the
lifted code to be fast: the lift compiles with `-fno-strict-aliasing`, so a store to guest memory may have changed any
guest register held in the CPU state, and registers go back to memory around every one. In LLVM IR the lifter says
what it knows: guest memory never aliases the CPU state (alias scopes), registers are SSA values between the places
that need them in memory, flags are values, and the calling convention, tail calls and branch weights are its own.

## The parts

| Crate | What | State |
|---|---|---|
| `crates/a64` | Decoder: an instruction word to a typed `Insn`; `Insn::flow()` for discovery | the integer, branch, system and load/store groups; SIMD and FP data processing are `Insn::Simd` until the float semantics |
| `crates/longshot-lift` | The command `nx2/make_game.py` will call | `decode <hex word> ...` |

Still to come, in order: discovery (functions and their control flow, matched against the kit's), the mid IR and the
integer semantics, the LLVM IR writer and a runtime of its own, a build switch that links the two lifters' objects
together function by function (`LONGSHOT_LIFTER=old|new|mix`), the float and vector semantics, the hook sites as edits
of the mid IR, then the performance work. The new lifter becomes the default only when the
[parity gates](../docs/dev/reference/parity-gates.md) pass against the current one.

## What it decodes

Cortex-A78C's architecture at EL0: Armv8.2-A with LSE, RCpc, FlagM, PAuth and CRC32. A word that it leaves unallocated,
or that needs a feature the A78C lacks (MTE, SB, RCpc-immo, MOPS, LS64, AltNZCV, SVE, SME), is `None`. Should-be-one and
should-be-zero fields are decoded whatever they hold, as LLVM and the hardware do; the exceptions are the ones LLVM
checks too (CAS's and CASP's Rt2).

## Building and checking

Rust 1.99.1, as `scripts/renhdrum.py` pins it. The workspace has no dependencies: it builds offline.

```
cd lifter && cargo build --release
python -I tests/test_lifter.py --cargo cargo --llvm-mc llvm-mc    # (tests/run_all.py runs it where both are found)
```

`tests/test_lifter.py` runs rustfmt's check, clippy with warnings as errors, and `cargo test`. The workspace lints
forbid `unsafe` and ask for docs on every public item. `crates/a64/tests/llvm_mc.rs` checks the decoder against LLVM's
disassembler (`llvm-mc -mcpu=cortex-a78c -M no-aliases`) word for word: random words in every encoding group, both
must agree on whether each is an instruction and on its text (an `Insn`'s `Display` writes LLVM's syntax).
`LIFTER_WORDS=<n>` sets the words per group (40000 by default; 400000 has been run). Every word is generated: no
check reads the game.

Like everything in this repository, nothing in `lifter/` holds or is made from the game: no instruction words of it, no
addresses beyond what a [site table](../docs/dev/reference/hooks.md#what-a-table-may-hold) may hold.
