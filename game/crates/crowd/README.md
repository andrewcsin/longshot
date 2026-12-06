# crowd

Havok AI collision avoidance on host kernels (`HOS_NATIVE_CROWD`, on by default): three routines of the townspeople's
steering (a capsule obstacle's time to impact, a neighbour's time to collision and penalty, the best candidate's
choice loop) run on host code that gives the game's results bit for bit, and the lifted code runs whatever a kernel
declines. What each piece is, how its kernel was written and what was proven:
[docs/dev/reference/native-crowd](../../../docs/dev/reference/native-crowd/README.md).

## Main parts

- `kernels/`: the kernels, C written from the spec (`crowd_kernels.c`, its interface `crowd_kernels.h`). `build.rs`
  compiles them with `cc` (gnu11, no contraction, no strict aliasing, at the game's x86-64 level) into this crate, so
  they reach the game inside `liblongshot_rs.a`; `kernels/layout.c` measures the interface for `src/ffi.rs`'s test.
- `src/lib.rs`: the switch, `HOS_AB`, and `callbacks()`, the engine callbacks `game_core::engine` installs at start
  (none with `HOS_NATIVE_CROWD=0`; the loop's way out only in check mode); `end()` at the close.
- `src/whole.rs` (the capsule and neighbour routines, entry sites) and `src/choose.rs` (the choice loop, a jump site):
  each piece's hook: the gate, the kernel, what it stores and hands back, check mode's compare.
- `src/stats.rs`: the counts, the `crowd` lines and the `crowd declines` lines, over `native-hook`'s tables.
- `src/ffi.rs` (the kernels' interface), `src/layout.rs` (the supported build's addresses the hooks read).

## Used by / uses

Used by `game-core` (its engine callbacks) and `longshot-game` (`end()` at `game_shutdown`). Uses `host-sys` (guest
memory, the log, the switches, running the lifted routine), `game-sites` (the sites) and `native-hook` (what a native
area's hooks share: the registers, checked guest memory, check mode's compares, the counts, the declines' lines).

## Tests

```
cargo test -p crowd
```

On the stand-in host, game-free: which callbacks the switch installs, what each hook writes and hands back against its
kernel on the same bytes (guest memory at 64 GB and just below 2^39), the declines and their reasons, `HOS_AB`, check
mode's compare catching a planted fault, the counts' lines, and the interface's layout against the C compiler's.
Exactness against the game's own routines is held offline in an Arm emulator: it needs the game.
