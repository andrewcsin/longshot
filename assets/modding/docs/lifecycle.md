# When the player turns your mod off

The player switches script mods on and off in the game's Mods tab **while they play**, with no restart (Modding API
spec 7.6). This page is what that means for a mod's code: what runs when it is turned off, what is kept, and what is
not. The module is `longshot/lifecycle` (its [reference](reference.md#longshotlifecycle)); the host's side is
`host/modapi/loader.c` ("switched while the game runs").

## Which mods switch at once

A mod switches at once when it is a **script mod and nothing else**: `"runtime": "js"`, an `entry`, and nothing the
game puts together when it starts. These switch at the **next start** instead, and the Mods tab says "Takes effect
when you restart":

- a mod with a `romfs` or `patches` folder beside its script (the game's file layers and its size table are made at the
  start);
- a texture pack (`gfx.textures`: the renderer's replacements are chosen at the start);
- a mod without a script;
- a mod that one of those needs (a required dependency, directly or through others), so a mod with files never runs
  without what it needs.

Nothing in `mod.json` asks for one or the other: it follows from what the mod has.

One more case waits for a restart: a script mod turned on in a game that started with **no** script mod on. Such a game
runs outside the [sandbox](../../../docs/dev/reference/sandbox.md) (it is asked for only when a script mod of the player's is on at
the start; the built-in Discord status does not count), so the mod's row says "restart the game to start it (it runs
confined)", and it starts at the next start. A game that started with a script mod on, or with the
sandbox turned off (`HOS_SANDBOX=0`), starts it at once.

## What happens when it is turned off

At the frame the player turns it off, after the frame's other events (`dev.reloading`'s place, then `stopping`, order
18 of [the frame's order](api-schema.md#the-frames-order)):

1. `stopping` fires, once, with `{ reason, mod }`:
   - `reason: "disabled"`: the player turned this mod off (`mod` is its own id);
   - `reason: "dependency"`: the player turned off a mod it needs (`mod` is that one's id), which stops this one too.
     The mods that need others stop first: a library's `stopping` comes after its dependents'.
2. The mod is stopped as any stop does it: every subscription and timer ends, its UI is unmounted, its claims
   (`camera`, `input.pad`) are given back and the camera and the HUD are the game's again, its input filters and
   actions go, its data rules leave the game's table at the next frame, its workers and sockets close, calls to its
   exports are refused (`ModCallError`, `not-running`), and Promises it waits for are never settled.
3. Its interpreter is freed. Nothing of its code runs again until it is turned on.

```ts
import { stopping } from "longshot/lifecycle";
import { state } from "longshot/game";
import { save } from "longshot/storage";
import log from "longshot/log";

stopping.on(({ reason, mod }) => {
  save.set("lastMap", state().map);   // storage is kept: the next start reads it back
  log.info(`stopping (${reason}${reason === "dependency" ? `: ${mod} was turned off` : ""})`);
});
```

What a `stopping` listener may do: read the game, write storage and settings, log. It runs under the same 5 ms as
every callback. What it may not count on:

- **Writes are not made.** A `flags.set` or `player.set` asked in the listener is refused at the frame's writes (as a
  `dev.reloading` listener's): the mod is stopped by then. A mod that changed the game keeps those changes; turning it
  off does not undo them (spec 9.3).
- **No later frame.** Timers set, Promises started and UI mounted in the listener never run or show.
- **It is not called for every stop.** A mod stopped for its faults (three in a minute) gets no `stopping`, nor does
  one stopped for a reload (its files changed, or the mod inspector's Reload: that is `dev.reloading`), nor does any mod when the game quits. Keep what must
  survive in storage as you go, not only in `stopping`.

## What is kept

- **Storage** (`longshot/storage`) and **settings** (`longshot/settings`): on the disk and in the game, untouched by a
  stop. The next start reads them back as they were.
- **The player's grants**: in `mods.json`, as they were. Turned on again, the mod is not asked again for what it was
  granted; one it lacks is asked for first (the permission prompt), and it starts once the player allows it.
- **Its switch**: in `mods.json` (`"enabled"`), as the Mods tab always kept it, so the next start has it the same.

Nothing else is: values in variables, `dev.keep`'s values (those are kept across a reload only) and handles
all end with the interpreter.

## Turned on again

Turned on, the mod starts as at the start of the game: the resolver checks it against the mods that run now (its
dependencies on and loaded, no claim or incompatibility with one that runs), and its entry module runs **afresh** in a
new interpreter at the next frame, one mod a frame in load order. A mod that cannot load now stays On in `mods.json`
and its line says why ("Not loaded: a mod it needs is off"); it starts by itself once that changes, for example when
the player turns its library back on.

A mod stopped for its faults can be started again from the Mods tab (the **Start again** line of its page): the same fresh
start.

## Testing it

The fake game does the same: `game.turnOff()` fires `stopping` with `{ reason: "disabled", mod: <its id> }` (or
`game.turnOff({ reason: "dependency", mod: "owner/lib" })`) and stops the mod, and `game.turnOn()` runs its entry
module again in a new realm, its storage and settings kept.

```ts
import type { Tests } from "@longshot/mod-tools";

export default {
  "keeps its count across being turned off": async (game, assert) => {
    await game.frames(1);
    await game.turnOff();
    assert.ok(game.stopped && game.turnedOff);
    await game.turnOn();   // (its entry module again: what it stored is read back)
    await game.frames(1);
  },
} satisfies Tests;
```
