# host-sys

The host's side of the game boundary as Rust: what `host/game_host.h` gives the game. The game side calls the host only through this crate: `ffi` has the C declarations, and each module wraps them in functions safe to call, so no other crate holds an `extern` block or `unsafe` for the host.

## Main parts

- `ffi`: `host/game_host.h`'s declarations, by their own names, generated from the header (`cargo run -p ffi-gen`; never edited by hand); `ffi_types`: the C records they take, laid out by hand.
- One module per area of the header (`mem`, `log`, `time`, `sites`, `paths`, `control`, `options`, `input`, `romfs`, ...); `Ctx`.
- `fake` (feature `fake`): an in-process stand-in host for game-free tests; the game never builds with it.

## Used by / uses

Used by every crate of the game side (`guest`, `game-sites`, `game-core`, `content`, `api`, `script`, `modtool`, `longshot-game`, the native system mods). Uses no other crate of ours.

## Tests

```
cargo test -p host-sys --features fake
```

See [game/DESIGN.md](../../DESIGN.md).

## Flat guest memory for C kernels

`host_sys::mem::kernel_window(end)` gives a kernel the host address for guest zero when the entire requested window exists. A kernel using this interface checks each complete range in 64-bit guest coordinates before dereferencing. The caller checks output spans against the image and marks guest stores. The fake maps only the regions a test requests. It can back sparse guest ranges when a process address-space cap prevents a full reservation. Its platform mapping dependencies, `libc` and `windows-sys`, are enabled by the fake feature.
