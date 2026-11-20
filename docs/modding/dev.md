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

The game watches each running folder mod's files (every half second, by name, size and time; dot files, and `src/`,
`test/` and `node_modules/` at the top, are left out, so a build is what reloads it, not each save of a source file).
When they change and then stay the same for 0.3 s, at the end of a frame:

1. `dev.reloading` fires (order 7, after `update` and the settings' and permissions' events), with
   `{ reason: "files" }`, or `"request"` for Shift+F8;
2. the values the mod keeps with `dev.keep` are taken (as JSON);
3. the mod stops as when it is turned off: every subscription and timer ends, its UI is unmounted, its Promises stay
   pending for ever;
4. its entry module runs again from its files, in a new runtime, at the next frame, with
   `script runtime: <id>: reloading (its files changed)` in the log.

The game's state, the mod's [storage](storage.md) and its [settings](settings.md) stay as they are: a reload is the
same mod starting again in the same game. Its `mod.json` is not read again: a change of its permissions, settings or
entry takes a restart of the game.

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
**Shift+F8** reloads every running folder mod at once. A frame over 2 ms is marked.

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
