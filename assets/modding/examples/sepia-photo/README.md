# Sepia Photo

A screen effect: F7 turns the picture into an old brown print with a soft dark edge, and back. Its strength and vignette
are settings in its page of the Mods tab.

- `effects/sepia.glsl` is the shader, in the effect template ([assets/modding/docs/gfx.md](../../docs/gfx.md));
  `effects/sepia.glsl.spv` is what glslang compiled from it, which the game checks and runs. Edit the `.glsl`, then
  compile it again with the pinned glslang 16.6.0 (`glslangValidator -V -g -S frag --target-env vulkan1.0 -o
  effects/sepia.glsl.spv effects/sepia.glsl`, as [gfx.md](../../docs/gfx.md) says): the game refuses a `.spv` made
  from another version of its `.glsl`.
- [src/main.ts](src/main.ts) makes the effect with `gfx.effect()` when the key is pressed, sets its params when a setting changes, and
  releases it on the second press.
- `test/sepia.test.ts` runs it in the fake game (`Longshot.exe mod test`): `game.gfx.effects` is what the renderer would draw.

It is TypeScript, laid out as [the guide](../../docs/scripting.md#getting-started) says:
[src/main.ts](src/main.ts) and its tests in `test/*.test.ts`. The game loads `src/` from this folder and
compiles it as it loads it: there is nothing to build.
