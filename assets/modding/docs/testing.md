# Testing your mod: the fake game and the real game

A mod's tests are one file format, run in two places:

| | The fake game | The real game |
|---|---|---|
| Command | `longshot-mod test` | `longshot mod test --game`, or `longshot mod test --live` in the running game (`longshot-mod test --game <game folder>` forwards to that game) |
| What runs it | Node, with the fake game (`@longshot/mod-tools`) | Longshot itself, in its test mode |
| Needs | Node (22 or later) and a Longshot checkout's tools, no game, no dump | the game, a save, a few minutes; no Node |
| `game` is | a `FakeGame`: you set up any state (actors, hits, texts) | the game, through the API: you reach a state by playing |
| Good for | every change, in seconds | confirming the mod does what it should in the game |

**The fake game runs the mod's code and its tests on your PC, as `npm test` does**: in Node, with your rights, and it
is not a sandbox. Run `longshot-mod test` (and `check` and `dev`) only on mods you trust
([what the tools run](tools.md#what-the-tools-run-on-your-pc)).

Write each test once. Most tests can run in both places; the setup API below is how a test gets to the state it
needs in either. A test that needs something only the fake game can make (a made-up actor, a hit of exactly 4) says so,
and runs only there.

## A test file

Tests live in `test/*.test.ts` (or `.mts`, `.js`, `.mjs`): the game also runs `.test.tsx`, which the fake game does
not, and the fake game also reads `tests/`, which the game does not, so keep to `test/` and those four for both. The default export maps each test's name to a function, or to an object with
options:

```ts
import type { Tests } from "@longshot/mod-tools";

export default {
  // in both places: the save loaded, then a teleport and a look at what the mod logged
  "logs the map it enters": async (game, assert) => {
    await game.loadSave("kokiri-start");
    await game.teleport("HyruleField_Child");
    await game.waitFor(() => game.logs.some((l) => l.text === "entered HyruleField_Child"), 300);
  },

  // the fake game only: it makes up an actor and hits it
  "counts a hit": { fake: true, run: async (game, assert) => {
    game.enterMap("test-field").setActor("deku", { type: "Enemy_DekuBaba", life: 8, maxLife: 8 });
    await game.frames(1);
    game.damage({ target: "deku", hit: 4 });
    await game.frames(1);
    assert.equal(game.logs.at(-1)?.text, "deku: 4 left");
  } },

  // the real game only, and a minute at most (in game frames)
  "lights a bomb": { game: true, timeout: 3600, run: async (game, assert) => { /* ... */ } },

  // not run, with the reason in the results
  "casts a ray": { skip: "world.ray is not in this build", run: async () => {} },
} satisfies Tests;
```

| Option | Meaning |
|---|---|
| `fake: true` | runs only in the fake game (the real game reports it skipped: "fake game only") |
| `game: true` | runs only in the real game (the fake game reports it skipped: "real game only") |
| `timeout` | the frames the test may take in the real game (default 3600, a minute at 60 fps) |
| `skip` | never runs; the reason is reported |

Inside a test, `game.isReal` tells the two apart, and `game.skip("why")` ends a test as skipped (a feature the build
lacks: `if (!game.hasFeature("world.ray")) game.skip("world.ray is not in this build")`).

Import only types from `@longshot/mod-tools` in a test (`import type`): the game has no Node. A test may import your
mod's own modules (`../src/format.js`): the game finds `../src/format.ts`, as it does for your mod's own imports.

## The setup API

The same calls in both places. In the fake game they set its state; in the real game they act through the API and the
controller, and wait for the game to answer.

| Call | The fake game | The real game |
|---|---|---|
| `await game.loadSave(name)` | Link where the repository save puts him (`kokiri-start`: Kokiri Forest, child, 3 hearts) | goes on once in play when the run started from that save (`--save name`); skipped otherwise. The game cannot load a save on request |
| `await game.teleport(map, position?)` | `enterMap(map)`, then Link placed | the Debug tab's teleport to the destination with that map, the load waited for, then `player.setPosition` |
| `await game.setPosition(pos)` | Link placed | `player.setPosition`, two frames waited |
| `await game.switchAge(age)` | the map entered at that age | the Debug tab's Switch age, the reload waited for |
| `await game.press(button, frames = 6)` | the button held on the fake pad | held through a filter on what the game reads (`input.pad.intercept`) |
| `game.hold(button, frames)`, `game.release()` | held from the next frame, not waited for | the same |
| `await game.replay(script)` | a replay played on the fake pad | the same replay, frame for frame |
| `await game.record(frames)` | what the game read, as a replay | what the player holds (before any filter, so not the setup API's own presses): play a route once by hand, replay it in a test |
| `await game.waitFor(event \| predicate, frames = 600, filter?)` | an event's next payload (`"actors.damaged"`, `"game.mapLoaded"`, `"game.textShown"`), or a predicate's first truthy value | the same, subscribed through the API |
| `game.state()`, `game.player()`, `game.actors(query?)` | the fake game's state | `game.state()`, `player.state()`, `actors.list()` |
| `game.give(item, count?)` | as `items.grant` would (your mod must hold `items.grant` there) | `items.grant` (the runner holds it) |
| `game.setFlag(name, value)`, `game.flag(name)` | the fake game's flags (a name set is made) | `game.flags.set` / `get`: only a flag the game's list has (another name is `UnknownNameError`). A flag of your mod's own for a test to set is a [content flag](content.md#flags) |
| `game.setPlayer({ life, rupees, position })` | Link's fields | `player.set`, `player.setPosition` |
| `game.logs`, `game.faults` | your mod's log and faults | your mod's log and faults from its start (the test mode keeps the last 4000 lines) |
| `await game.frames(n)`, `await game.start()` | steps the fake game | waits `n` frames; `start()` waits for play |

A replay is `HOS_INPUT_SCRIPT`'s names timed in game frames: `"<at>:<input>[+<input>...][/<frames>],..."` (frames 6
when left out). Inputs: `A B X Y L R ZL ZR PLUS MINUS LS RS LEFT UP RIGHT DOWN`, the sticks at their edge `LUP LDOWN LLEFT
LRIGHT RUP RDOWN RLEFT RRIGHT`, an axis `LX=0.5` (`LY= RX= RY=`, -1 to 1). `"0:LUP/90,100:A"` walks forward for a second
and a half, then presses A. Or give the steps: `[{ at: 0, frames: 90, left: { x: 0, y: 1 } }, { at: 100, buttons: ["a"] }]`.

What the real game refuses: the fake game's own helpers (`setActor`, `damage`, `enterMap`, `setState`, `showText`,
`setHeld`, `game.ui`, `game.input`, `game.camera`, the storage and slot helpers, `addMod`, ...). They throw
`FakeOnlyError: game.setActor: fake game only`, so a test that uses them by mistake fails at once and says why.

## Running your tests in the game

```sh
longshot mod test --game                                       # in the mod's folder: this game
longshot-mod test --game ~/Games/Longshot                      # the npm wrapper: that game's own longshot mod runs it
longshot-mod test --game "C:\Games\Longshot" --save kokiri-start
```

Nothing is built first: the game compiles your `src/` and your tests as it loads them. It starts the game in its test
mode with no window (`HOS_HEADLESS=1`; `--window` to watch it) and prints the results the way a fake-game run does. You can also start the test mode yourself:

```sh
./longshot --mod-tests ~/mods/my-mod          # or HOS_MOD_TESTS=~/mods/my-mod ./longshot
```

In its test mode the game:

- loads that mod alone (or every mod of a folder of mods), from where it is, in [dev mode](dev.md) (`dev.enabled()` true), granted what its
  manifest lists, as development mods (`LONGSHOT_DEV_MODS`): your profile's own mods are not loaded, and its
  `profile.json` is neither read nor written;
- loads your newest save, as Skip title screen does, and waits until Link is in play;
- runs each test file of `test/` (`*.test.ts`, `.mts`, `.tsx`, `.js` or `.mjs`), as it is, in a script runtime of the runner's own,
  beside your mod's, with a mod's budgets: a test that runs too long faults, fails, and the next one runs;
- writes `logs/mod-tests/results.json` and `logs/mod-tests/junit.xml` in the game folder, and quits: exit code 0 when
  every test passed, 1 when one failed, 2 when the run did not finish (`HOS_MOD_TESTS_TIMEOUT`, 3600 s), its report
  could not be written whole, or a folder's path is too long for it (the game then starts nothing).

The tests share one playthrough, in file and name order: each test reaches its own state with the setup API rather
than counting on the one before. They play the game for real: use a save you can lose, and keep a test's changes small
(a test that gives items or sets flags changes that save only if the game saves it).

`--save <name>` names the save the run starts from, for `game.loadSave(name)`: with `test --game` on a mod outside
a Longshot checkout it only tells the game which save you loaded (`HOS_MOD_TESTS_SAVE`); load that save yourself, so
it is the newest. For a mod inside the Longshot checkout the tools come from (or with `LONGSHOT_CHECKOUT` naming a
checkout), the run goes through that checkout's `dev.py game-tests` instead, which starts the game from a copy of the
repository's save, as one job of the PC's queue ([run the game for a test](../../../docs/dev/developing.md#run-the-game-for-a-test)).
A `scripts/dev.py` the tools merely find above the mod's folder is never run: in a mod someone else wrote, it would be
their code.

### In the running game: test --live

```sh
longshot mod test --live                   # in the mod's folder, beside the game longshot mod run started
longshot mod test --live --filter hearts
```

Runs the mod's tests in the game that is running, through the control bridge's `mod_test`, and the game goes on
running: no new start, no save loaded, the mod as it is now. The game must be in [dev mode](dev.md) (`longshot mod run`
starts it so) and the mod a folder mod that runs; a package or a system mod is refused. The runner is the test mode's,
with the same setup API, and the results print as `test --game` prints them; nothing is written to `logs/mod-tests/`.
`--filter TEXT` runs the tests whose name holds TEXT; `--timeout` is in seconds (600). One live run at a time.

The tests play the game you are in, from where you are: a test that teleports or gives items does it to that game.
`game.loadSave(name)` skips its test, since a live run did not start from a named save (unless the game's environment
has `HOS_MOD_TESTS_SAVE` naming it).

### What a test run grants

A test run grants each mod it tests the permissions its manifest lists, with no prompt, but of the unsafe tier
(`native`, `memory.read`, `memory.write`, `hooks.unsafe`, `exefs`) only those the player's trust file grants that mod: running
someone else's tests never gives their mod your PC. The trust file is the `trust.json` of the profile the game was started
with (`LONGSHOT_PROFILE`); a test run reads it and never writes it. Without a profile there is none, and no unsafe
permission is granted.

## What a result says

`results.json` holds every mod's tests: `{ "passed", "failed", "skipped", "exit", "mods": [{ "mod", "tests": [{ "file",
"name", "status", "message", "stack", "frames", "ms" }] }] }`, with `status` one of `passed`, `failed` (an assertion),
`error` (a throw, a timeout, a fault) and `skipped`. A mod that did not start has an `error` and no tests. `junit.xml`
is the same as JUnit XML, one testsuite a mod, for CI tools.
