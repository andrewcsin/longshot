# Dev mode: hot reload and the dev overlay

Start the game with `HOS_MODS_DEV=1` and a script mod that is a **folder** in the game's `mods` folder (not a packed
`.lsmod`) reloads by itself when its files change: edit, `longshot-mod build`, and the game runs the new code a moment
later, without a restart and without leaving the place you were testing. The example is
[rupee-alarm](../../modapi/examples/rupee-alarm).

```sh
HOS_MODS_DEV=1 ./longshot            # Linux
set HOS_MODS_DEV=1 && longshot.exe   # Windows (cmd)
```

Dev mode is for authors. Players never need it, and nothing in it changes what a mod may do: its permissions, budgets
and limits are the same.

## What a reload does

The game watches each folder mod's files from its first start (every half second, by name, size and time; dot files,
and `src/`, `test/` and `node_modules/` at the top, are left out, so a build is what reloads it, not each save of a
source file; the folder that holds the entry, `src/` for `"entry": "src/main.js"`, is watched all the same). When they
change, and a later walk finds them the same again (a build still writing changes them each walk) with 0.3 s gone, at
the end of a frame:

1. `dev.reloading` fires (order 17, after `update`, the settings' and permissions' events and the input's), with
   `{ reason: "files" }`, or `"request"` for Shift+F8;
2. the values the mod keeps with `dev.keep` are taken (as JSON);
3. the mod stops as when it is turned off ([lifecycle](lifecycle.md), without `lifecycle.stopping`): every subscription and timer ends, its UI is unmounted, its Promises stay
   pending for ever, and what the `dev.reloading` listener asked to write is not made;
4. its entry module runs again from its files, in a new runtime, at the next frame, with
   `script runtime: <id>: reloading (its files changed)` in the log.

The game's state, the mod's [storage](storage.md) and its [settings](settings.md) stay as they are: a reload is the
same mod starting again in the same game. Its `mod.json` is not read again: a change of its permissions, settings or
entry takes a restart of the game. It starts with the permissions granted *now*: one the player took back in the Mods
tab since is not there, and one they granted is.

A mod whose entry failed, or that stopped (its faults, or a reload's new code that throws), stays watched: its next
change starts it again, with `script runtime: <id>: starting again (...)` in the log. In dev mode the mod's
`log.debug` lines are in the game's log too (`mod runtime: <id>: debug: ...`).

## Source maps

A mod built from TypeScript (or bundled) runs JavaScript that is not what you wrote. When the mod ships a source map,
the game names your file in its stack lines: a fault's line in the log and on F8, a `log.warn(err)` or `log.error(err)`
with the error's stack, and the [mod inspector](system-mods.md)'s logs.

```text
script runtime: mooki/tracker: fault in longshot/game update listener: TypeError: cannot read property 'life' of null (at tick (src/main.ts:12:5 (dist/main.js:40:3)))
```

- The map of a module is the one its last line names (`//# sourceMappingURL=main.js.map`, a path relative to the module,
  or a `data:application/json;base64,` URL), else `<module>.map` beside it (`dist/main.js.map`). Inside the mod's
  folder only, 8 MB at most, version 3 (not an index map with `sections`). `longshot-mod build --source-maps` writes them;
  tsc's `sourceMap` and esbuild's `--sourcemap` too.
- Nothing is read until a line of your mod holds a frame of one of its modules; then that module's map is read once and
  kept while the mod runs. A mod with no map costs nothing; a map that cannot be read is said once in the log (`the
  source map of dist/main.js is left out: ...`) and the lines keep the built file's places.
- `info` and `debug` lines are not looked at: log the error with `warn` or `error` to get its places mapped.
- The fake game (`longshot-mod test`) maps a fault's stack and a warning the same way, for a mod that runs its built
  files.

## Keeping state across a reload

```ts
import dev from "longshot/dev";

const state = dev.keep("state", () => ({ told: false, alarms: 0 }));
state.alarms += 1;   // the same object for the rest of this instance
```

`dev.keep(key, init)` gives the value kept under `key` by the last instance of the mod in this session, or `init()`'s
when there is none (a first start, or without dev mode). Within an instance it is the same object each time, so
changing it changes what is kept. At a reload it is copied as a [value](reference.md#values) (JSON), so keep plain data:
a function, a `Map` or a class instance is not kept (the log says so, and the next instance gets `init()`'s). Keys are
1 to 256 bytes, 256 keys a mod. Without dev mode it simply calls `init` once per key; `dev.enabled()` says which.

`dev.reloading` is the place to save what a reload would lose, or to log what the instance did.

## The dev overlay

In dev mode **F8** shows and hides the overlay: each running script mod's script time (this frame, its average and its
most), its heap, its live subscriptions and callbacks, its faults since it started, and its last fault's message.
**Shift+F8** reloads every folder mod dev mode watches at once, and starts again those that failed or stopped. A frame over 2 ms is marked.

While the built-in [mod inspector](system-mods.md#the-mod-inspector) runs with its key on F8 (it does whenever you have a
mod, unless you switch it off), plain F8 opens the inspector instead; **Shift+F8** still reloads every folder mod (in dev
mode no mod's action on F8 is held while Shift is). The inspector shows everything the overlay does, and more, and its
**Reload** button reloads the selected folder mod. Bind the inspector to another key in its page of the Mods tab, or
switch it off, to have the overlay on F8 again.

## Timers

Timers are there with or without dev mode, and end with the instance like every subscription:

| Call | Counts | Fires |
|---|---|---|
| `after(seconds, fn)` of `longshot/time` | real time | once, at the first acquire phase after `seconds` |
| `every(seconds, fn)` of `longshot/time` | real time | each `seconds` (a late frame does not make it fire twice) |
| `after(seconds, fn)` of `longshot/game` | game time: only in play, not while paused, in menus, loading or movies | once (needs `state.read`) |

Each returns a `Subscription` (`off()`, or `using`), counts among the mod's 1024 subscriptions, and is called in the
acquire phase after `frame` and `storage.save.loaded`, before `update`, in the order they were made; a timer made by
one of them waits for the next frame. `seconds` is 0 to a year (`every`: more than 0).

## In the fake game

`new FakeGame({ dev: true })` is dev mode (`dev.enabled()`), and `await game.hotReload()` makes a reload as above:
`dev.reloading`, the kept values, everything the instance made ended, its entry run again. `game.reloads` counts them.
`frames(n, { dt })` moves both clocks; game time only while `state().mode` is `play`.
