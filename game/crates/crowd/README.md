# crowd

Havok AI collision avoidance on host kernels (`HOS_NATIVE_CROWD`, on by default): the townspeople's steering, the best
candidate's choice loop, runs on host code that gives the game's results bit for bit, and the lifted code runs whatever
the kernel declines. What each piece is, how its kernel was written and what was proven:
[docs/dev/reference/native-crowd](../../../docs/dev/reference/native-crowd/README.md).

| Piece | State |
|---|---|
| capsule (a capsule obstacle's time to impact, `f_820e2520`) | slower (191.65 against 155.54 ns a call, the kernel alone against `main` @ `fe0f4577d`'s lift, offline bench), left unwired |
| agent (a neighbour's time to collision and penalty, `f_820e1d60`) | slower (379.05 against 219.56 ns a call, the kernel alone against `main` @ `fe0f4577d`'s lift, offline bench), left unwired |
| choose (the best candidate's choice loop in `f_820e3140`) | wired: `crowd.choose` |

An unwired piece has no site in `game/sites/sites.toml` and no callback: the game runs its routine translated, as on
`main`. Its kernel and its hook (`src/whole.rs`) stay, run by the crate's tests.

## Main parts

- `kernels/`: the kernels, C written from the spec (`crowd_kernels.c`, its interface `crowd_kernels.h`: the calls'
  arguments and results by meaning; `src/whole.rs` and `src/choose.rs` bind them to the routines' registers;
  `crowd_layout.h` names the guest layouts the kernel reads). `build.rs` compiles them with `cc` (clang always,
  gnu11, no contraction, no strict aliasing, at the game's x86-64 level: `native-build`) into this crate, so they reach
  the game inside `liblongshot_rs.a`; `kernels/layout.c` measures the interface for `src/ffi.rs`'s test.
- `src/lib.rs`: the switch, `HOS_AB`, and `callbacks()`, the engine callbacks `game_core::engine` installs at start
  (none with `HOS_NATIVE_CROWD=0`; the loop's way out only in check mode); `end()` at the close.
- `src/whole.rs` (the capsule and neighbour routines' entry hooks, unwired) and `src/choose.rs` (the choice loop, a jump
  site): each piece's hook: the gate, the kernel, what it stores and hands back, check mode's compare.
- `src/stats.rs`: the counts (a call's published whole into its thread's table; a thread's table merged into the
  retired totals and freed when it ends; one coherent snapshot for every line), the `crowd` lines and the `crowd declines`
  lines, over `native-hook`'s clock, lines and tables.
- `src/ffi.rs` (the kernels' interface), `src/layout.rs` (the supported build's addresses, and the argument and
  register fields the hooks read).

## Reads

On a call it answers, a hook reads guest memory only on pages the game's routine also reads on that call (or in the game
image, which is always committed). A kernel loads through `range`'s host pointers, each range one the routine reads on
that path; asking for a range reads nothing. Check mode's copies are guarded (`copy_out`, which fails instead of
faulting and commits nothing), and the neighbour's (`crowd.agent`, unwired) copy wider spans than the routine loads:
gaps between the bytes it reads, on the same pages. That wider check mode raised no false alarm and caught every planted
fault in the reproof. A hook never touches a page the routine would not, so it cannot commit memory or fault where the
routine would not. Writes match the routine's byte for byte.

## The compiler

`build.rs` builds the kernels by `native-build`'s one rule (its crate docs say it in full): always clang, whatever C
compiler the rest of the build uses (the one cargo is given when it is clang, else the clang the game's build needs),
at the game's CPU level, or the target's baseline when cargo has none (a crate's own `cargo test`). The kernels change
the x86 float environment (flush-to-zero, and its read-back of the exception flags) around their float operations, and
`#pragma STDC FENV_ACCESS ON` is what keeps the compiler from moving an operation across those changes: clang honours
it, GCC ignores it. The kernel picks its AVX and SSE4.1 forms at compile time where the level has them and its SSE2
ones otherwise, so nothing above the level it is built for is reached. In the game's build the compiler and the level
are the ones the kernels were proven with (build-compile gives cargo clang and `-Ctarget-cpu`).

## The float status

As the cloth's (`game/crates/cloth/src/lib.rs`, `gate_open` and `FPSR_IN`): the kernels run with flush to zero as the
guest thread has it, behind the float-mode gate (FPCR at its default but FZ). The lift computes the game's floats with
none of FPSR's cumulative flags raised (`builder/crates/sem/src/fp.rs`), so a kernel is told every one of them is set
already (`FPSR_IN`, IOC DZC OFC UFC IXC IDC: the kernels' interface assumes it, and they report no status) and FPSR is
left as it was. Check mode compares FPSR against the lifted code's: both leave it as it was.

## Code mods (ExeFS patches)

What a patch meets, file by file, when the build collects it (`build-driver`'s `clashes::refuse`, hooks.md "ExeFS
patch mods"), and at run time:

- A patch that writes any word a `crowd.*` site is found or placed by, masked words included (`crowd.choose`'s 4 at
  +0x294, its guard words, 4 at +0x2a4, 1 at +0x494 and 1 at +0x4e0, and its point at +0x1e8; `crowd.chooseEnd`'s point
  at +0x494), or that makes a signature match a second place, is refused whole: the build leaves that patch file out
  (the Mods tab says "cannot be applied"), whatever `HOS_NATIVE_CROWD` is. Several files that only together stop a site
  stop the lift.
- The capsule and neighbour routines have no site (unwired): a patch of them goes in, and they run translated as
  every call does.
- A patch that writes any other word of `f_820e3140` (its loop included) goes in, and the piece runs translated: patched
  code runs translated (native-hook's README). Each hook asks first, before any guest read, whether its piece's code is
  the game's own (`native_hook::Stock` over the routine's span in `layout.rs`, whole: the capsule routine, the neighbour
  routine, and all of `f_820e3140` for the loop; the lengths from the lift's function table), asked once and kept.
  Patched, or a build that published no patch ranges, every call of that piece runs lifted, check mode included, counted
  in its `crowd declines` line as "patched or unknown code".

## Used by / uses

Used by `game-core` (its engine callbacks) and `longshot-game` (`end()` at `game_shutdown`). Uses `host-sys` (guest
memory, the log, the switches, running the lifted routine), `game-sites` (the sites) and `native-hook` (what a native
area's hooks share: the registers, checked guest memory, check mode's compares, the counts, the declines' lines).

## Tests

```
cargo test -p crowd
```

On the stand-in host, game-free: which callbacks the switch installs (the unwired pieces' none), what each hook writes
and hands back against its kernel on the same bytes (guest memory at 64 GB and just below 2^39), the declines and their
reasons, `HOS_AB`, check mode's compare catching a planted fault, the counts' lines, and the interface's layout against
the C compiler's. Exactness against the game's own routines is held offline in an Arm emulator: it needs the game.