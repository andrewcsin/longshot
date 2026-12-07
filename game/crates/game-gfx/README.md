# game-gfx

The engine port (`RX_VK_ENGINE`): the game's graphics layer, the functions of it that spoke to the console's graphics
API, ported to the renderer's engine API (`gpu/vk/engine_api.h`, `MkwVkEngine`), each a callback at the site of the
function it replaces. `RX_VK_ENGINE` unset or 0 installs no callback: the game runs as without the port. No function
is ported yet; this crate is the frame the ports go into.

## Main parts

- `src/lib.rs`: `callbacks()` (the engine callbacks `game_core::engine` installs at start: none unless `RX_VK_ENGINE`
  is on, then the sites of each group `RX_VK_ENGINE_PARTS` runs) and `Locations`, the core's named locations by name
  (game-core depends on this crate, so it hands them in: `game_core::locations::BY_NAME`).
- `src/parts.rs`: the groups (`GROUPS`), each a closed unit of the port that runs whole or not at all, and `Parts`,
  `RX_VK_ENGINE_PARTS` read (an unknown name said in the log and passed over).
- `src/engine.rs`: the `Backend` trait (the engine API's entries, arrays as slices), the renderer's table behind it
  (`backend()`, asked for at the first call that wants it, since the callbacks are installed before the renderer
  exists), and `Port`, the way each ported callback reaches it: with no table it answers 0 (the lifted body runs) and
  says `engine: <site>: no table` once. Tests set a stand-in table (`host_sys::fake::set_gfx_engine`) or a backend
  for one thread (`with_backend`).
- `src/trace.rs`: `Trace`, the engine API on no renderer for the differential checks: it records the calls, keeps a
  state per list and writes it as `gpu/vk/draw_tuple.h`'s abstract GPU effect (B, D, W and X lines), byte for byte as
  the renderer's `draw_tuple.cpp`, and a case's block of the harness's output (`tests/engine_diff/FORMAT.txt`): a case
  that stops the game (a bind of more than 32 handles, or a stop its port reports) as `stop <the NVN call>`, one whose
  call returned another value than the case's function saw as `ret <the call> want=... got=...`.
- `src/layout.rs`: build e0f3ccfa's offsets the ports read (empty yet).

## Used by / uses

Used by `game-core` (its engine callbacks). Uses `host-sys` (the engine API's types and table, the switches, the
log), `game-sites` (the sites; the port's rows are `game/sites/sites.toml`'s "engine port" block), `guest` and
`content` (XXH64, the renderer's hash, for the trace's lines).

## Tests

```
cargo test -p game-gfx
```

On the stand-in host: no callback with the switch unset or 0; the groups' list; a port's callback answering 0 while
the host has no table (said once) and doing its work through the table once there is one; the trace's state per list;
and the trace's lines against every case of `tests/data/effect_golden.txt`, the encoding's examples the renderer's
writer is held to as well (`tests/test_engine_abi.py`).
