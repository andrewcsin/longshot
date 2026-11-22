# Items: checks, items and grants

The module `longshot/items` tells a mod when Link checks a place and when an item reaches his inventory, and lets a
mod give him items. It is what a tracker, a randomizer's client or a multiworld (Archipelago) client is built on. The
reference is [longshot/items](reference.md#longshotitems); how the game does it underneath is
[docs/dev/reference/items.md](../../../docs/dev/reference/items.md).

> **Preview.** Built from reading the game's code; the feature tests ([game tests](../../../docs/dev/game-tests.md)) are its only runs in the game, and the list below says what they have not yet confirmed. [docs/dev/reference/items.md](../../../docs/dev/reference/items.md#what-a-game-run-has-to-confirm)
> lists what a first run will confirm.

## Two events: a check, and an item

```ts
import { checked, granted } from "longshot/items";
import * as log from "longshot/log";

checked.on((e) => log.info(`checked ${e.location}`));          // a chest opened, a heart taken
granted.on((e) => log.info(`got ${e.count} x ${e.item} (${e.reason})`));
```

Each event is a value with `on(listener)`, as `update` is, and returns a subscription (`off()`).

A **check** and an **item** are different things (the spec's 8.2): opening a chest is a check, and its item is a grant.
In a multiworld, a chest may hold another player's item, so the check comes without a local item; and an item sent by
another player arrives without a check. Keep them apart. What a chest itself holds is set with a reward
(`rules.rewards` of `longshot/rules`, [Rules](rules.md#rewards)), by the same `location` the check names.

Both need `items.read`, and fire after `update` at the frame's serial point, once for each check and each item, in the
order the game made them. The game adds items on its own threads; they are told at the next frame.

### Names are the game's own

| What | Named by | Example |
|---|---|---|
| An item | the game's actor name of it | `Item_Bomb`, `Item_Arrow_Normal`, `Item_DekuNut`, `Obj_Heart_Piece`, `Item_Token_Gold`, `Item_Melody_SariaSong` |
| A place (a check) | `map/id`: the map Link was in (as `state().map` of `longshot/game`) and the placement's 64-bit id, 16 hex digits | `InsideTheDekuTree/00a1b2c3d4e5f607` |
| A reason | the game's own reasons for an item reaching the pouch, plus `learned` for a song | `pickUp`, `buy`, `borrow`, `event`, `script`... |

The ids are stable: the same chest has the same id in every save and every session. Readable names for places (which
chest is which) are not in the API yet; a tracker keeps its own table from id to name.

### What counts

- **Checks**: anything whose done state the save keeps by its placement: chests, heart containers, pieces of heart and
  other collectibles. Places the game sets back by itself (pots, grass, some enemies) come with `resets: true`: they are
  no lasting check, and most mods skip them. A save loaded does not report the places that save already had done.
- **Items**: everything that goes into Link's pouch (items, ammunition, masks, pieces of heart, Gold Skulltula tokens)
  and songs (`reason: "learned"`).
- **Not items here**: rupees, hearts and heart containers (`player.state()` has them).
- **Dungeon items** are named `Item_Dungeon_<Map|Compass|BossKey|SmallKey>_<dungeon>`
  (`Item_Dungeon_SmallKey_ForestTemple`, the game's DungeonInfo flags): `grant`, `held` and `remove` take them.

### Reading the inventory

`held(item)` says how many Link holds now (1 or 0 for a song), or `null` when the game cannot say (the title
screen). It asks the game at the call, so ask it in `update` or an item event, not every frame for a long list.

## Giving items

```ts
import { grant } from "longshot/items";

// needs "items.grant" in mod.json's permissions, and "multiplayer": "all" or "host"
const state = grant("Item_Bomb", { count: 5, key: "ap-item-42" });   // "queued", or "known" when this key was granted before
grant("Item_Melody_SariaSong");                                       // one, with no key
```

`grant(item, options)` takes an options record, `{ count, key }` ([GrantOptions](reference.md#grantoptions-record)):
both may be left out (one, no key), and so may the record. `count` is 1 to 999; a `key` is 1 to 200 bytes. A name that
is not an item's name is `UnknownNameError`; a count or key out of range `ArgumentError`; a full queue (65,536 grants)
`LimitError`. An item a mod's [content module](content.md) added is named by its id, `"owner/name:Rupee7"`, or
`":Rupee7"` for the mod's own (its game name, `Obj_M37444242_Rupee7`, works too); `held` takes the same.

- The grant **waits in the mod's queue** and is given at the next frame where the game can take an item: in play, not
  in a cutscene, not loading. One is given a frame.
- The queue is **kept on the PC** (`longshot_mod_items.txt` in the user folder), so a crash or a quit does not lose a
  grant: the next session gives it.
- **A key makes a grant once only.** With a key, a second `grant` with the same key does nothing and returns `known`,
  in this session and later ones. A multiworld client uses the server's item index (or the sender and the location) as
  the key, and can then grant everything the server sends after a reconnect without counting.
- **Saves and loads.** A grant given since the game last saved is not in the save. When a save is loaded, such grants
  wait in the queue again and are given again; once the game has saved after a grant, a load does not give it again.
- When it arrives, `granted` fires with `mod` (your id) and `key`, `reason: "script"` (`learned` for a song):

```ts
granted.on((e) => {
  if (e.mod === "mooki/ap-client") log.info(`received ${e.item} (${e.key})`);
});
```

- `pending()` says how many of your grants wait.
- `remove(item, { count })` takes items from Link at the call (count 1 to 999, one when left out; a song by unlearning
  it), in play only: elsewhere it takes nothing and returns `false`. Nothing is queued, a load does not give it back,
  and `granted` does not report it.
- A name the game does not have is dropped when its turn comes, with a line in the log. A pouch with no room takes
  nothing: the grant then waits in the queue and is tried again some seconds later (the log says so once), and
  `granted` fires when it is taken.
- A mod keeps at most 16,384 grants with a key (each key is kept for ever, to stay known); past it a grant with a key
  is `LimitError`, and the log says so.

**Not yet:** `grant` returns its state (`"queued"` or `"known"`), not a Promise that resolves when the item arrives
(the spec's form): listen to `granted` for your key instead. The queue
is one per mod, not one per save slot: play a multiworld seed in one slot until save profiles arrive.

## In the fake game

| Call | What it does |
|---|---|
| `game.checkPlace(id, { map, resets })` | Link checks a place (`id`: 16 hex digits; the map is the current one unless given) |
| `game.takeItem(item, count, reason)` | An item reaches the inventory by the game's doing (`reason` default `pickUp`) |
| `game.setHeld(item, count)` | What `held` reads, with no event |
| `game.saveGame(slot)`, `game.loadSlot(slot)`, `game.reload()` | The game saves (the grants given so far are in the save); a save is loaded (grants given since the last save wait again) |
| `game.grants` | The mod's grants as the game's queue keeps them: `{ item, count, key, state }`, `state` `"queued"`, `"given"` or `"saved"` |

Each is reported at the next frame, as in the game; a queued grant is given after a frame's events, in play only, one
a frame, and its `granted` comes the frame after. See the examples
[item-tracker](../examples/item-tracker) and [check-gift](../examples/check-gift).
