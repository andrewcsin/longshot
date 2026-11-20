# Memory Viewer

A window that shows the running game's memory as hex, 16 bytes a line, read again each frame; type an address (hex) to
move, Back and On to page. The example of [the unsafe tier](../../../docs/modding/unsafe.md).

What it shows:

- `read(address, length)` and `regions()` of `longshot/memory`, behind `memory.read`: a read is a frozen ArrayBuffer
  copy, and a range the game was not given (or Longshot's own) is refused with `MemoryError` and its `reason`;
- that a mod holding raw game data (`memory.read`, `romfs.read`) holds no network permission: the manifest would be
  refused;
- the Mods tab marks it **Unsafe**.

Its tests ([test/viewer.test.js](test/viewer.test.js)) map made-up memory in the fake game (`game.memory.map`, `poke`).
Run them from the root of a Longshot checkout (Node 22 or later):

```sh
node modapi/packages/mod-tools/bin/longshot-mod.js test modapi/examples/memory-viewer
```
