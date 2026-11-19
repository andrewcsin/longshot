# Writes: changing the game from a script

A script mod with the permission `state.write` can change the game's flags and two of Link's values, his life and
his rupees. This page says what is allowed, why some flags are refused, and what a write means for the player's save.
The tables themselves are in [the reference's Writes](reference.md#writes), generated from the same schema the game
and the fake game apply, so the three never disagree. The design is the
[Modding API Spec](https://git.magicbean.dev/MagicBeanDev/Longshot/wiki/Modding-API-Spec)'s 9.3 ("Writes check type
and range, and a short deny list covers flags a mod must not write blind") and 12.4, milestone M7's first piece in the
[Plan](https://git.magicbean.dev/MagicBeanDev/Longshot/wiki/Modding-API-Plan).

> **Status:** written and tested without the game (the fake game, and the runtime with a scripted game); **not yet run
> in the game.** What a game run has to confirm is listed [at the end](#not-yet-checked-in-the-game).

## What a mod can write

| Function | Writes | Values |
|---|---|---|
| `longshot.game.flags.set(name, value)` | any flag that is a switch or a counter, by its name, except the [deny list](#flags-no-mod-writes) | a switch 0 or 1; a counter a 32-bit whole number; a flag with a [range](#ranges) within it |
| `longshot.player.setLife(life)` | Link's health (`PlayerStatus.Life`), in quarter hearts | 0 to his heart containers (`player.state().maxLife`) |
| `longshot.player.setRupees(rupees)` | the rupees he carries (`PlayerStatus.CurrentRupee`) | 0 to 999 |

`player.setLife` and `setRupees` are `game.flags.set` of the flag the field is, with the same checks: a mod that writes
`PlayerStatus.Life` by name meets the same range.

**The permission.** Each needs `state.write`, which the player is told as "Can change your game and what gets saved",
a medium risk (the spec's 12.4). Ask for it in `mod.json` beside `state.read`:

```json
"permissions": ["state.read", "state.write"]
```

Without it every write throws `PermissionDenied`, before anything else is looked at.

**When.** Your script only ever runs at the frame's serial point on the game's main thread (the `acquire` phase), and
so do its writes. On top of that, **a write is taken only in play**: `game.state().mode` is `play` (Link in a map,
nothing loading, no event or movie playing). On the title screen, the file select, in a load, the pause menu or a
cutscene, a write throws `Denied`, so check the mode first, as the [rupee-rain example](#an-example) does. In a load the
game is replacing the very data a write would change, and on the title screen the flags still hold the last save's
values, which the file select is about to load over.

**What it does.** A write changes the game's own data, at once:

- a **counter** (an Int flag: life, rupees, the game's other counts) is written in place, and the game sees the new
  value at once;
- a **switch** (a Bool flag) goes through the game's own setter, the one it uses itself, which also queues the save's
  copy. The game applies it at its next update, so `game.flags.get` may read the old value until the next frame.

**What is refused, and how.** In this order (the game and the fake game alike):

| Check | Error |
|---|---|
| the permission `state.write` | `PermissionDenied` |
| the flag is on the [deny list](#flags-no-mod-writes) | `Denied` |
| the game is not in play | `Denied` |
| the flag does not exist in this game build | `UnknownName` (`player.setLife`, `setRupees`: `NotAvailable`) |
| the flag is not a switch or a counter (an option, a text, a float...) | `Denied` |
| the value is outside the flag's kind, or its [range](#ranges) | `BadArgument` |

A value outside the range is **refused, not clamped**: the mod learns it asked for too much, and nothing changes.
Clamp it yourself (`Math.min(p.rupees + 5, 999)`). The error's message says which rule refused it.

## Flags no mod writes

The deny list is short on purpose: it is the flags that Longshot itself drives or relies on, and flags whose change the
game cannot recover from. The host compares a flag's hash, not its spelling, so a name that happens to hash the same
is refused too. The full text is in [the reference](reference.md#flags-no-mod-writes).

| Flag | Why |
|---|---|
| `Sequence_IsChildhood` | Link's age. The game changes it only together with a map change that loads the other age's Link and map; written alone it leaves the wrong Link in the map, and a save that loads him there. Longshot's own Debug tab writes it only with that map change |
| `Sequence_IsLoadingBanc` | Whether a map is loading. The game's loader owns it, and Longshot's teleport and `game.state()` read it to keep out of a load |
| `MapIconDeactivateByAreaActor` | A saved switch that hides the minimap in certain areas. Set anywhere else, the minimap stays hidden in that save for good (the bug the Debug tab's teleport works around) |
| `PlayerStatus.MaxLife` | Link's heart containers. Hearts are progress: the game gives one with a Heart Container or a fourth Piece of Heart, with the pieces held beside them, and a heart written alone leaves the two out of step for the rest of the save. Giving hearts waits for `items.grant` (M7, piece 3) |
| `OptionData.VoiceLanguage` | The Voice Language option, which Longshot follows to load the matching voices: a mod would change it under the player's choice |

Every other switch and counter can be written. That includes progress (a song learned, a chest opened, a boss
beaten): a mod can change a playthrough in ways the player did not plan, which is why `state.write` says "what gets
saved", and why a mod that changes progression should say so in its description.

## Ranges

| Flag | Values | Why |
|---|---|---|
| `PlayerStatus.Life` | 0 to `PlayerStatus.MaxLife` now | quarter hearts, never more than the hearts Link has |
| `PlayerStatus.CurrentRupee` | 0 to 999 | should be his wallet's size, but Longshot does not read the wallet yet (`player.wallet` is absent); 999 until it does |

Every switch is 0 or 1, and every counter fits 32 bits (−2,147,483,648 to 2,147,483,647), as the game keeps them.

## What happens to saves

A write changes the game's own data, and **the game saves its data as it always does**: the next save, by the player or
the game's own autosave, is meant to keep the change (a switch's, written through the game's setter, goes to the
save's copy with it; a counter's is [not yet checked](#not-yet-checked-in-the-game)). There is no separate copy and no
undo:

- turning the mod off, or removing it, does **not** take back what it wrote;
- reloading a save made **before** the write gives the game back as it was;
- the save's format does not change (a mod cannot add flags: that is the spec's `save.flags`, which does not exist yet),
  so a save a mod wrote to stays loadable by the unmodded game.

A debug mod (infinite rupees, full health) is therefore best played on a save you do not mind. The spec's profiles
(9.6: a mod that changes progression playing in a profile of its own, so the player's saves are never opened) are not
built yet; until they are, saying what your mod changes is up to you.

## Writes in dev mode, and in tests

Every write is recorded, taken or refused. In the game, the log has the first write each mod makes at info level
(`mod runtime: <id>: changed the game (state.write; later writes at debug): player.setRupees PlayerStatus.CurrentRupee
10 -> 15`), so a bug report shows a mod wrote, and every write after it at debug level; the host keeps the last 64 for
dev mode (`longshot-mod dev`, when it exists). In the fake game, `game.writes` has every attempt the test made happen:

```js
assert.deepEqual(game.writes.map((w) => [w.call, w.flag, w.before, w.value, w.result]),
  [["player.setRupees", "PlayerStatus.CurrentRupee", 10, 15, "ok"]]);
```

and `game.flag(name)` reads a flag as the game holds it after the mod's writes. `game.setFlag(name, value, { kind })`
makes a flag of a kind (`"bool"` for a switch, `"int"` for a counter, the default; `"enum"`, `"uint"`, `"float"` or
`"text"` for the kinds no mod writes), and Link's life, heart containers and rupees are the flags `PlayerStatus.Life`,
`PlayerStatus.MaxLife` and `PlayerStatus.CurrentRupee` while he is in a map, as in the game.

## An example

[rupee-rain](../../modapi/examples/rupee-rain) is a debug mod: while its switch is on, Link gets 5 rupees every half
second up to 999, then it turns its switch off. It waits outside play, clamps before it writes, and its tests check
each of those. [misbehaving](../../modapi/examples/misbehaving) breaks each rule on purpose, and its tests show the
error each one gets.

## Not written, and why

| What | Why not yet |
|---|---|
| Link's position | Longshot moves Link only by a map change through the game's own event (the Debug tab's teleport); it has no safe way to set where he stands, and none was invented for this |
| Link's velocity | Not read either (`player.vel` is absent): the host knows nothing of his movement's state |
| The wallet | Not read (`player.wallet`), so the rupee range is 999 rather than the wallet's size |
| Heart containers | Progress the game gives with its items: `items.grant` (M7, piece 3) |
| Options, floats, texts and other kinds of flag | Their meanings are not known well enough to check a value; refused with `Denied` |

## Not yet checked in the game

These need a run in the game before the writes leave preview:

- a switch written through the game's setter shows up by the next frame, and is in the next save;
- a counter written in place is in the next save (the setter queues the save's copy of a switch; whether a counter
  written in place reaches the save at once or at the game's own next change of it is not yet known);
- the HUD follows a life or rupee write (the hearts and the rupee count redraw);
- `setLife(0)`: whether Link falls at once or at the next hit;
- a rupee count above the wallet the player has: whether the game clamps it.

## For people working on Longshot

The rules are `[[writable]]`, `[[deny]]` and `[[range]]` in
[`modapi/schema/game.flags.toml`](../../modapi/schema/game.flags.toml), each entry with its reason. The generator
puts them into `host/modapi/longshot_api.h` (`lsapi_flag_kinds`, `lsapi_flag_deny`, `lsapi_flag_ranges`), into the
fake game's `schema.json` and into the reference; `host/modapi/writes.c` and the fake game's `lib/services.js` apply
them in the same order. The writes themselves are `host/game/`'s: `game_flag_set_bool_queued` (`flag_set.c`, the
game's Bool setter through `game_call`) and `game_flag_set_int` (`flags.c`), reached through
`host/modapi/services_game.c`. To deny a flag or bound one, add an entry with its reason and run
`python -I modapi/generate.py`; `tests/test_modrt.py` checks that each name hashes to a flag the host's source knows, so
a misspelt entry, which would deny nothing, fails there. A `player.set<Field>` function needs a range whose `field` is
its field, and the other way round (the generator checks both).
