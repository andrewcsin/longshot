# Modding Longshot

> **Script mods are a preview (API 0.x): the game loads and runs them, but they have not been played with yet.** File
> mods work today.

Two kinds of mod, at two stages:

| Kind | State | Read |
|---|---|---|
| **File mods**: folders whose `romfs` replaces or adds the game's files (textures, models, text, sounds) | Work today | [Using mods](../user/using-mods.md) (players), [the file contract](../dev/reference/mods.md) (authors) |
| **Texture packs**: your own PNG images named for the game's textures, swapped in by the renderer at any resolution (no RomFS file changes) | Preview: read and replaced, not yet confirmed in a game run for every texture | [Texture packs](textures.md) |
| **Script mods**: JavaScript or TypeScript that reads the game and reacts to it, through the `longshot` API and with the player's permission | Preview: the API, its types and a fake game to test against; the game runs them (not yet played with) | [The author's guide](scripting.md) |

For script mod authors:

- [The author's guide](scripting.md): getting started in TypeScript (or plain JavaScript), building, testing with the
  fake game, packing, the API with worked examples,
  permissions, and when your code runs.
- [The reference](reference.md): every namespace, function, event and type. Generated from the API's schema.
- [Permissions](permissions.md): what each permission tells the player, and what needs it. Generated too.
- [Storage](storage.md): a mod's own data (`longshot/storage`) in three scopes, each a `Store` (with the mod, with the
  mod list, with the save slot), its quotas, when save data is committed, `save.loaded`, and migrating it.
- [Writes](writes.md): changing the game with `state.write`: what a mod may write, the flags it may not, and what
  a write means for a save.
- [Mods' UI](ui.md): components in TSX, the elements, hooks, the HUD, windows, the settings page and slots, style,
  performance, and testing a UI in the fake game.
- [Items](items.md): checks, items reaching the inventory, and giving items, for trackers and multiworld clients.
- [Content](content.md): adding to the game: new items, actors, models, placements in maps and texts, declared by a
  content module once at the start and made of the player's own game files.
- [Settings](settings.md): a mod's declared settings in `mod.json`, drawn by the game in the Mods tab, read and heard
  with `longshot/settings`, typed by `longshot-mod types`, kept per scope.
- [When the player turns your mod off](lifecycle.md): script mods switched in the Mods tab while the game runs,
  `longshot/lifecycle`'s `stopping`, what is kept (storage, settings, grants) and what is not, and which mods wait for a
  restart instead.
- [Dev mode](dev.md): `HOS_MODS_DEV=1`, a folder mod reloaded when its files change, `dev.keep`, the dev overlay, and
  timers.
- [The tools](tools.md): `longshot-mod dev` (the loop with the game), `lint`, `add` (another mod as a dependency),
  `publish` (a release, ready for the portal) and `sites port` (an unsafe mod's sites in another game build).
- [Input](input.md): the controller (`longshot/input`): actions from keybind settings, the pad as the game reads it, a
  filter on what the game reads, timed presses, rumble, and the mouse for a mod's own window or camera.
- [Camera](camera.md): the camera (`longshot/camera`): its view each frame, an override under the claim `camera`, and
  the pause and HUD a photo mode asks for.
- [Rules](rules.md): data rules (`longshot/rules`), values the game applies on its own threads: the damage Link takes
  and deals, how several mods' rules combine, and testing them.
- [Audio](audio.md): the mod's own sounds (`longshot/audio`): WAV and Ogg Vorbis files of its folder, played as they
  are or placed in the world and heard from the camera, its Sound volume in the Mods tab, and its limits.
- [Actors](actors.md): the game's live actors (`longshot/actors`): a frozen list each frame, handles, and their
  spawned, removed and died events with filters.
- The world (`longshot/world`): `ray(from, to)` against the game's own collision. No game build answers it yet
  (`has("world.ray")` is false and a call throws `NotAvailableError`); the [reference](reference.md) has its record, and
  the fake game casts against a world a test gives it (`game.allowRay`).
- [The game's moments](game-events.md): `mapLoading` and `mapLoaded`, `saveWriting`, `flagChanged` for the flags a
  listener names, and the `textShown` filter (not in the game yet), of `longshot/game`.
- [Mods working together](mods-together.md): a library's exports (`import ... from "mod:owner/name"`), mods' events,
  registries several mods add to, and claims.
- [System mods](system-mods.md): the mods that ship with Longshot (`system/<id>`), how the game trusts them (the
  build's hash of their files), the system-only permissions `mods.inspect` and `mods.control`, and the built-in mod
  inspector (F8).
- [The network](net.md): WebSockets and HTTPS to the servers a manifest declares and the player grants.
- [Workers](workers.md): heavy work on a thread of its own, by messages.
- [Screen effects](gfx.md): a mod's own GLSL fragment shader over the picture (`longshot/gfx`), before or after the
  upscaler: the template, `longshot-mod shaders`, the points, the GPU time budget and the permission `gfx.shader`.
- [World drawing](world.md): lines, boxes, rings and billboards drawn inside the 3D scene (`gfx.world` of `longshot/gfx`),
  tested against the scene's depth, following an actor with no script running; the permission `gfx.world`.
- [Unsafe mods](unsafe.md): the game's memory by address (`longshot/memory`), its files (`longshot/romfs`) and a mod's
  own hook sites (`sites.toml`, `longshot/hooks`), marked Unsafe, for players and authors.
- [Native source mods](native.md): C or C++ in a mod's `native/` folder, compiled by the player's build into a library beside the game, called through `longshot/native`; it runs as the player
- [The example mods](examples.md): thirty-one examples with their tests, eight in TypeScript, from
  [`heart-log`](../../modapi/examples/heart-log), a complete small mod, to a library with a mod that calls it, a
  WebSocket client, a worker, a TSX HUD, and test mods that break every rule. Every one: heart-log, speedrun-timer,
  save-tally, flag-tracker, item-tracker, check-gift, seven-rupee, lib-and-dependent, rupee-alarm, echo-client,
  worker-sum, rupee-rain, damage-tuner, enemy-hud, enemy-names, pack-heal, spin-lift, chest-swap, minimap, link-hud,
  turbo-remap, photo-mode, sepia-photo, debug-hitboxes, map-journal, sound-cues, memory-viewer, site-event, native-hello, misbehaving
  and ui-cases.

For people working on Longshot itself: [The API schema](api-schema.md) explains how the API is defined, what is
generated from it, and where the next namespaces go. [The UI channel](ui-channel.md) is the channel between a mod's UI and the
renderer: the ops, the events, the caps, the elements and their props, and how mods fill each other's slots. [The hook sites](../dev/reference/hooks.md) are how the engine (and, later, a
mod) hooks a place in the game's code: the site tables per game build, the forms, inline data rules, and how to add a
site. The design is the wiki's
[Modding API Spec](https://git.magicbean.dev/MagicBeanDev/Longshot/wiki/Modding-API-Spec), and the order of work its
[Plan](https://git.magicbean.dev/MagicBeanDev/Longshot/wiki/Modding-API-Plan).
