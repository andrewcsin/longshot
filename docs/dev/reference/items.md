# Items: the game's item path, and the item service

How an item reaches Link in this game, what Longshot can see of it and how, and what the item service built on that
does, and where a placement's reward is set up (`rules.rewards`). For contributors; mod authors want [the items
guide](../../../assets/modding/docs/items.md) and [Rules](../../../assets/modding/docs/rules.md#rewards). This page is spike S2 of the
[Modding API Plan](https://git.magicbean.dev/MagicBeanDev/Longshot/wiki/Modding-API-Plan) (the spec's open question 4,
"how much of the item-give path can be found"), and the code is `host/game/items.c` (the service),
`host/modapi/items.c` (the `items` namespace) and three sites in `host/game/sites/<build>/sites.toml`; `rules.rewards` is
`host/game/rewards.c` and two sites more.

## The answer, short

| Question | Answer | Confidence |
|---|---|---|
| Is there one function every item that reaches the inventory passes through? | **For pouch contents, yes**: the pouch's add, `f_8112d570`. Every way into it found (below) gives the game's own reason for the add | High for "every add found reaches it"; medium for "nothing adds another way" |
| Does every item go into the pouch? | **No.** Songs are flags (`IsGet.<actor>`), rupees are a flag (`PlayerStatus.CurrentRupee`), hearts and heart containers are Link's life; dungeon maps, compasses and keys were not traced | High |
| Is there a "location checked" signal? | **Yes, as data**: a place whose done state the save keeps (a chest, a heart container, a collectible) is a Bool64bitKey flag named by its 64-bit placement id. The game's setter of those flags was **not found**, so checks are seen by comparing the container between frames, not by a hook | High for the container (the boss heart containers already read it, checked in the game); medium for "every check is in it" |
| Single choke point overall? | **No**: two (the pouch's add for pouch items, the songs' flags) plus a container scan for checks. That is what the service is built on | |
| Where is what a chest gives decided? | **Where the game sets up the chest's drop, as its actor is created**: `f_80bf1c00` reads the placement's dynamic parameter `Drop__OverwriteDropActor`, else `Drop__DropActor`, into the drop's record; its two callers are the sites of `rules.rewards` ([below](#what-a-placement-gives)) | Medium-high for what the reader does (it compares those names); medium that a chest's item is its `Drop__DropActor`; not run |
| Is the placement's id on its actor? | **Yes**: `[actor + 0x3d8]` is its placement record, `+0x14` bit 3 "kept by id", `+0x88` the id, the key of its Bool64bitKey flag (`QueryActorGetIsRespawn` reads these and looks the id up in the container the checks scan) | Medium-high (read from the query's code); not run |

Only the feature tests' first runs have played this in the game ([game tests](../game-tests.md)); the rest is read from the game's code on a PC that has the dump, and from
Longshot's own code that already touches items. What needs a game run to confirm is listed [at the end](#what-a-game-run-has-to-confirm).

## How it was found

The game's code has no symbols, but its event actions name themselves (each action class has a method returning its
name, and the action's `Execute` sits 20 slots after that method in the same vtable: checked on
`OneShotAddOrRemovePouchContent`, whose execute `f_828d4a70` the Debug tab has called for years), and its play reports
and debug texts name what a function does. From those names, the call graph (`bl` targets) and the data that points at
functions:

### The pouch's add: `f_8112d570`

- **What calls it.** `OneShotAddOrRemovePouchContent`'s execute (`f_828d4a70`, the Debug tab's "give item") calls it
  for a positive count and the pouch's remove (`f_833c4fa0`) for a negative one. Its other direct callers:
  `f_80c8f620` (an item actor put into the pouch: reached from the event action
  `OneShotPouchContentPushToPouchOwnInEvent`, `f_80c8f590`, and from `f_82ea8f70`, which Link's action code
  `f_82c3d740` and the bottle's code `f_82eab500` reach: most likely his pick-up, by its callers only),
  `f_8112d370` (`SeqOneShotPushToPouch`'s execute), `f_833c8fb0` and `f_833ca980` (`OneShotExchangeEnemyMuseumPouchAndState`),
  `f_833cb1a0` (`OneShotRestorePouchFromEnemyMuseum`), `f_833c44f0`, `f_8112d020` (Link's equipment holder) and
  itself (a wallet's or a quiver's growth adds the bigger one: it names `CurrentExpansionActor_%s`). Nothing points at
  it from data (no vtable slot), so a hook at it sees every call.
- **Its arguments**, read from its callers and its body: `x0` the pouch (`[0x84c9e0d0]`), `x1` the item's name as a
  string object whose first word points at the text (the actor's name, `Item_Bomb`), `w3` the count, `w4` the
  **reason**, then flags. It answers in `w0` bit 0 whether it added.
- **The reason is the game's own.** `OneShotAddOrRemovePouchContent` turns its `Reason` parameter into a number by
  comparing it with a list of names; the add passes that number on, and hands it to the game's play report
  `pouch_content_change` (`f_80e5c430`, with `ChangeNum`, `AfterHaveNum` and `ChangeReason`) at each of its four exits
  that changed the pouch. The list, in order: `PickUp` (0), `Use`, `Put`, `Break`, `Sell`, `Buy`, `Borrow`, `Event`,
  `Seq`, `Script`, `EnemyMuseum`, `EnemyMuseumRestore` (11). The callers pass: the item actor's push `PickUp` (0), the
  enemy museum 10 and 11, the event actions whatever their script says. The API's `ItemReason` is this list.
- **That the game reports its own pouch changes here** is the strongest sign that this is the one add: the play report
  `pouch_content_change` is called from the add, the remove (`f_833c4fa0`), `f_833c6da0`
  (`OneShotRemoveFromPouchWeaponKeepSheath`, a removal), and `f_8007ebe0`. That last one is a periodic update (reached
  through vtables only) that reads one content's count with the pouch manager's count (`f_805b63e0`), compares it with
  the count it kept, and reports the difference with a reason it kept; it calls neither the add nor the remove, so it
  reports changes made elsewhere. Most likely it batches what Link uses (arrows, bombs) into one report; it was **not
  traced** further, and it is the one place where a pouch change might not have gone through the add or the remove.

Which sources reach it:

| Source | Path to the add | Reason it gives | Traced |
|---|---|---|---|
| A chest's item, an item handed over in a cutscene | the item actor's push (`f_80c8f620`), from `OneShotPouchContentPushToPouchOwnInEvent` | `PickUp` | by the call graph |
| An item on the ground, a drop, an item caught in a bottle | `f_82ea8f70` (from Link's action and bottle code) to the item actor's push | `PickUp` | by the call graph; that `f_82ea8f70` is the pick-up is inferred from its callers, and which drops are items and which rupees or hearts was not read |
| A gift or reward given by a script (an NPC's event) | `OneShotAddOrRemovePouchContent` | the script's (`Event`, `Script`...) | by the call graph |
| The game's sequence | `SeqOneShotPushToPouch` (`f_8112d370`) | its own | by the call graph |
| Shops | not traced: the shop's own action (`ExecuteShopItemPutInPouch`) only moves the item's model; the add is either the shop event's `OneShotAddOrRemovePouchContent` (with `Buy` or `Borrow`, which exist for it) or the item actor's push | `Buy`, `Borrow` | **no** |
| The enemy museum | `f_833c8fb0`, `f_833ca980`, `f_833cb1a0` | `EnemyMuseum`, `EnemyMuseumRestore` | by the call graph |
| Longshot: the Debug tab, `items.grant` | `OneShotAddOrRemovePouchContent`, called with `game_call` | `Script` | it is ours |

### What does not go through the pouch

- **Songs.** Link knows a song by its saved Bool flag `IsGet.<actor>` (`IsGet.Item_Melody_SariaSong`): the Debug tab's
  Inventory page has read and set them so since its songs fix (`tests/test_oot_song_inventory.py`). No text `IsGet.`
  is in the game's code, so the flags are named by hash. The service reads the twelve songs' flags at each frame.
- **Rupees** are the flag `PlayerStatus.CurrentRupee` (`host/game/player.h`). The function that names
  `PlayerCurrentRupeeChange(->%d)` (`f_80596c60`) is not reached from the pouch's add. `player.state().rupees` has them.
- **Hearts, heart containers, magic**: Link's life and its maximum (`player.state()`); a boss heart container is also
  a check (below).
- **Pieces of heart and Gold Skulltula tokens** are pouch contents (`Obj_Heart_Piece`, `Item_Token_Gold`: `player.state()`
  counts them in the pouch), so they are items here.
- **Dungeon maps, compasses, boss keys, small keys**: the game asks for them with queries of their own
  (`QueryDungeonIsGetMap`, `QueryDungeonIsGetCompass`, `QueryDungeonIsGetBossKey`); where they are kept was not traced.
  They are **not covered**.

### Checks: the Bool64bitKey flags

GameDataMgr keeps a container of Bool flags named by a 64-bit key (`GameDataMgr + 0xc58`: the count, then at `+0xc60`
the entries, 16 bytes each, sorted by key: the key at `+0`, the value at `+12`). The key is a placed actor's `Hash` in
its map's file. `host/oot_heart_containers.c` reads whether Link took each boss heart container this way, with the ids
read from the player's own map files, and that was checked in the game. What else was read:

- The game's getters of it (`f_80858960`, `f_83781680`, two copies) binary-search the key and read the byte at `+12`.
- A reset loop (`f_811c4c70`) clears the value of the entries whose byte at `+15` (a reset kind) is not 0 and whose
  kind applies now: the places that come back (pots, grass, enemies). An entry with 0 there is never cleared by it, so
  such a flag going back to 0 means a save was loaded.
- The save's load (`f_832518e0`, a step of the game's sequence that names `load_save_data`) fills the container through
  `f_8059b0a0`.
- **The setter was not found.** No function both searches the container and writes the value byte in a way the
  searches above recognise; the write may go through a generic container class. So the service does not hook checks: it
  copies the container at each frame (a few thousand entries of 16 bytes) and reports each flag that went from 0 to 1.

A check is therefore "a placement whose saved flag became set": chests, heart containers and collectibles, but also
anything else the game saves by placement (a switch, a door, an enemy that stays dead, if the game keeps those there).
The API names a check by the map Link was in and the placement id (`InsideTheDekuTree/00a1b2c3d4e5f607`), and says
whether the game resets it. Telling a chest from a door needs the placement's actor name, which is in the same map files
the heart containers are read from; that lookup is not built yet.

### What a placement gives

The reward a chest holds is not chosen when it is opened: the chest's item is an actor the game creates from the
chest's own placement, named in the placement's dynamic parameters. Read from the game's code (nothing of it run):

- **The reader, `f_80bf1c00`** (`x0` the drop's record, `x1` a record whose `+0x40` is the dropping actor). It walks
  the actor's placement parameters (`[components+0] + 0x10`: a count, names, values) for `Drop__OverwriteDropActor`,
  then `Drop__DropActor`, and copies the value into the record's name buffer (`+0x48`, its size the int at `+0x50`,
  cut to fit), then reads `Drop__DropTable` and `Drop__DropTableOverWrite` (random drops) with `f_80bf21d0`. Nothing
  points at it from data; its callers are `f_82f145e0` (at `+0x2a8`) and `f_82f162f0` (at `+0x270`), large functions
  that set up an actor's components as it is created (they ask for the drop's resources right after: the item comes
  with the chest).
- **The id.** `QueryActorGetIsRespawn` (its vtable's name method 20 slots before `f_80858730`) reads the event actor's
  `[actor + 0x3d8]`, tests bit 3 of its `+0x14`, and looks `+0x88` up in GameDataMgr's Bool64bitKey container with the
  getter the heart containers' reader matches (`f_80858960`). So `+0x88` is the placement's id as the checks name it.
- **The sites**, `rewards.drop` and `rewards.dropOther`: the instruction after each call, where the name is read and
  nothing has used it yet (no other path reaches either: checked against the functions' branches). In `f_82f145e0` the
  record is `x24` and the reader's record `x22` (callee-saved: what `x0` and `x1` were); in `f_82f162f0` `x22` and
  `x23`, except on the one path where the reader's actor is null (`x23` is not set yet there: the host's C finds no
  saved id behind it, by bounded reads). Each is the inline table rule `reward_rules_drop`: one relaxed load while no
  reward is published; then `hos_rewards_drop` reads the actor's id, binary-searches the table (sorted by id, a later
  reward for an id winning) and writes the reward's item into the buffer when it fits (never a cut name).

What follows: a reward is the drop itself (its model, the item that reaches the pouch with the item actor's own
count), set as the placement's actor is created; a chest already there keeps its item until its map is loaded again.
A placement the save does not keep by id (bit 3 clear) cannot be named, and is never matched. Whether `+0x3d8` is set
by the time the drop is read (the actor being created) is the first thing a run checks (below).

### What an event gives: OneShotAddOrRemovePouchContent's buffer

The gives that are not a placement's drop come from event flows, and they end in the event action
OneShotAddOrRemovePouchContent (`f_828d4a70`): an NPC's gift and a minigame's prize (the flow command
`EventTriggerAddOrRemovePouchContent` of `PouchSystemActor`'s event tree), a song (the `Dm_MelodyGet_*` flows call the
shared flow `GetPouchContent.GetPouchContentByActorName` with `Item_Melody_*`), a business scrub's sale (its event AI
writes its placement's `ScrubBusiness_ShopItemActorName<n>` into a GameData string, which its flow gives), a shop's
purchase (`NpcCommon`'s event tree: QueryGetBundleActorName, then the action, so the owner is the shopkeeper). The
action copies the item's name into a 0x80-byte buffer of its own frame before it turns the name into a category and
before the add; its four paths join at +0x254 with the text pointer at `[x29-0x98]` and the capacity at `[x29-0x90]`.
The inline site `rewards.gift` (template `reward_rules_gift`) writes a gift's item there when its name, map (the
flags' current map) and giver (the action's owner `[[[x19+8]+8]+0x1f0]`, its placement id as a drop's actor's) match,
and only into that buffer, within its capacity. Not covered: the get window's text and the shown model (other nodes:
`EventTriggerSetForGetWindow`, `EventCreateShowItem`), a shop's price (paid from a GameData Int whose writer was not
found), cows' milk (`OneShotPushToEmptyBottle` `f_829364c0`, a bottle's contents, not the pouch), Gold Skulltula
tokens (a drop table's, `Drop__DropTable`), freestanding items (they give themselves through `f_80c8f620`: change the
placed actor with `content.change` instead).

What a run must confirm: the site is reached with the name in the buffer for an NPC's gift, a shop's buy (log the
owner), a scrub's sale and a song; a rewritten name reaches the pouch with its category; a song given so sets its
`IsGet` flag; which threads reach it.

### Dungeon items: the DungeonInfo flags

The game keeps a dungeon's map, compass, boss key and small keys in GameData's Struct `DungeonInfo.<dungeon>`, whose
members are ordinary saved flags named `DungeonInfo.<dungeon>.<member>`: Bools `IsGetMap`, `IsGetCompass`,
`IsGetBossKey`, Ints `SmallKeyNum` (held now) and `SmallKeyTotalNum` (got ever). The queries read them for the current
scene's dungeon (QueryDungeonIsGetMap `f_82a0bfd0`, IsGetCompass `f_82a0bea0`, IsGetBossKey `f_82a0bd70`,
GetSmallKeyNum `f_82a0bb10`, through the struct getters `f_80199f70` and `f_8019b3b0`); the event actions
OneShotDungeonGetSmallKey/UseSmallKey (`f_832a3160(dungeon, ±1)`), GetBossKey, GetCompass set them. The fourteen
dungeons: BottomOfTheWell, DodongoCavern, FinalBattleField, FireTemple, ForestTemple, GerudoFortress (the hideout's
keys), GerudoTrainingGround, IceCavern, InsideGanonCastle (Ganon's boss key), InsideJabuJabuBelly, InsideTheDekuTree,
ShadowTemple, SpiritTemple, WaterTemple. A small-key door (`DoorChainLock.root.ainb`) asks QueryDungeonGetSmallKeyNum
and uses one with OneShotDungeonUseSmallKey; a boss door asks QueryDungeonIsGetBossKey (not used up).

So `items.grant`, `held` and `remove` take `Item_Dungeon_<Map|Compass|BossKey|SmallKey>_<dungeon>`: a Bool through the
game's queued setter, a key count written in place (the count ever got grows with a give, as the game's action does;
the held count never goes below 0 nor above 99). A give is reported to the next poll with its grant's tag, so `granted`
fires. Keysy (doors needing no key) is a mod's: keep each dungeon's `SmallKeyNum` up and its `IsGetBossKey` set
(`game.flags` or these grants); the doors then open as they would with keys. Not done, and what a run must show: the
HUD's key counter and the pause map follow these writes; the game's own unnamed members of the struct (one set at the
first key, likely the counter's "shown") stay as they are; a count written in place reaches the save (the game itself
queues its key adds); `f_8112d0b0`, which the game's own setters call with `Item_Dungeon_*` after each change, is not
called here (a collection record, not traced).

## The sites

| Site | Function, form | What the service does there |
|---|---|---|
| `items.pouchAdd` | `f_8112d570`, entry | the name, the count and the reason, pushed on a per-thread stack (the add calls itself) |
| `items.pouchAdded` | `f_8112d570`, return | popped; recorded when `w0` bit 0 says it added and the count is above 0 |
| `save.load` | `f_832518e0`, before `+0x10`: past its "is there a request" test, so not each frame | counted: the next poll says a save was loaded |
| `rewards.drop`, `rewards.dropOther` | `f_82f145e0` `+0x2ac`, `f_82f162f0` `+0x274`: after each call of the drop reader | the inline table rule `reward_rules_drop`: the mods' rewards ([above](#what-a-placement-gives)); `host/game/rewards.c` |

The first three are `worker` sites: which thread reaches them was not read, so the service assumes any and records under a
small lock (a few stores, no call), and the records are handed over at the next acquire phase, as the spec's 8.2 says
for events from worker-thread sites. They are off (one byte load) until something watches the items.

## The service (`host/game/items.c`)

- `game_items_watch(1)` turns the sites on; `game_items_poll(sink)` at the acquire phase reports, in this order, a save
  asked for (`saved`), the checks or a save loaded (`reloaded`: then no check is reported, since what changed with the
  load is not the player's doing), songs learned, then the adds in the order the game made them.
- A load is told by `save.load`, by a lasting Bool64bitKey flag back to 0, by the container moved or resized, by more
  than 64 flags set at once, or by a song's flag back to 0. The sink is told whether `save.load` was reached
  (`certain`) or only the flags said so.
- `game_items_give(name, count, tag)` gives through `OneShotAddOrRemovePouchContent` with the reason `Script` (the
  Debug tab's call, moved here from `host/hos_main.c`), or sets a song's flag. The add it makes is reported to the next
  poll with the tag, which is how the API tells a mod its own grant arrived. A full pouch takes nothing, as for the
  game's own scripts: the action finishes and the add says it did not add, so no `granted` event comes. While the
  service watches (its add site on) such a give answers GAME_ITEMS_FULL, and the API keeps the grant queued and tries it
  again 300 frames later.
- `game_items_held(name)` is the pouch's count (the Debug tab's) or a song's flag.
- `game_items_take(name, count)` (`items.remove`) is the same action with a negative count (the Debug tab's remove), which
  takes what Link has, down to none, and makes no add (nothing is reported); a song's flag goes back to 0 through the
  same setter as a give, marked so that the poll does not read the flag back to 0 as a load.

## The API's side (`host/modapi/items.c`)

`items.checked` and `items.granted` are fired from the poll, after `update`, while a running mod holds `items.read` or
`items.grant`. `items.grant` keeps a queue per mod in the user folder (`longshot_mod_items.txt`), each grant `queued`,
`given` (the game took it since its last save) or `saved` (a save was asked for after it was given). A load puts
`given` back to `queued`, and so does a new start (the game always starts from a save). A load only the flags tell of
(no `save.load`) within 600 frames of a grant's give leaves that grant given: a give can replace the flags' container,
which reads as a load, and the first game run of the feature suite (2026-11-20) saw a bomb bag given 428 times so. A grant with a key is kept
`saved` for ever, so the key stays known. One grant is given a frame, only to a running mod that holds `items.grant`,
only while `game_items_ready()` (in play, no event, nothing loading).

`items.remove` takes at the call, out of the queue: only while `game_items_ready()` (else it answers false and takes
nothing), and nothing about it is kept, so a load gives back what the save had.

What this does not get right:

- **Save slots.** The queue is per mod, not per save slot: a grant given and saved in slot 1 is not given again in slot
  2. Save profiles (milestone M6) give each playthrough its own storage; until then a multiworld client keeps one slot.
- **A save request is not a finished save.** The game is asked to save at the save manager's request (`save.request`);
  if it crashes before the file is written, the grants since the last real save are lost. Rare, and the same window
  the game's own items have.
- **A Promise.** The spec's `items.grant` resolves when the item arrived. `grant` answers at once instead, `queued` or
  `known` (it was written before the bindings had asynchronous calls), and the mod hears its grant arrive through
  `items.granted` (`mod`, `key`).

## What a game run has to confirm

One run of a mod with `items.read` and `items.grant` (the examples `item-tracker` and `check-gift` together) on a save
in Kokiri Forest and the Deku Tree, with the log open:

1. The three sites resolve and the build places them (the lift's `hooks:` lines), and a no-mods build is unchanged
   (parity gates 1 and 5).
2. Open a chest with an item, take a drop, buy in a shop, take a gift from an NPC, learn a song: one `items.granted`
   each with the expected item, count and reason (this settles the shop's path and the reason scripts pass), and one
   `items.checked` for the chest and none for the shop.
3. Break a pot and cut grass: checks with `resets` true, or none.
4. Take a boss heart container: a check whose id is the one `host/oot_heart_containers.c` reads.
5. `check-gift`: the bomb arrives in play, not in the chest's cutscene; go through a door to another map and back: it is
   **not** given again (`save.load` must not be reached by a map change, only by a load: if it is, the site moves);
   load the last save before saving: the bomb is given again (the log says "a save was loaded"); save, then load: it is
   not. Die and continue: the same as a load.
6. Which threads reach `items.pouchAdd` (a log line with the thread's name, once): if it is always the main thread, the
   sites can become `serial` and `items.granted` a filter later.

7. **Rewards** (the chest-swap example with its two ids replaced by two chests' locations from item-tracker's log):
   load the save before Link enters the chests' map, open both: the swapped items come out (their model and the item
   that reaches the pouch: `items.granted` names it), and `items.checked` still names the chests. Then a chest whose map
   was loaded before the mod's start keeps its item until the map is loaded again. If nothing is swapped, read whether
   `[actor + 0x3d8]` is set when the drop is read (the log says how many drops were rewarded, as the count grows), and whether chests use
   `Drop__DropActor` at all.

8. **Remove** (a mod calling `items.remove("Item_Bomb", { count: 3 })` and `items.remove("Item_Melody_SariaSong")` in
   play): the pouch's bombs go down by three (to none when he had fewer), the pause menu's song is gone, the log has no
   "a save was loaded" for the song, and a save then a load keeps it gone.

## Not covered, and next

- Rupees as items, and anything else kept outside the pouch, the songs' flags and the dungeons' flags.
- Names of places: the placement's actor name and a readable name (`Kokiri/Chest_MidoHouse_0` in the spec's example)
  need the map files read (as the heart containers do) and a name list.
- A reward's count, and rewards for what is not a placement's drop (an NPC's gift through `OneShotAddOrRemovePouchContent`,
  a song, a shop's stock): `rules.rewards` covers drops set up from a placement only.
- The inventory as a whole (`items.list()`), and `held` for masks, which the game may keep under two names
  (`Item_Mask_X` added, `Armor_Child_Mask_X` held: the Debug tab counts both).
