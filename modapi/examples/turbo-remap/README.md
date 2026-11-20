# Turbo Remap

An example of `longshot/input` ([the input guide](../../../docs/modding/input.md)): a filter that remaps L+R to ZL and
flips the left stick while the D-pad's down is held, and an action (the keybind setting `turbo`: the T key, or ZL+ZR)
that taps A eight times a second while held, with `consume` so its chord does not also reach Link.

```sh
node modapi/packages/mod-tools/bin/longshot-mod.js test modapi/examples/turbo-remap
```

It is TypeScript, laid out as [the guide](../../../docs/modding/scripting.md#getting-started) says:
[src/main.ts](src/main.ts), its tests in `test/*.test.ts`, and `dist/`, built from `src/` and committed (each file's
first line says so): what the game loads from this folder. After changing `src/`, run `npm run build` here and commit
`dist/` with it.

Permissions: `input.read` and `input.write`.
