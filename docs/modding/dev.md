# Dev mode: hot reload and the dev overlay

Start the game with `HOS_MODS_DEV=1` and a script mod that is a **folder** in the game's `mods` folder (not a packed
`.lsmod`) reloads by itself when its files change: edit, save, and the game compiles and runs the new code a moment
later (no build step), without a restart and without leaving the place you were testing. The example is
[rupee-alarm](../../modapi/examples/rupee-alarm).

```sh
HOS_MODS_DEV=1 ./longshot            # Linux
set HOS_MODS_DEV=1 && longshot.exe   # Windows (cmd)
```

Dev mode is for authors. Players never need it, and nothing in it changes what a mod may do: its permissions, budgets
and limits are the same.

## What a reload does

The game watches each folder mod's files from its first start (every half second, by name, size and time; dot files,
and `test/` and `node_modules/` at the top, are left out; `src/`, which the game runs, is watched). When they
change, and a later walk finds them the same again (an editor or a copy still writing changes them each walk) with 0.3
s gone, at the end of a frame:

1. `dev.reloading` fires (order 17, after `update`, the settings' and permissions' events and the input's), with
   `{ reason: "files" }`, or `"request"` for Shift+F8;
2. the values the mod keeps with `dev.keep` are taken (as JSON);
3. the mod stops as when it is turned off ([lifecycle](lifecycle.md), without `lifecycle.stopping`): every subscription and timer ends, its UI is unmounted, its Promises stay
   pending for ever, and what the `dev.reloading` listener asked to write is not made;
4. its entry module runs again from its files, in a new runtime, at the next frame (each changed TypeScript module
   compiled again; the others come from the cache), with
   `script runtime: <id>: reloading (its files changed)` in the log.

The game's state, the mod's [storage](storage.md) and its [settings](settings.md) stay as they are: a reload is the
same mod starting again in the same game. Its `mod.json` is not read again: a change of its permissions, settings or
entry takes a restart of the game. It starts with the permissions granted *now*: one the player took back in the Mods
tab since is not there, and one they granted is.

A mod whose entry failed, or that stopped (its faults, or a reload's new code that throws), stays watched: its next
change starts it again, with `script runtime: <id>: starting again (...)` in the log. In dev mode the mod's
`log.debug` lines are in the game's log too (`mod runtime: <id>: debug: ...`).

## Files, content and patches

In dev mode a **folder** mod's files the game serves are rebuilt while it runs too: its `romfs/` files, its
[typed patches](files.md) (`patches/`: by path, rows, placements, texts) and its [content module](content.md). The game
walks such a mod's folder every half second; once a change has been still for 0.3 s it builds the file layers again,
on the main thread at the next frame. What is the same as before is found made in `modcache/` and made again for nothing,
so only what the change touches is made: the patched file of that path, the pack a member goes into, the content
module's outputs when its scripts changed (it runs again). The log says each path served anew:

```text
mods: dev mode: Component/EnemyParam/Octorok.game__component__EnemyParam.bgyml changed: served anew from its next load
mods: dev mode: local/tougher-octoroks: rebuilt while the game runs, 1 paths served anew from their next load, 0 held to the next start, 12 ms
```

The game reads a file when it loads it, so a change **applies on next load**, as the Mods tab says: re-enter the area,
or do what makes the game load that file again. A file the game has already loaded keeps its old bytes until then, and
a file it has open keeps reading the old one.

What it does not do while the game runs, each said in the log and on the Mods tab:

- **A file that needs a larger entry in the resource size table** than the table the game read at the start (it reads
  it once): one that grew past what the game sized it for, or a new file. It keeps its old bytes until the next start,
  which makes the table again. Changing a value without growing the file (a number, a name of the same length) applies
  on next load; adding keys, rows or text does not until the restart.
- **The Mods tab's order or a mod's switch changed since the start**: the layers are the start's, so changes wait for
  the next start until the list is as it was.
- A packed mod (`.lsmod`), a mod's `mod.json`, and the texture packs (`gfx.textures`) are as at the start.

## Source maps

The game compiles a TypeScript module to JavaScript whose lines are the compiler's, not yours. It keeps the source map
of each module it compiles, so its stack lines name your file, line and column: a fault's line in the log and on F8, a
`log.warn(err)` or `log.error(err)` with the error's stack, and the [mod inspector](system-mods.md)'s logs.

```text
script runtime: mooki/tracker: fault in longshot/game update listener: TypeError: cannot read property 'life' of null (at tick (src/main.ts:12:5))
```

- A TypeScript module needs nothing of you: its map is made with it, kept with it in the cache (`modcache/js/`), and
  read only when a line of your mod holds a frame of that module.
- A module that does not compile is the mod's fault at its start (or its reload), named by its place:
  `src/main.ts:3:7: Expected a semicolon or an implicit semicolon after a statement, but found none`.
- A JavaScript module made by a tool of your own (a bundle from esbuild) can ship its own map: the one its last line
  names (`//# sourceMappingURL=bundle.js.map`, a path relative to the module, or a `data:application/json;base64,`
  URL), else `<module>.map` beside it. Inside the mod's folder only, 8 MB at most, version 3 (not an index map with
  `sections`). A map that cannot be read is said once in the log (`the source map of lib/bundle.js is left out: ...`)
  and the lines keep the module's own places.
- `info` and `debug` lines are not looked at: log the error with `warn` or `error` to get its places mapped.
- The fake game (`longshot-mod test`) compiles with the same compiler and maps a fault's stack and a warning the same
  way.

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
