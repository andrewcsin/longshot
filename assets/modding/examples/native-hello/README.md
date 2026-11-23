# Native Hello

A native source mod: C in [native/hello.c](native/hello.c) that the player's build compiles, with the game's own compiler,
into a library of the mod's own beside the game, and a script in TypeScript ([src/main.ts](src/main.ts), which the
game compiles as it loads it) that calls it. The example of
[native mods](../../docs/native.md), the unsafe tier's strongest step: the code runs as the player.

What it shows:

- `"native": { "entry": "hello.c", "std": "c17" }` and the permission `native` in [mod.json](mod.json);
- the entry, `LSN_MOD_MAIN`, and the table of [longshot_native.h](../../../../host/modapi/native/longshot_native.h): a log line when it
  loads, a frame callback that counts frames, a named hook site (`actors.update`) heard from the game's worker threads,
  a shutdown callback, and `add(a, b)` exported to the script;
- `call("add", [2, 3])` of `longshot/native` in the script;
- that such a mod runs as the player: the Mods tab asks the player to accept its warning before it is built.

Its tests ([test/native.test.ts](test/native.test.ts)) stand in for the C in the fake game (`game.native.register`). Run
them from the root of a Longshot checkout (Node 22 or later, after `npm install` in assets/modding/packages/mod-tools, which brings oxc-transform; or `npm test` here
after `npm install`):

```sh
node assets/modding/packages/mod-tools/bin/longshot-mod.js test assets/modding/examples/native-hello
```

It is TypeScript, laid out as [the guide](../../docs/scripting.md#getting-started) says:
[src/main.ts](src/main.ts) and its tests in `test/*.test.ts`. The game loads `src/` from this folder and
compiles it as it loads it: there is nothing to build.

Compiled as the build compiles it, on your PC: `python -I nx2/native_mods.py assets/modding/examples/native-hello --out <folder>`.
