# Sepia Photo

A screen effect: F7 turns the picture into an old brown print with a soft dark edge, and back. Its strength and vignette
are settings in its page of the Mods tab.

- `effects/sepia.glsl` is the shader, in the effect template ([docs/modding/gfx.md](../../../docs/modding/gfx.md));
  `effects/sepia.glsl.spv` is what `longshot-mod shaders` compiled from it, which the game checks and runs. Edit the
  `.glsl`, then run `longshot-mod shaders` (or `npm run shaders`) again: the game refuses a `.spv` made from another
  version of its `.glsl`.
- [src/main.ts](src/main.ts) makes the effect with `gfx.effect()` when the key is pressed, sets its params when a setting changes, and
  releases it on the second press.
- `test/sepia.test.ts` runs it in the fake game (`longshot-mod test`): `game.gfx.effects` is what the renderer would draw.

It is TypeScript, laid out as [the guide](../../../docs/modding/scripting.md#getting-started) says:
[src/main.ts](src/main.ts), its tests in `test/*.test.ts`, and `dist/`, built from `src/` and committed (each file's
first line says so): what the game loads from this folder. After changing `src/`, run `npm run build` here and commit
`dist/` with it.
