# Example mods

Thirteen example script mods live in [`modapi/examples/`](../../modapi/examples), each with its `mod.json`, its code, its
tests in the fake game and a README. They use only API 0.1 (the [reference](reference.md)), and hold no game data: map
and flag names and placement ids in them are made up; item names are the game's own actor names, which the repository
already holds ([items.md](../dev/reference/items.md)).

Seven are **TypeScript**, laid out as [the guide](scripting.md#getting-started) says: `src/main.ts`, tests in
`test/*.test.ts`, the recommended `tsconfig.json`, a `package.json` with `typescript` (6.0.3) and the two `@longshot`
packages as devDependencies, and `"entry": "dist/main.js"` in `mod.json` (heart-log, speedrun-timer, flag-tracker,
rupee-alarm, echo-client, worker-sum and lib-and-dependent's two mods). `dist/` is committed only where Longshot's own checks need a runnable file with no
compiler: heart-log (run in the game's real runtime by `tests/test_modrt.py`) and lib-and-dependent's two mods (packed
by `tests/test_mod_examples.py`); each built file's first line says it is built from `src/`. The others ignore `dist/`.
save-tally, rupee-rain, item-tracker, check-gift, turbo-remap, photo-mode, damage-tuner, enemy-hud, enemy-names, minimap
and sepia-photo are plain JavaScript (each a mod with no build), link-hud is TSX
compiled by `tsc` to its `main.js` (committed), and **misbehaving and ui-cases stay plain
JavaScript on purpose**: they pass the API wrong things, which TypeScript would mark.

Run an example's tests in its folder after `npm install` (`npm test`, and `npm run check` for the types), or from the
root of a Longshot checkout with no install, on Node 22.13 or later (which compiles TypeScript itself; the JavaScript
mods need only Node 22):

```sh
node modapi/packages/mod-tools/bin/longshot-mod.js test modapi/examples/<folder>
```

`tests/test_modapi_schema.py` runs every example's tests this way when Node is there, and skips them, saying so, when
it is not, or when an example is TypeScript and there is no compiler (exit 77). For an example with a committed
`dist/` it also runs `longshot-mod build --check`: `dist/` must be what the build makes from `src/`. After changing such
an example's `src/`, run `npm run build` in its folder and commit `dist/` with it.

| Example | What it shows | Its tests |
|---|---|---|
| [heart-log](../../modapi/examples/heart-log) | The smallest useful mod, the one [the guide](scripting.md) walks through: imports of the API's modules, one permission, the two features it requires, an `update` listener reading `player.state()` (null when there is no Link), and the TypeScript layout (`src/` built to `dist/`) | `node modapi/packages/mod-tools/bin/longshot-mod.js test modapi/examples/heart-log` |
| [speedrun-timer](../../modapi/examples/speedrun-timer) | Both events of a frame, each for its job (`frame` counts time, `update` reads `state()`), map changes and modes, and `requires` for the features it cannot do without | `node modapi/packages/mod-tools/bin/longshot-mod.js test modapi/examples/speedrun-timer` |
| [save-tally](../../modapi/examples/save-tally) | [Storage](storage.md) in its three scopes, each a `Store` (`global`, `profile`, `save` of `longshot/storage`): per save (committed when the game saves, back with a reload, copied and deleted with the slot), across all saves, per mod list; a migration by `dataVersion` when the mod starts and at `save.loaded`, and a newer version's data refused (`NewerDataError`) | `node modapi/packages/mod-tools/bin/longshot-mod.js test modapi/examples/save-tally`; in the real runtime: `python -I tests/test_modstore.py --cc gcc` |
| [flag-tracker](../../modapi/examples/flag-tracker) | `flags` read safely (`has` before `get`), reporting changes rather than every frame, and a fallback with `has()` where a build cannot read flags | `node modapi/packages/mod-tools/bin/longshot-mod.js test modapi/examples/flag-tracker` |
| [item-tracker](../../modapi/examples/item-tracker) | `checked` and `granted` of `longshot/items`, two events for two things (a chest opened, and its item), the game's own names and reasons, `held()` asked once, and a fallback per event with `has()` | `node modapi/packages/mod-tools/bin/longshot-mod.js test modapi/examples/item-tracker` |
| [check-gift](../../modapi/examples/check-gift) | A multiworld client's core: `grant(item, { key })` with a key that makes a grant once only, its queue (given in play only, one a frame), `granted` naming the mod and the key, and a save loaded before the game saved giving the grant again | `node modapi/packages/mod-tools/bin/longshot-mod.js test modapi/examples/check-gift` |
| [lib-and-dependent](../../modapi/examples/lib-and-dependent) | [Mods together](mods-together.md): a library with `"exports"` and an event, a mod that imports it (`import { count } from "mod:local/example-lib"`, a Promise answered at the serial phase) and hears the event, the library's published `dist/mod.d.ts`, `ModCallError` when the library has stopped; tests with `game.addMod` and `game.fakeMod`; and manifest variants the resolver refuses or reorders (too old, pinned, missing, off, optional, incompatible, a cycle and its fix with `~`) | `node modapi/packages/mod-tools/bin/longshot-mod.js test modapi/examples/lib-and-dependent/lib` and `node modapi/packages/mod-tools/bin/longshot-mod.js test modapi/examples/lib-and-dependent/dependent`; the resolver cases and the packages: `python -I tests/test_mod_manifest.py --cc gcc` and `python -I tests/test_mod_examples.py --cc gcc` |
| [rupee-alarm](../../modapi/examples/rupee-alarm) | [Declared settings](settings.md) of every type, read with `longshot/settings` and heard with `changed` (typed by `longshot-mod types`), an optional permission asked for with `permissions.request` and awaited, timers in real time (`time.every`) and game time (`game.after`), and `dev.keep` across a [hot reload](dev.md) | `node modapi/packages/mod-tools/bin/longshot-mod.js test modapi/examples/rupee-alarm` |
| [echo-client](../../modapi/examples/echo-client) | [The network](net.md): a server declared in `"net"` (the permission `net:wss://echo.example.org`), `connect()` and a `Socket`'s `message` and `closed`, waiting longer before each new try, a refused permission never retried, a `LimitError` for a line over 1 MiB; tests against the fake game's `game.net.server(origin)` | `node modapi/packages/mod-tools/bin/longshot-mod.js test modapi/examples/echo-client` |
| [worker-sum](../../modapi/examples/worker-sum) | [Workers](workers.md): `start()` of `longshot/worker`, messages both ways, a throw in the worker heard as `error`, the worker's log lines its mod's | `node modapi/packages/mod-tools/bin/longshot-mod.js test modapi/examples/worker-sum` |
| [rupee-rain](../../modapi/examples/rupee-rain) | Changing the game with `state.write` ([Writes](writes.md)): `player.set({ rupees })` clamped to its range before the write, `flags.set` on a switch, waiting outside play (a write there returns false), a write landing after update, and `game.writes` in its tests | `node modapi/packages/mod-tools/bin/longshot-mod.js test modapi/examples/rupee-rain` |
| [damage-tuner](../../modapi/examples/damage-tuner) | [Data rules](rules.md): `damageTaken.add` and `damageDealt.add` with a scale, a cap and a `where` (`sourceKind`, `damage`), `Rule` handles removed and put back when a declared setting changes (`useSetting`, with its default on a build without mods' settings), rules reaching the game at the frame's end and going with the mod | `node modapi/packages/mod-tools/bin/longshot-mod.js test modapi/examples/damage-tuner` |
| [enemy-hud](../../modapi/examples/enemy-hud) | [Actors](actors.md): `list()` read in `useGame` with an equality of its own, an actor's `key` as a list's key, `died` counted once, and a filtered event (`spawned.on(fn, { type })`), on a HUD | `node modapi/packages/mod-tools/bin/longshot-mod.js test modapi/examples/enemy-hud` |
| [enemy-names](../../modapi/examples/enemy-names) | Labels over the world ([World](ui.md#world-labels-over-the-world)): each enemy within 25 m of Link gets a `World` root following its actor (the game places it each frame with no script running), its name made from its type and its health as a `Progress`; mounted and unmounted as enemies come and go, sent again only when a health changes | `node modapi/packages/mod-tools/bin/longshot-mod.js test modapi/examples/enemy-names` |
| [pack-heal](../../modapi/examples/pack-heal) | [Writes to actors](actors.md#writes): `actor.setLife(n)` (the permission `actors.write`) when `died` fires, kin found with `list({ type })` and their positions, a write taken at the call and made by the game at the actor's next update (seen the next frame), and `game.actorWrites` in its tests | `node modapi/packages/mod-tools/bin/longshot-mod.js test modapi/examples/pack-heal` |
| [spin-lift](../../modapi/examples/spin-lift) | [An actor's other fields](actors.md#what-an-actor-reads) and the game's own setters: `rotation` read and `actor.setRotation` (Octoroks near Link turn to face him), `actors.thrown` with the throw's velocity and `actor.setVelocity` (a throw flies higher), `lifted` and `dropped` logged; `setActor`'s `rotation`, `lift` and `body` in its tests | `node modapi/packages/mod-tools/bin/longshot-mod.js test modapi/examples/spin-lift` |
| [chest-swap](../../modapi/examples/chest-swap) | [Rewards](rules.md#rewards), the smallest randomizer: `rewards.add({ where: { location }, give: { item } })` at the mod's start, the claim `items.rewards` (in the manifest's `claims`, taken by the first reward, a second holder refused with `ClaimError`), `"multiplayer": "all"`, and `game.dropFor()` in its tests | `node modapi/packages/mod-tools/bin/longshot-mod.js test modapi/examples/chest-swap` |
| [minimap](../../modapi/examples/minimap) | Free drawing and pictures ([Mods' UI](ui.md#free-drawing-canvas)): a `Canvas` drawing Link and the actors around him from `list()` as dots, drawn again only when a dot moved a pixel (`useGame` with an equality of its own); an `Image` of the mod's own PNG (`images/badge.png`, made for it) and an `Icon`; its tests read the draw list (`game.ui.canvas()`) and the image (`game.ui.image()`) | `node modapi/packages/mod-tools/bin/longshot-mod.js test modapi/examples/minimap` |
| [link-hud](../../modapi/examples/link-hud) | A UI in TSX ([Mods' UI](ui.md)): Link's hearts and rupees on the HUD through `useGame`, a window with a `List` and a `Button` that a key the player binds (F7, `longshot/input`'s `action`) opens and closes, without taking the game's input, `useState`, `useRef`, `useEffect`, style tokens; `tsconfig.json` with `jsxImportSource: "longshot/ui"`, the source in `src/` and the compiled `main.js` | `node modapi/packages/mod-tools/bin/longshot-mod.js test modapi/examples/link-hud` |
| [turbo-remap](../../modapi/examples/turbo-remap) | The controller ([Input](input.md)): a filter on what the game reads (`input.pad.intercept`: L+R as ZL, a stick mirrored), an action from a keybind setting with its key and its controller chord (`consume` keeps the chord from Link), timed presses and a rumble, and `game.input` in its tests | `node modapi/packages/mod-tools/bin/longshot-mod.js test modapi/examples/turbo-remap` |
| [photo-mode](../../modapi/examples/photo-mode) | The camera ([Camera](camera.md)): `camera.override` under the claim `camera`, an exclusive filter (the claim `input.pad`) that flies it with the sticks and keeps the controller from Link, a pointer capture for the mouse, `game.pause` and `hideGameHud` where the build can (not yet: `has()` and `NotAvailableError`), every handle released on the way out, and a second mod's claim refused | `node modapi/packages/mod-tools/bin/longshot-mod.js test modapi/examples/photo-mode` |
| [sepia-photo](../../modapi/examples/sepia-photo) | A screen effect ([Screen effects](gfx.md)): `effects/sepia.glsl` in the effect template, compiled beside it by `longshot-mod shaders`, made with `gfx.effect` on a key, its params set by name from two slider settings (`set`), released on the second press; `game.gfx` in its tests | `node modapi/packages/mod-tools/bin/longshot-mod.js test modapi/examples/sepia-photo` |
| [memory-viewer](../../modapi/examples/memory-viewer) | [The unsafe tier](unsafe.md): `read()` and `regions()` of `longshot/memory` in a window that shows memory as hex, a read a frozen `ArrayBuffer` copy, `MemoryError` and its `reason` for a range the game was not given or Longshot's own; tests against the fake game's `game.memory` | `node modapi/packages/mod-tools/bin/longshot-mod.js test modapi/examples/memory-viewer` |
| [site-event](../../modapi/examples/site-event) | A mod's own hook site ([the unsafe tier](unsafe.md)): a `sites.toml` row found by its signature with `builds`, a worker event told at the next frame, `listen()` and `sites()` of `longshot/hooks`; tests with `game.sites.reach` and `notBuilt` | `node modapi/packages/mod-tools/bin/longshot-mod.js test modapi/examples/site-event`; the table against a game on this PC: `python -I nx2/mod_sites.py modapi/examples/site-event` |
| [native-hello](../../modapi/examples/native-hello) | A native source mod ([native mods](native.md)): C in `native/` compiled by the player's build into a library of its own, its entry logging, a frame callback, a named site heard from the game's threads, and `add()` called from its script through `longshot/native`; tests with `game.native.register` | `node modapi/packages/mod-tools/bin/longshot-mod.js test modapi/examples/native-hello`; the C as the build compiles it: `python -I nx2/native_mods.py modapi/examples/native-hello --out <folder>` |
| [misbehaving](../../modapi/examples/misbehaving) | **A test mod, never to be published**, in plain JavaScript on purpose. It breaks each rule on purpose: its tests check `PermissionError`, a flooded log (dropped and counted, never thrown), a `Timeout`, `ArgumentError` (a wrong type, a missing argument, a lone surrogate, an option `on()` does not have), the frozen API, refused writes (`WriteRefusedError`, an out-of-range `ArgumentError`, `false` outside play), a thrown error, `has()` false for a name that is no feature, and the mod stopped after 3 faults in a minute | `node modapi/packages/mod-tools/bin/longshot-mod.js test modapi/examples/misbehaving` |
| [ui-cases](../../modapi/examples/ui-cases) | **A test mod, never to be published.** The reconciler's rules, one case each, picked by a setting: keys that move without being made again, an idle tree that sends nothing, effects and their cleanups, a component that throws, hooks out of order, `useFrame`, `useGame`, `useSetting`, a slot filled, text typed and a list's item chosen, a batch the host refuses, a `Canvas` drawn when it renders and sent only when its list changed (its clips, its caps, an `onDraw` that throws), an image that fails and an icon name refused | `node modapi/packages/mod-tools/bin/longshot-mod.js test modapi/examples/ui-cases` |

To start a mod of your own, copy heart-log (or the example closest to what you want), change its `id` and `name`, and
point its `package.json`'s `file:` paths at your Longshot checkout.
Do not copy misbehaving or ui-cases.

## What API 0.1 does not have yet

Writing the examples found these gaps; each arrives with a later namespace ([the API schema](api-schema.md#where-the-later-namespaces-go)):

- **A version range.** A dependency takes one operator (`>= 1.1.0`) and an id may not be listed twice, so an upper
  bound cannot be written beside a lower one.
- **The spec's other permissions.** API 0.1 has `state.read`, `storage` (save-tally), `state.write` (rupee-rain,
  damage-tuner), `items.read` (item-tracker), `items.grant` (check-gift), `input.read`, `input.write` (turbo-remap),
  `camera.write` (photo-mode), `actors.read` (enemy-hud), `actors.write` (pack-heal, spin-lift), the UI's, and the network's
  `net:<origin>` (echo-client), `net:*` and `net.lan`.
- **Labels drawn inside the world.** enemy-names puts a `World` label over each enemy, drawn over the picture and hidden
  when its point is behind the scene (`occlude`, [World](ui.md#world-labels-over-the-world)); one cut by a wall's edge,
  drawn in the scene itself, waits for the world layer.
- **Pausing the game and hiding its HUD.** photo-mode asks for both where the build can; no build can yet
  ([Camera](camera.md#pausing-the-game-and-hiding-the-hud)).
- **The player's own bindings for an action.** An action's key is its keybind setting's default until the settings
  service keeps the player's choice; its controller chord is the manifest's `pad`.
- **A non-finite number argument.** The writes take whole numbers (`int`) only, so a mod cannot pass `NaN` or an
  infinity to a `number` parameter: misbehaving shows that check on the fake game's own `setPlayer` and `setState`.
- **Hearts, the wallet and Link's position.** rupee-rain fills to 999 rather than the wallet's size (not read yet),
  heart containers are denied until `items.grant`, and Link cannot be moved ([Writes](writes.md#not-written-and-why)).
- **A Promise.** `items.grant` cannot return one yet (the bindings have no asynchronous call): it says `queued` or
  `known`, and the mod hears its grant arrive through `items.granted`, with its `mod` and `key`.
