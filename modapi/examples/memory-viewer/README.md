# Memory Viewer

A window that shows the running game's memory as hex, 16 bytes a line, read again each frame; type an address (hex) to
move, Back and On to page. The example of [the unsafe tier](../../../docs/modding/unsafe.md).

What it shows:

- `read(address, length)` and `regions()` of `longshot/memory`, behind `memory.read`: a read is a frozen ArrayBuffer
  copy, and a range the game was not given (or Longshot's own) is refused with `MemoryError` and its `reason`;
- that a mod holding raw game data (`memory.read`, `romfs.read`) holds no network permission: the manifest would be
  refused;
- the Mods tab marks it **Unsafe**.

Its tests ([test/viewer.test.ts](test/viewer.test.ts)) map made-up memory in the fake game (`game.memory.map`, `poke`).
Run them from the root of a Longshot checkout (Node 22 or later, after `npm install` in this folder: TSX needs its
`typescript`):

```sh
node modapi/packages/mod-tools/bin/longshot-mod.js test modapi/examples/memory-viewer
```

It is TSX, laid out as [the guide](../../../docs/modding/scripting.md#getting-started) says:
[src/main.tsx](src/main.tsx), its tests in `test/*.test.ts`, and `dist/`, built from `src/` and committed (each file's
first line says so): what the game loads from this folder. After changing `src/`, run `npm run build` here and commit
`dist/` with it.
