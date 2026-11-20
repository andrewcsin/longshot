# Native Hello

A native source mod: C in [native/hello.c](native/hello.c) that the player's build compiles, with the game's own compiler,
into a library of the mod's own beside the game, and a script in TypeScript ([src/main.ts](src/main.ts), built to
`dist/main.js`) that calls it. The example of
[native mods](../../../docs/modding/native.md), the unsafe tier's strongest step: the code runs as the player.

What it shows:

- `"native": { "entry": "hello.c", "std": "c17" }` and the permission `native` in [mod.json](mod.json);
- the entry, `LSN_MOD_MAIN`, and the table of [longshot_native.h](../../native/longshot_native.h): a log line when it
  loads, a frame callback that counts frames, a named hook site (`actors.update`) heard from the game's worker threads,
  a shutdown callback, and `add(a, b)` exported to the script;
- `call("add", [2, 3])` of `longshot/native` in the script;
- that such a mod runs as the player: the Mods tab asks the player to accept its warning before it is built.

Its tests ([test/native.test.ts](test/native.test.ts)) stand in for the C in the fake game (`game.native.register`). Run
them from the root of a Longshot checkout (Node 22.13 or later, which compiles TypeScript itself; or `npm test` here
after `npm install`):

```sh
node modapi/packages/mod-tools/bin/longshot-mod.js test modapi/examples/native-hello
```

It is TypeScript, laid out as [the guide](../../../docs/modding/scripting.md#getting-started) says:
[src/main.ts](src/main.ts), its tests in `test/*.test.ts`, and `dist/`, built from `src/` and committed (each file's
first line says so): what the game loads from this folder. After changing `src/`, run `npm run build` here and commit
`dist/` with it.

Compiled as the build compiles it, on your PC: `python -I nx2/native_mods.py modapi/examples/native-hello --out <folder>`.
