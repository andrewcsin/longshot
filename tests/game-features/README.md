# The feature-test suite

One small TypeScript mod per area of the Modding API, each with its own tests in the mods' own format
(`test/<area>.test.ts`, `export default { ... } satisfies Tests`). The same test files run against the fake game and in
the real game ([testing](../../assets/modding/docs/testing.md)). Each mod logs what it sees (`log.info`), and its tests read
those lines (`game.logs`) in both places.

| Area | What it covers |
|---|---|
| `actors` | `list()`, spawned/died/removed, `damaged`, lifted/thrown/dropped, a bomb's fuse (`light`), the writes |
| `audio` | a sound of the mod's folder decoded, voices played, placed (`playAt`) and changed; the Sound volume |
| `camera` | `camera.state()`, `override()` moved, turned and released, under the claim `camera` |
| `content` | the content stage (an item, an actor, a place, a text) and the entry's `read` and `grant` of its own content |
| `events` | `frame` before `update`, `mapLoading`/`mapLoaded`, `saveWriting`, `paused`, the time of day, `time`, `game.after`, `lifecycle.stopping`, `dev.enabled` |
| `flags` | `game.flags` (Link's life), `flagChanged`, a `content.flag` of the mod's, `storage.save.flags` and their reset at a load |
| `gfx` | a screen effect (`gfx.effect`: the sepia shader of assets/modding/examples/sepia-photo), `info()`, `set`, `setEnabled`; world shapes |
| `input` | an action from a keybind, `pad.state`, `pad.intercept`, `press`, `rumble`; the setup API's replay and record |
| `items` | `items.grant` and `granted`, `held`, `checked`; the wallet's size (`maxRupees`) |
| `rules` | `damageTaken`, `damageDealt`, `remove`, `actorLife`, `rewards` |
| `storage` | the global, profile and save scopes, keys and sizes, the data version, `save.slot()`, `save.loaded` |
| `text` | `game.textShown`'s filter; `content.read`'s `actorName` and `text` |
| `ui` | a HUD that follows the game (`useGame`), a window opened and closed, a button |
| `world` | `player.setPosition`, the teleport, `world.ray`, `world.sphereCast` and `overlapSphere` |
| `spawn` | `actors.spawn` (the game's create, from Link's update) settling with the key, `remove`, a type the game lacks, a map change taking what was spawned |
| `placements` | `content.read.placements` (Kokiri Forest's placements with a drop, a map the game lacks) and a reward on a chest found so, by its id: what a randomizer is built on |
| `trees` | `content.tree`'s new nodes (`add`): the tree's files, and in the game an Octorok copy whose tree runs a new sequence and a OneShot first, spawned, watched (it rose, it stayed) and kept over a map change (UNCONFIRMED in the game) |
| `assets` | a skin (`content.actor`'s PNG on the copied cucco's body) and an animation file first in its AnimationResources (UNCONFIRMED in the game) |
| `attach` | `actors.attach` (a pot on Link's bone, the game's model bind), `detach`, `attached()`, a pot the game holds refused, one that goes; `actors.answer` (an Octorok's tree takes the mod's isDead answer, as the mod's log says; not that it dies) |

## Skips that need a route of their own

Two tests skip in the game until each has a route that makes its moment happen (the first game run, 2026-11-20):

- `actors.damaged in the game`: no hit came in 15 s beside the `Enemy_Skullwalltula` it waits by (it did not attack);
  it needs a place where an enemy reliably hits Link, or Link one.
- `the bomb fuse`: the bomb bag and bombs were given, but bombs are not on X, so pressing X takes none out; it needs
  bombs put on a button first.

## Where each test runs

- A test written `"name": async (game, assert) => ...` runs in both places. It reaches the state it needs only with the
  setup API (`loadSave("kokiri-start")`, `teleport`, `setPosition`, `press`, `replay`, `waitFor`, `give`, `setFlag`) and
  reads with `state()`, `player()`, `actors()`, `flag()`, `logs`; where it must, it branches on `game.isReal`.
- A test that runs in the game sets only flags the game's list has (`game.setFlag` is `game.flags.set` there, and a name
  the list lacks is `UnknownNameError`; the fake game makes any flag it is given): the game's own (`PlayerStatus.Life`),
  or the mod's own content flags, which a mod whose tests ask it for steps declares in its content module (spawn and
  attach: `src/content.ts`, named `M<word>.<id>`). `tests/test_game_features.py` checks it as text.
- `{ fake: true, run }`: the fake game only (it uses the fake game's own helpers: `setActor`, `damage`, `enterMap`,
  `setHeld`, `showText`, `game.ui`, `game.gfx`...). They throw `FakeOnlyError` in the game.
- `{ game: true, run }`: the game only (a route that only means something there). Skipped in the fake game.
- A test marked `UNCONFIRMED in the game` in a comment checks a feature no game run has confirmed yet; its first run in
  the game does. Some skip themselves with a reason (`game.skip`): `game.textShown` while `has()` is false for it (and
  `world.ray` on a build without it), the bomb fuse when no bomb comes out, `actors.damaged` and `actorLife` when nothing near the route has health.

## Running it

Against the fake game, one area (Node 22 or later; the fake game compiles the TypeScript with `oxc-transform`, which
`@longshot/mod-tools` brings, as the game compiles it with oxc):

```sh
node assets/modding/packages/mod-tools/bin/longshot-mod.js test tests/game-features/<area>
```

`tests/test_game_features.py` (in `tests/run_all.py`) runs every area that way. In the game, the whole suite, through
the PC's job queue, from the repository save `kokiri-start` (ask before a game run):

```sh
python -I scripts/dev.py game-tests
```

Nothing is built: each mod ships `src/` and `test/`, and the game compiles both as it loads them (`"entry":
"src/main.ts"`), as the fake game does. Map names are the game's own as the debug teleport names them (`KokiriForest_Child`, `HyruleField_Child`,
`LostWood_Child`); item and actor names are the ones the repository's examples and docs already use.
