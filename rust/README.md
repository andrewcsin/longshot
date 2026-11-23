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
| `crates/image`, `crates/plan` | The loaded image (`image.bin`, `image.json`) and a discovery's plan: the functions, tables, stubs (also an old checkout's `lift_plan.txt`, read for parity checks) |
| `crates/cfg` | Discovery: the functions and their control flow, the same as the old lifter's on the game (`longshot-lift discover --check`) |
| `crates/sites` | The [hook sites](../docs/dev/reference/hooks.md): tables read, signatures resolved, each placed (`longshot-lift sites --check`) |
| `crates/edits` | Every change Longshot makes to the game's functions as mid IR edits, in Rust data: each site's form, the supported build's patches (the output size, the gameplay HUD's wrapper), the host's entry hooks of the SDK's functions; per function, with a content key for a cache |
| `crates/mir` | The mid IR: a function's blocks of typed SSA values over the guest state's locations, a verifier, a text dump |
| `crates/sem` | Each instruction's semantics, from the Arm ARM, as mid IR: every integer, memory, atomic, system, floating-point and Advanced SIMD form the game uses |
| `crates/lift` | The function builder: one discovered function as mid IR (blocks, transfers, tail calls, jump tables, setjmp calls, traps), its edits written in as it is built; and `whole`, the whole lift (below) |
| `crates/passes` | Mid IR passes: page marks shared (`marks.rs`), the guest state's dead reads and writes removed and repeated pure ops shared (`simplify.rs`) |
| `crates/llvm` | The LLVM IR writer, with the old lifter's ABI, the state synced with the context only where it must be (`sync.rs`) |
| `crates/profile` | The guest profile (below) |
| `crates/game-files` | The builder's read stage: the .nup (listed, verified, its exefs unpacked, its romfs indexed for the game to read in place: `longshot_romfs.idx`, format in `src/romfs.rs`, read by `host/romfs_index.c`), the code modules (LZ4 and ZBIC, `src/zstd.rs`), the dump's checks, the mods' ExeFS patches, the game's title, the disk |
| `crates/image-build` | The image (`image.bin`, `image.json`): the modules laid out where Eden loads them, patched, relocated and bound |
| `crates/longshot-lift` | The command: `lift`, `discover`, `sites`, `profile`, `words`, `decode` |
| `crates/build-compile` | The new builder's compile: every unit and its flags, keys by content (the compiler, the flags, the source, the headers its depfile lists), the object store, the scheduler under the memory gate, the links; it builds gen/ as below, the host with `-I gen/rt` (`cargo run -p build-compile --example plan -- --work <dir>` shows what it would compile) |
| `crates/build-assets` | The finish's assets, from the romfs (the index or a folder, behind `Romfs`): the texts reworded for a PC, the button prompts (the icon font with every face's Kenney icons, the textures' layers and leader lines in ASTC and BC4, the ring and hint places), the shader list, the shipped pipeline lists, the window's icon and the exe's name; each output cached by exactly its inputs (`cargo run --release -p build-assets --example assets -- <step> ...` makes one) |
| `crates/build-driver` | The driver: the stages in order with their caches, the work folder and the stores, the game folder's files (below, "longshot-build") |
| `crates/longshot-build` | The command players' builders run (below) |
| `rt/` | The runtime the lifted code and the host share (`a64.h`, `a64_rt.c`, `a64_fp.c`), written into gen/rt/ by the lift |

Still to come: guest registers passed between functions in machine registers. The new builder replaces the old one
only when the [parity gates](../docs/dev/reference/parity-gates.md) pass.

## longshot-build

The command a player's builder runs (the launchers call it; no Python is needed). A clean break from
`nx2/make_game.py`: none of its options, its `@@` lines or its folder layouts.

```
longshot-build build --game <file.nup | dump folder> --out <game folder> [--work <dir>] [--store <dir>] [--root <tools>]
                     [--jobs N] [--json] [--language <code>] [--upscaler dlss,fsr4|none] [--compile-shaders most|all]
                     [--no-prepare-shaders] [--user <folder>] [--log <file>]
longshot-build update <game folder> [the same, but --game, --out, --language and --user]
longshot-build check --game <file.nup | dump folder>         # exit 0: the supported build; 1: another
longshot-build image --game <...> --work <dir> [--out <folder>]   # one stage at a time, for developers to run and time
longshot-build index --game <file.nup> --out <folder>
longshot-build lift --work <dir>
longshot-build compile --work <dir> [--upscaler ..]
longshot-build share <game folder> [--out <dir>] [--json]   # the pipeline list zipped for the "Submit your pipelines" issue (a `shared` event)
```

`LONGSHOT_LIFT_REG_CALLS=1`, a developer's switch for an A/B: direct calls of lifted functions pass guest registers
in machine registers (`llvm::regs`; off until a game A/B proves it).

With `--json` it writes versioned JSON Lines events on stdout and nothing else there
([the events](../docs/dev/reference/build-events.md)); without it, the same as text for a person. Every failure a
player can act on is an `error` event with a stable `code`. Exit status 0 done, 1 stopped, 2 a command line it does
not take.

**A build** (`build_driver::build::build`):
1. The work folder held (`longshot-build.lock`: one build at a time), the PC kept awake, the game folder apart from
   the builder's folders and writable, warnings for a hard drive or little room.
2. **Read**: the exefs from the .nup (game-files), the mods' ExeFS patches (mods.json's order, clashes with hook sites
   refused), the image (image-build). The romfs's index (`longshot_romfs.idx`: the game reads the .nup in place) is
   written on a thread of its own from then on, beside the lift and the compile.
3. **Lift** (lift::whole): unchanged units kept by their keys, a whole lift taken from the lifts' store by its key.
4. **Compile** (build_compile): every object by its key from the object store, the rest compiled. A failure leaves
   the next build what it needs not to fail the same way (the renderer's objects, a unit lifted again, the game's
   objects and the lift's key after a failed link).
5. **Finish**: the new files staged as `.new` and swapped in together (unchanged ones not copied again:
   `.longshot_installed.json`), the assets (texts, prompts, shader list, pipeline lists: optional in the game),
   `language.txt`, `longshot_version.txt`, `exefs_patches.txt`, and `longshot_build.json`, what `update` builds the
   folder again from (its game, its upscalers, its user folder). The times (`build_times.json`) and the `done` event.
6. **Shaders**: the built game run with `--prepare-shaders` (`build_driver::shaders`); never a failed build. A Windows
   game built on Linux, `--no-prepare-shaders` or `LONGSHOT_NO_PREPARE` leave it to the game's first start.

**Where things are**: a work folder per game folder in the per-user cache, and stores every work folder shares:

```
<cache>/                       LONGSHOT_CACHE, else %LOCALAPPDATA%\Longshot\Build or ~/.cache/longshot-build
  work/<folder name>-<hash>/   exefs/, image/, gen/, build/, build_times.json, build.log, longshot-build.lock
  store/compile/               the object store (objects/, manifests/), by key; --store or LONGSHOT_STORE moves both
  store/lifts/<key>/           whole lifts, hard-linked
```

The stores are outside the tools' folder, so a new builder release finds them: a unit's object key is its compiler,
its flags and its bytes (a lifted unit's bytes are its functions' code and the parts of the lifter that wrote them),
never a path, the builder's version or a build-wide option. So a mod, a hook site or an ExeFS patch that changes one
function compiles one unit, and a release that lifts the same units compiles nothing of the game.

## The whole lift

`longshot-lift lift`, and the library call the driver makes, `lift::whole::run(&LiftOptions, &Reporter)`, take the
game's image (`image.bin`, `image.json`) and the repository's tables and write gen/: nothing of the old lifter or of
`nx2/` is read.

```
longshot-lift lift --work <dir> --repo <checkout> --exefs <dir>      # <dir>/image read, <dir>/gen written
```

1. **Discovery** (`cfg`): the entries from the image alone (the modules' symbols, relocations, unwind tables, BL and
   ADR targets, the HLE hooks), the functions walked, the jump tables, PLT stubs and setjmp owners. `--entries` adds
   entries, `--devirt` devirtualised calls. Two seconds on the game.
2. **The edits** (`edits`): the sites `sites` places from host/game's tables, the supported build's patches (Rust data
   in `crates/edits`), host/'s `ENTRY_HOOK_SYM` hooks, planned per function and written in as each function is built
   (`lift::Program`). Every function is written; an instruction the semantics do not cover stops the lift.
   `lift --check-plan <lift_plan.txt>` compares the discovery with an older checkout's plan.
3. **The units**: every other function lifted, its marks shared and its state simplified, into units cut by
   estimated compile cost (below), several units at once (`--jobs`).
4. **The other files**: the function table, the boot constants, the import stubs, the runtime (below).

The cache, all in gen/:
- `lift.key`, written last: a key of everything the lift's files are made of (the lifter's sources, hashed into the
  program by `crates/lift/build.rs`, the edits' lowering among them; the edits' data compiled in, the patches and the
  sites' code, hashed apart, so that a change of it is a lift whose functions' keys say what changed; the image's
  files; the options; the site tables' files for this build; what of
  host/'s sources the lift reads; `main.npdm`; the profile). The same key, with every file there at its size: the lift
  is skipped (0.2 s). `--store <dir>` keeps the newest three lifts by key, hard-linked, for other work folders.
- Each function has a key of exactly what lifting it reads (`lift::Program::inputs`: its instructions and words, its
  labels and tables, and of each address its code goes to whether that is an entry, where a PLT stub leads and the
  setjmp owner there; its edits' key, `FunctionEdits::key`; its profile counts), and each unit a key of the lifter, the IR options and its
  functions' keys. A unit whose key is the one `units.txt` lists, with its file at its size, is not lifted again; a
  unit lifted again to the same text is not written again (its time kept), so the compile, which keys objects by
  their bytes, sees only the units whose text changed.

On the game: a whole lift is 76 s on one core (about 5.7 GB of IR in 495 units, 6 s with every unit kept), and
lifting it twice gives the same bytes. An instruction of one function changed (as an ExeFS patch does): one unit lifted
and written again, 11 MB. One site's table entry changed: the one unit of its function. A lowering detail changed in
the IR writer (a line after each counter read): every unit lifted, one written.

## Units

Functions go into units in address order, the profile's hot ones into `lifted_hot_*` units of their own. A unit holds
about `--unit-cost` (80,000) of estimated compile cost, a hot one `--hot-unit-cost` (20,000): a function costs its
instructions plus their square over 4,096, as LLVM's passes over one big function grow faster than its size. Where a
unit ends depends on the functions around it only: past half its budget, before a function whose entry's hash ends
in four zero bits, and before one that would take it past its budget. So one function's change moves at most the
boundaries beside it, and a unit's name is its first entry (`lifted_<entry>.ll`), the same from lift to lift. On the
game the largest unit is 25 MB of IR (a single function of that size), against 400 MB for the 4,096-function units
before.

## The gen/ folder

What the lift writes and the compile builds. Every file is written whole by a rename, and only when its bytes change.

| File | What | Built |
|---|---|---|
| `lifted_<entry>.ll`, `lifted_hot_<entry>.ll` | The lifted functions, LLVM IR, `f_<entry>(ptr)` each | each one object; hot ones at the hot code's level |
| `units.txt` | A line per unit, most costly first: `<file> <compile cost> <bytes> <key> <content sha1> <functions>` (the cost in bytes of IR, a function's size plus its square over 1.4 MB): the compile's order and its object keys start from it | read by the compile |
| `table.c` | `a64_fn_count`, `a64_fn_addr[]`, `a64_fn_ptr[]`: every function and hooked address, ascending (what `a64_lookup` searches); each hooked address's `f_<address>`, a tail call of its host function | one object |
| `imports.c` | A stub for each hooked symbol host/ does not define (logs its first call, returns 0), and each NVN function routed to `nvn2_dispatch` | one object |
| `image.c` | The boot constants host/hos_main.c reads (`hos_image_base` ..., the modules' DT_INIT, the entry points, the main thread's stack, priority and core from `main.npdm`, the thread hooks) | one object |
| `rt/a64.h`, `rt/a64_config.h` | The guest model: the context, guest memory, the page marks, the runtime's calls; the config is the lift's choices (the window's base, the marks' table, the GPU page bitmap, polls), which the host must be compiled with: `-I gen/rt`, and none of those defined on the command line | included by host/ and gpu/ |
| `rt/a64_rt.c`, `rt/a64_fp.c` | The runtime (below) | an object each |
| `functions.txt` | `<entry> <instructions> <unit>` a function (`held` for a held one) | (tools: profiles, Tracy) |
| `edits.txt` | `<entry> <edits' key> <what changes it>` a function the edits change | none: what the lift did |
| `profile_map.txt` | (`--profile-generate`) what each unit's counters count | read by `longshot-lift profile` |
| `lift.key` | The lift's key and counts | none |

## The runtime

`rt/` is the lifter's own runtime, made from a64-kit's `rt/` and nx2/rtgen.py's changes with everything only the old C
lift used left out (suyu's helpers, the FPX headers, the inline-site macros): what the IR calls (`a64_svc`,
`a64_trap`, `a64_icall_site`, `a64_ijump_site`, `a64_lookup`, the exclusive monitor `recomp_ldxr` ... `recomp_clrex`,
`recomp_cntpct`, the setjmp calls `recomp_sj_*`, `a64_icall`; `a64_dirty` it defines, `a64_poll_cur`, `a64_gpu_pages`
and `lsp_register` are the host's), and what the host uses of the old one (the context, `recomp_load*`/`store*`,
`A64_MARK`, `A64_POLL`, `a64_vset64`, the weak hooks it overrides). `a64_fp.c` holds the two exact float helpers host
code calls in place of guest instructions (`recomp_fpe_fma32`, `recomp_fpe_div32`), under the lifter's float model
(below): FZ and DN read, Arm's NaNs, no cumulative flags.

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
cd rust && cargo build --release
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
