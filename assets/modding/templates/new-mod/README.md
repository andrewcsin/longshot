# {{title}}

A Longshot script mod (`{{id}}`), made with `longshot mod new`. It writes Link's hearts to the log when they change:
change it into your own.

- `src/main.ts`: the mod. The game compiles it as it loads it, and reloads it when a file changes.
- `test/`: its tests, for `longshot mod test --game` (in the game) and `longshot-mod test` (the fake game, on Node).
- `mod.json`: its id, version, permissions and settings (the game's [manifest](https://git.magicbean.dev/MagicBeanDev/Longshot/src/branch/main/assets/modding/docs/manifest.md)).

The game's guides are in its folder, `sdk/docs/modding/` (start with `getting-started.md`). `longshot mod where` says
where everything is; `longshot mod check`, `lint`, `dev`, `test --game` and `pack` are the loop.
