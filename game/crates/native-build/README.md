# native-build

What the native areas' build scripts share (`game/crates/<area>/build.rs`): the C compiler their kernels are built with
and the CPU level they are built for. A build-dependency of each area crate; nothing of it reaches the game.

**The compiler.** The kernels are proven exact as clang builds them: they change the x86 float environment
(flush-to-zero, the exception flags they read back) around their float work with intrinsics, and the order clang keeps
there is part of the proof. So they are built with clang whatever C compiler the rest of the build uses: the one cargo
is given for the target when it is clang, else the clang the game's build needs anyway, found as
`builder/crates/build-compile/src/toolchain.rs` finds it (`LONGSHOT_MINGW`'s for a Windows game, `LONGSHOT_LLVM`'s
`bin`, `EMSDK`'s `upstream/bin`, the PATH's). Only the kernels take it; the rest of the build keeps its compiler, GCC
included. These are the build's environment, read by cargo's build scripts, not switches of a run.

**The CPU level.** The level the Rust of the game is built for (its `-Ctarget-cpu`: `x86-64-v3` for a release, this
CPU's for a build from source), so the kernels run on every CPU the rest of the game does; the target's baseline when
cargo is run without one (a crate's own `cargo test`), so its tests run on any x86-64 PC. A kernel that needs more than
the baseline is built for that level under a name of its own and called only after the CPU is checked.

## Main parts

| Function | What |
|---|---|
| `use_clang(&mut cc::Build, area)` | The build's compiler set to clang (the given one, else the game's build's); stops the build, naming the area and where it looked, only where the game's build would stop too: no clang at all, or MSVC |
| `at_game_level(&mut cc::Build)` | `-march=` the game's level on an x86-64 build given one; nothing otherwise (the baseline) |
| `target_cpu()` | The game's level from `CARGO_ENCODED_RUSTFLAGS` (the last `-Ctarget-cpu` in either spelling), if any |
| `refuse_msvc(area)` | Stops an MSVC build: Longshot is built for `x86_64-pc-windows-gnullvm` with llvm-mingw |

## Used by / uses

Used by the build scripts of the native areas' crates (as a `[build-dependencies]` entry). Uses `cc`.

## Tests

```
cargo test -p native-build
```
