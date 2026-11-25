# Mod inspector (`system/mod-inspector`)

A script system mod: a debugger and profiler of the mods that run. Its guide is
[assets/modding/docs/system-mods.md](../../../assets/modding/docs/system-mods.md#the-mod-inspector).

- `src/main.ts`: the mod. The game compiles it as it loads it.
- `mod.json`: its id, version, permissions and settings.
- `types/`: the API's types for your editor and TypeScript 7's `tsgo`, written by `Longshot.exe mod types`.

`Longshot.exe mod check --types` checks it, and `Longshot.exe mod test` runs `test/` in the fake game.
