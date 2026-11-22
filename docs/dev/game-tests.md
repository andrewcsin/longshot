# Game tests: the Modding API's feature tests

`tests/game-features/` is the Modding API's feature-test suite: one TypeScript mod per area (items, actors, rules, ui,
text, world, audio, content, flags, input, camera, storage, events, gfx, spawn, attach, placements, trees, assets), each with its own tests in the
mods' test format (`test/*.test.ts`, `satisfies Tests`). The same files run in two places ([testing your mod](../../assets/modding/docs/testing.md) is the
author's side):

| Where | Command | When |
|---|---|---|
| The fake game | `python -I tests/test_game_features.py` (in `tests/run_all.py`), or one area: `node assets/modding/packages/mod-tools/bin/longshot-mod.js test tests/game-features/items` | every change, through the queue as every check |
| The real game | `python -I scripts/dev.py game-tests` | on request: a game run, asked for each time |

A test that can run in both places reaches its state with the setup API (`game.loadSave("kokiri-start")`,
`game.teleport(map, position)`, `game.press`, `game.replay`, `game.waitFor`), never with the fake game's own helpers. A
test that needs those is `{ fake: true, run }`; one that only means something in the game is `{ game: true, run }`.
`tests/test_game_features.py` checks the markers as text: a both-places test that calls a fake-only helper without
looking at `game.isReal` fails it. Features not confirmed in the game yet (textShown, world.ray, the bomb fuse,
player.setPosition, actors.damaged, rules.actorLife, maxRupees, timeOfDay, saved flags) have tests written to confirm
them there; each says so in a comment, and one the build lacks (`has()` false) skips itself with the reason.

## `dev.py game-tests`

```sh
python -I scripts/dev.py game-tests                          # the whole suite
python -I scripts/dev.py game-tests tests/game-features/items   # one area (or any mod, or a folder of mods)
python -I scripts/dev.py game-tests --save kokiri-start --runtime build-linux/rt-base --dry-run
python -I scripts/dev.py game-tests --window                 # with a window, to watch it (headless by default)
```

1. Nothing is built: each mod's test files are listed (`test/**/*.test.ts`, `.mts`, `.tsx`, `.js` or `.mjs`; the plan
   of `--dry-run` names them), and the game compiles the mod's `src/` and those files itself as it loads them (`host/modapi/ts.c`), as
   the fake game does. No Node is needed for the run.
2. One game run, one job of the queue in **shared** mode, through the control bridge's supervisor (as `dev.py ab`'s
   runs), headless (`HOS_HEADLESS=1`) unless `--window`: the runtime (default `rt-<checkout>`, else `rt-base`) started
   from a copy of the repository save (`--save`,
   default `kokiri-start`) in a user folder of the run's own, with `HOS_MOD_TESTS=<target>` (the game's test mode),
   `HOS_MOD_TESTS_SAVE=<save>` and `HOS_MOD_TESTS_TIMEOUT` (`--timeout`, 1800 s). The test mode loads the newest save
   itself (Skip title screen), so no presses are scripted to reach play. Those are the run's only game switches: the
   shell's `HOS_`, `RX_`, `A64_`, `OOT_` and `LONGSHOT_` variables (but the queue's and `LONGSHOT_DEV_*`) are left out
   of it, and named, so a `HOS_MOD_TESTS_ONLY` or `HOS_HEADLESS` set there changes nothing.
3. The game runs every mod's tests and quits; it writes `results.json` and `junit.xml` into the run's own folder, the
   development folder's `runs/game-tests/<time>-<target>/mod-tests/` (a new folder each run, `HOS_MOD_TESTS_OUT`), never the
   runtime's `logs/mod-tests/`, which other runs share, and the game's log is kept beside them. They are taken only
   whole (both there and read) and when the game exited with the code they say, and each test's line is printed as
   `longshot-mod test` prints a fake-game run. `--json` prints the results instead (`longshot-mod test --game` inside a
   checkout calls this with it).

Exit status: 0 every test passed, 1 one failed, 2 the run did not finish (or its reports are not whole, or say another
exit code than the game's), 3 no mod in the target. The runtime must be a
build of this checkout (`dev.py pack`, `dev.py rt`): the test mode is the game's own code.

## How the test mode works

`host/modapi/testing.c` (the game) and `modapi/testing/runner.js` (the runner, made into `host/modapi/testing_js.h` by
`modapi/generate.py` and copied for the fake game as `lib/testing-runtime.js`):

- **The start** (`modrt_tests_args`, from `host/hos_main.c` before the options file, the sandbox and the mods are looked
  at): `--mod-tests <folder>` or `HOS_MOD_TESTS` made whole, then the switches the start already follows: `HOS_MODS`
  (the suite's folder, or a mod's parent with `HOS_MOD_TESTS_ONLY` its folder's name: `host/mods.c` looks at nothing
  else there) and `HOS_MODS_LIST` pointing at `modcache/mod-tests/mods.json`, made empty; the results' folder,
  `HOS_MOD_TESTS_OUT` else `logs/mod-tests/`, made and emptied. A path too long for the start is refused (exit 2)
  before any of them is set. A test run is dev mode
  (`modrt_dev_mode`, `host/modapi/dev.c`). The sandbox reads `HOS_MODS` and writes the list as it does for the launcher's. Every mod tested is on and granted its
  manifest's permissions (`host/mods.c` resolve_manifests, `loader.c` modrt_listed).
- **The runners** (`modrt_tests_frame`, from `loader.c`'s acquire phase): once the mods started, one mod at a time, a
  runtime of the runner's own (`tests:<id>`, the mod's folder as its root, a mod's heap and budgets), whose entry is made
  in C: it imports `longshot/testing` (resolved for a runner alone, `runtime.c`), the API's modules and each test file.
  The runner holds state, actors, items, input and camera grants and `mods.inspect` (only for the mod's log, `inspect.c`).
- **A test**: `run()` of runner.js waits for play (10 minutes at most), then runs each entry with its options; its
  `game` is a Proxy over the real-game adapter, whose fake-only names throw `FakeOnlyError`. A test ends passed, failed
  (an `AssertionError`), error (a throw, its `timeout` in frames, or a fault of the runner's runtime during it: its
  budget overrun is caught at the next frame) or skipped. The runner's frame callback settles the waits, holds the
  presses through one `input.pad.intercept` filter, and records.
- **The end**: the runner's `report()` gives the mod's JSON and JUnit; after the last mod (or a mod that did not start,
  or a runner stopped by its faults: one error each), `junit.xml` and then `results.json` are written, each whole or
  not at all, and the game quits through the control bridge's quit path, on a thread of its own, with the exit code: 2
  when a mod's results were lost to memory or the report could not be written, whatever the counts.
- **Gate 5**: nothing of it runs without `HOS_MOD_TESTS`; `modrt_tests_frame` returns at once.

The game-free checks: `tests/test_mod_tests_runner.py` (the runner in the real script runtime, `tests/modrt_test.c`:
pass, fail, timeout, fault isolation, fake-only refusals, press, loadSave, teleport, the JSON and JUnit, the exit code,
a mod that does not start, `longshot/testing` refused to a mod), `assets/modding/packages/mod-tools/test/game-test.test.mjs`
(the setup API on the fake game, the entries' options, the test files the game runs, `longshot-mod test --game`'s arguments and
command), `tests/test_dev_game_tests.py` (this command's plan, arguments and printing) and `tests/test_game_features.py`
(the suite in the fake game).

## What the game runs confirmed, and what is left

The first runs in the game (Linux, 2026-11-20) took the whole suite through: the test mode's start (the mods alone and
on, the save loaded, `mod tests:` lines in the log), the teleport by map, input replays, and the exit with its code.
Still to see there: the age switch, the unconfirmed features' own tests (above), spawn's and attach's tests, and the
two skips that need a route of their own ([tests/game-features/README.md](../../tests/game-features/README.md)).
