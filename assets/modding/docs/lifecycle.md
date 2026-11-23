# When the player turns your mod off

The player switches mods on and off in the game's Mods tab **while they play**, with no restart (Modding API spec
7.6). This page is what that means for a mod's code: what runs when it is turned off, what is kept, and what is
not. The module is `longshot/lifecycle` (its [reference](reference.md#longshotlifecycle)); the host's side is
`host/modapi/loader.c` ("switched while the game runs").

## Which mods switch at once

Most mods switch **while the game runs**:

- a **script mod** (`"runtime": "js"` and an `entry`): its script stops (below) or starts afresh at the next frame;
- a mod with **files** (a `romfs` or `patches` folder) or a **content module** (`content`), with a script or without,
  packed or a folder: the game's file layers are rebuilt at the frame of the switch (as for
  [hot reload](dev.md#files-content-and-patches)), so its files and its content stage's outputs are served, or the
  game's own again, from their next load, and when the map you are in loaded one of them the Mods tab offers to reload
  the map. Turned on, a content module runs as at the start, once the mod loads;
- its **cheats** (`cheats/`, in a mod with no code): they run only while the mod is on (their file is read at the start
  whether it is on or off);
- a **move** in the Mods tab of a mod whose place only orders the file layers (files, cheats or a content module, and no
  script): the layers are rebuilt in the new order.

These still take effect at the **next start**, and the Mods tab says "Takes effect when you restart":

- **code**: ExeFS patches or code modules (`exefs/`), [native code](native.md) and a mod's own hook sites
  (`sites.toml`). The game's code is translated ahead of time with them in it; a mod's patches that the build made a
  switch are chosen once, before any of the game's code runs, and what they wrote into the game's data cannot be taken
  back while it runs (`host/mod_switch.c`). Turning a native mod off stops its callbacks at once; its library stays
  loaded until the next start;
- a **texture pack** (`gfx.textures`): the renderer chooses its replacements, and makes their textures, at the start;
- a mod that a mod of those needs (a required dependency): the one that needs it cannot stop while the game runs, so
  neither can it. Between mods that switch, turning one off stops the mods that need it first, as below;
- a **move** of a mod with code, a texture pack or a script, past another such: code's bytes go in in the build's
  order, a texture pack's replacements in the start's, and scripts load in the order the start resolved;
- a **cheat file** or a mod's `mod.json` changed while the game runs (its cheats and its permissions, settings and
  entry are read at the start);
- what a file needs **more room** for in the resource size table than the game set at the start (a file that grew, or
  a new file): the game reads that table once. The file keeps its old bytes until the next start, as with hot reload,
  while the rest of the mod switches;
- any switch with `HOS_MODS_WATCH=0` (nothing is rebuilt), and in the game's test mode.

Nothing in `mod.json` asks for one or the other: it follows from what the mod has.

One more case waits for a restart: a script mod turned on in a game that started with **no** script mod on. Such a game
runs outside the [sandbox](../../../docs/dev/reference/sandbox.md) (it is asked for only when a script mod of the player's is on at
the start; the built-in Discord status does not count), so the mod's row says "restart the game to start it (it runs
confined)", and it starts at the next start. The same goes for a content module (its script runs too); a mod of files
alone loads. A game that started with a script mod on, or with the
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
  `dev.reloading` listener's): the mod is stopped by then. What the mod changed before stays, unless the player undoes
  it ([below](#undoing-a-mods-changes)).
- **No later frame.** Timers set, Promises started and UI mounted in the listener never run or show.
- **It is not called for every stop.** A mod stopped for its faults (three in a minute) gets no `stopping`, nor does
  one stopped for a reload (its files changed, or the mod inspector's Reload: that is `dev.reloading`), nor does any mod when the game quits. Keep what must
  survive in storage as you go, not only in `stopping`.

## Undoing a mod's changes

Every change a mod makes to what the game saves is noted as it is made: a flag (`game.flags.set`, `player.set`,
`world.setState`), an item given (`items.grant`, once the game took it) or taken (`items.remove`), the game's memory
(`memory.write`), and whether a placed actor comes back (`actors.despawn`'s `respawn`: the placement's saved flag, noted
when the game is asked at Link's update). Other writes to actors are not: the game saves none of them (an actor taken
away by `despawn` itself is not brought back by an undo; only its placement's flag is put back). When the mod is off, its page in the Mods tab
has **Undo its changes (N not saved)** while it has changes the game has not saved yet:

- Undo puts them back at the next frame, newest first, each **only where the game still has the mod's value**: a flag
  the game or another mod changed since, or an item Link has used since, is left as it is.
- **Changes already in a save stay**: the page says how many. The game's save (asked, then written) makes the changes
  before it saved; a save loaded drops the changes not in it (the game's state they describe is gone).
- Items need play (the pouch): out of play the undo waits for it.
- A very large memory write (past 4 KiB), or more than 4,096 changes of every mod together, are not all kept: the count
  then says "+" (at least that many).

Nothing in a mod's code takes part: it is the player's choice, the game's own record.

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
