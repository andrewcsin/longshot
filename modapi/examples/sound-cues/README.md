# Sound Cues

An example of `longshot/audio` ([the audio guide](../../../docs/modding/audio.md)): a chime where an enemy dies, placed on
its actor (`playOn`: heard from the camera, to the left or the right and quieter far away, following it while it falls),
and a ping on the keybind setting `ping` (F7 until the player changes it). Both files are in its own folder
(`sounds/chime.ogg`, Ogg Vorbis; `sounds/ping.wav`, 16-bit PCM), loaded at the start and decoded off the game's thread; a
voice played before its sound is ready waits for it. The game adds a Sound volume row to its page in the Mods tab.

```sh
node modapi/packages/mod-tools/bin/longshot-mod.js test modapi/examples/sound-cues
```

It is TypeScript, laid out as [the guide](../../../docs/modding/scripting.md#getting-started) says:
[src/main.ts](src/main.ts), its tests in `test/*.test.ts`, and `dist/`, built from `src/` and committed (each file's
first line says so): what the game loads from this folder. After changing `src/`, run `npm run build` here and commit
`dist/` with it.

Permissions: `audio`, `actors.read` (the enemies' deaths), `input.read` (the key).

The two sounds were made for this example with FFmpeg's sine generator (a two-tone chime and a short ping, faded out):
nothing in them comes from the game.
