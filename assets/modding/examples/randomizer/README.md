# Randomizer

An Ocarina of Time randomizer for the remake, as a Longshot mod: **OoT Randomizer 9.1's logic, presets and hints**, a
seed from a text, a solver that proves every seed beatable, a spoiler log, race seeds without one, and the five hash
icons racers compare. It changes what the game's chests give through Longshot's API (`rules.rewards`), reads the
game's own checks from the player's game at run time (`content.read.placements`), changes what songs' teachers give,
sets the world's state, the starting age and the gossip stones' texts, and holds **no game data**: no
placement id, no file of the game, nothing made from one.

> **Preview.** Built and tested against the fake game only: no game run has played a seed yet. What the first run must
> confirm is [at the end](#what-a-game-run-must-confirm).

## Playing a seed

1. In the Mods tab, open **Randomizer** and type a **Seed** (any text). Choose a **Preset** (OoTR 9.1's: S9 Tournament,
   League S9, SGL 2026, Scrub Tournament, Easy, Hell, DDR Weekly, Co-Op S3, or OoTR's defaults) and change any setting
   from "Preset" if you want. The settings apply at the next start.
2. Start the game. Outside play, the top right says what the mod is doing, then the seed's **hash**: five item names
   (`Bow · Cucco · Map · Frog · Big Magic`). The mod's page in the Mods tab shows the same, how many of the game's
   checks it could bind, the rewards set, and every setting it had to set back (below).
3. Start a **new file**: the starting items of the preset are given once (an ocarina, a Deku shield...). Play. A
   chest gives the seed's item, and the log names each check by OoTR's name (`check: KF Kokiri Sword Chest: Bow`) for
   a tracker reading the log. Near a gossip stone, its hint shows on the HUD; from the next start of the game the
   stones say the seed's hints themselves.
4. Not a race: the **spoiler log** (OoTR's JSON, with this mod's additions) is in the mod's global storage
   (`spoiler/<digest>/<n>`, `spoiler/last` names the newest), on this PC.

A save remembers its seed: loading a file started with another seed says so on the mod's page.

## Racing

Everyone in a race uses the same **seed text**, the same **settings** (the preset and every row changed from it, or
share the "More OoTR settings" JSON) and **Race seed** on. Compare the five hash icons before the start. The hash is
made from the text, the settings, the race toggle and **which of the game's checks bound**: two PCs whose games bind
differently (another game update, a mod that changes the maps) see different icons, as they would play different
seeds. A race seed writes no spoiler log; its hash differs from the same seed with one.

## What the game does, and what it cannot do yet

The generator is OoTR's whole fill (the **Shuffle** setting's "Everything OoTR shuffles", for its spoiler log). In the
game, the mod changes what Longshot's API lets it change:

- **the drops of the game's placements** (chests, and any placement with a `Drop__DropActor`): `rules.rewards`;
- **songs**: a song location's teacher gives the seed's item there (an event's give, `rules.rewards`' `where.gives`;
  songs on song locations, or in dungeons);
- **starting items** with the dungeons' keys, boss keys, maps and compasses (`items.grant`'s `Item_Dungeon_*`), and
  keys removed ("keysy": each dungeon's keys given at the start, so its doors open);
- **the world's state**: the forest's exit, the Door of Time, Kakariko's gate, the trials not chosen, Ganon's boss key
  removed (`world.setState`), once a new playthrough is in play;
- **the starting age** (`player.setAge`: an adult start is reloaded as the adult once);
- **the gossip stones' texts**: once a seed is made, its hints are kept for the game's own stones (their labels read
  from the maps) and the content module makes the stones say them **from the next start of the game**; until then, and
  for a stone the mod did not find, the HUD shows the hint near a stone;
- **cutscenes skipped** by name (**Cutscenes skipped**: the game's event names, comma-separated; `rules.skips`).

Everything else stays the game's own, and the seed's logic knows it: an NPC's gift stays the gift (an event flow's
gifts have no giver to tell them apart by; songs are unique), a shop sells its own stock, and the fill works around
them. A setting that needs what the API cannot do is set back to what the game does, and the seed lists it
(`adjusted_settings` in the spoiler log, the mod's page): Zora's Fountain, Gerudo's Fortress, the rainbow bridge and
Light Arrows conditions, Ganon's boss key placed by a condition, a random starting age, the forest open past Mido,
token / shop / scrub / cow / NPC / dungeon reward shuffles, songs anywhere.

A drop location the mod could not bind (its kind found a different number of times in its maps than OoTR lists, or
its area has no map the mod knows) keeps the game's item, and the logic counts it there. The Fire Temple's keys stay
where the game has them (OoTR's logic counts a key for a door its ROM opens; the game keeps that door), and a dungeon
whose keys all stay the game's own is given its keys by the logic (OoTR's key logic cannot follow some vanilla
layouts, the Water Temple's): the game's own layout is the one its designers made to be completed.

### The API gaps: what was built, what is left

Each was built in Longshot's core (the Modding API pull request), with game-free tests; what a game run must confirm
is in [the last section](#what-a-game-run-must-confirm) and in each feature's reference page.

| # | What | Now |
|---|---|---|
| 1 | A map's placements | `content.read.placements(map, { param, actor })`, each with its `file` and `name` ([content.md](../../docs/content.md#reading-the-games-data)) |
| 2 | Rewards for what is not a drop | `rules.rewards.add({ where: { gives, map?, giver? }, give })`: what an event action gives (NPCs' gifts, prizes, songs, scrubs', shops' sales), at OneShotAddOrRemovePouchContent's buffer ([rules.md](../../docs/rules.md#rewards)); `content.change` for placed items and scrubs' stock. Used here: songs. Left: shops' prices, cows' milk, tokens, NPC gifts by giver (event flows have none) |
| 3 | Settings in the content module | `settings.get` there, read only; the content plan kept by the `restart` settings' values, so a change reruns it ([settings.md](../../docs/settings.md#in-the-content-module)). Used here: the stones' texts |
| 4 | The world's state by name | `world.states()`, `state(name)`, `setState(name, value)` over the game's own switches ([writes.md](../../docs/writes.md#the-worlds-state)). Left: Zora's Fountain, the bridge (an enum step), the carpenters |
| 5 | The starting age, a spawn | `player.setAge(age)`, `world.destinations()`, `world.travel(map)` (the game's own map change) |
| 6 | Dungeon items | `items.grant` / `held` / `remove` of `Item_Dungeon_<Map\|Compass\|BossKey\|SmallKey>_<dungeon>` (the game's DungeonInfo flags); keysy by the counts |
| 7 | Taking an item back | `items.remove(item, { count })` |
| 8 | Entrances | `content.change` of an exit's destination parameters (`NextBancParamNameChild/Adult`, `NextStartPosName`), listed by `read.placements(map, { actor: "FieldAndDungeonEntranceEventRequestActor" })`: an entrance is redirected by data, at the next start. Not used here yet: OoTR's entrance logic is not imported |
| 9 | Ice traps, new items with an icon | Not built: a new pause-menu slot needs a new pane in the game's layout (no writer), and a new icon file a writer too. Possible with what exists: an ice trap as `actors.spawn` of a copy of an ice-element attacker at Link on `granted`; a triforce piece as a `content.item` copy of a counted key item in an existing slot |
| 10 | Cutscene skips | `rules.skips.add({ event })`: the event's timelines left unstarted and its script told it was skipped, as Skip opening |

Master Quest dungeons: the remake has none.

## Parity

What OoT Randomizer 9.1, Ship of Harkinian's randomizer, Archipelago's OoT world and Clawshot (the remake's own
randomizer: RomFS mods made from the player's dump) do, and this mod: **engine** is the generator (its full mode, in the
spoiler log), **game** what reaches the game with Longshot's API 37 (the gaps above built). Y yes, P partial, N no.

| Feature | OoTR 9.1 | SoH | Archipelago | Clawshot | Engine | Game |
|---|---|---|---|---|---|---|
| Seed text, deterministic | Y | Y | Y | Y | Y (SHA-256 of text and settings; xoshiro128**) | Y |
| Settings string / presets | Y / 12 | P / 5 | YAML | Y / 2 | OoTR's names / 9 glitchless presets | Y |
| Glitchless logic, tricks | Y, 187 | Y, 202 | Y | P | Y: OoTR's (132 tricks its glitchless logic reads) | Y |
| Glitched logic | Y | N | Y | N | N (not imported) | N |
| No logic | Y | Y | Y | N | Y | Y |
| All locations / beatable only | Y | Y | P | P | Y | Y |
| Excluded locations | Y | Y | Y | N | Y | Y |
| Plando | Y | Y | P | N | N | N |
| Fill | assumed | assumed | AP fill | OoTR's | OoTR's assumed fill (dungeon items, rewards, songs, progression, rest) | Y |
| Solver proves beatable | Y | Y | Y | Y | Y (and the seed is played back by a second check) | Y |
| Songs | Y | Y | Y | Y | Y (song / dungeon / any) | Y: on song locations or in dungeons (an event's give) |
| Gold Skulltula tokens | Y | Y | Y | P | Y | G2 |
| Small keys / boss keys | Y | Y | Y | P | Y: vanilla, own dungeon, any dungeon, overworld, anywhere, removed | P: where a key's chest binds; removed (keysy) by the dungeons' counts |
| Ganon's boss key | Y | Y | Y | P | Y: + Light Arrows cutscene, stones, medallions, rewards, tokens, hearts | P: vanilla or removed |
| Maps and compasses | Y | Y | Y | P | Y | P: bound chests; start with (items.grant) |
| Key rings, silver rupees | Y | Y | N | N | N | N |
| Shops (shopsanity, prices) | Y | Y | Y | P | Y (random prices, wallets) | N: the sale's give can change (gap 2), not its price |
| Scrubs | Y | Y | Y | P | Y | N here: `content.change` of their stock is built, not used yet |
| Cows | Y | Y | Y | N | Y | N (milk is a bottle's contents) |
| Freestanding items | Y | Y | Y | P | Y | N here: `content.change` of the placed actor is built, not used yet |
| Pots, crates, beehives, wonderitems | Y | Y | Y | N | N (not placements the save keeps) | N |
| Grass, fish, fairies, souls, abilities | N | Y | N | N | N | N |
| Kokiri Sword | Y | Y | Y | Y | Y | Y (a chest) |
| Ocarinas, egg / letter, child and adult trade, Gerudo card, beans, merchants | Y | Y | P | N | Y | N (an event flow's gifts have no giver to key by) |
| Ocarina notes | Y | Y | N | N | N | N |
| Open forest / Door of Time / fountain / fortress / Kakariko | Y | Y | Y | P | Y | P: the forest's exit, the Door of Time, Kakariko's gate (world.setState); not the fountain, the fortress |
| Rainbow bridge conditions | Y | Y | Y | P | Y | N (vanilla: an enum step no mod writes yet) |
| LACS condition, trials | Y | Y | Y | N | Y | P: trials (the ones not chosen cleared); LACS vanilla |
| Triforce hunt | Y | Y | Y | N | N | N |
| Starting inventory | Y | Y | P | N | Y | Y (items.grant: pouch items, songs, dungeon items) |
| Starting age | Y | Y | Y | N | Y | Y: child or adult (player.setAge); random as child |
| Item pool (plentiful ... minimal) | Y | Y | Y | N | Y | Y |
| Ice traps | Y | Y | Y | N | N | N (gap 9: no slot; a spawned ice attack is possible) |
| Damage multiplier, OHKO | Y | Y | Y | N | logic only | N (damage-tuner shows rules.damageTaken) |
| Hints: always, sometimes, WotH, goal, barren (foolish), item, song, overworld, dungeon, important checks, junk | Y | Y | Y | P | Y (dual and entrance as sometimes; goal as path of the hero) | Y: the stones' own texts from the next start; the HUD until then |
| Hint distributions | Y, 17 | 4 | 7 | 1 | Y: OoTR's files | Y |
| Spoiler log, race mode, hash icons | Y | Y | Y | P | Y | Y |
| Entrance shuffle | Y | Y | P | N | N | N (the redirect is built, `content.change`; OoTR's entrance logic is not imported) |
| Master Quest | Y | Y | Y | N | N | N (none in the remake) |
| Multiworld | Y | N | Y | N | N | N (items.grant with keys is a client's core: check-gift) |
| Cutscene skips | Y | P | Y | P | N | P: the events named in **Cutscenes skipped** (rules.skips) |

## Where every table came from

| Table | From | Licence |
|---|---|---|
| `src/data/ootr-world.ts` (regions, every location's, event's and exit's rule), `ootr-helpers.ts`, `ootr-locations.ts` (names, types, vanilla items, categories), `ootr-items.ts`, `ootr-settings.ts`, `ootr-tricks.ts`, `ootr-hints.ts` (hint texts), `ootr-hint-areas.ts`, `ootr-hint-dists.ts`, `ootr-presets.ts` | OoT Randomizer 9.1 (github.com/OoTRandomizer/OoT-Randomizer, tag v9.1), read as data by `tools/import_ootr.py`: its `data/World/*.json` (not the MQ files), `data/LogicHelpers.json`, `data/Hints/*.json`, `data/presets_default.json`, and the literal tables of `LocationList.py`, `ItemList.py`, `SettingsList.py`, `SettingsListTricks.py`, `HintList.py`, `Hints.py` (parsed with `ast`, never run). OoTR's ROM addresses, scene and actor ids are left out | MIT (OoTR's top level; its GPL folders, `bin/` and `Notes/`, are not read): `src/data/LICENSE-OoTR.txt` |
| The rule engine, search, fill, playthrough, hints, spoiler (`src/engine/`) | Written for this mod, following OoTR's documented semantics (its RuleParser's `here`/`at` subrules and constant folding, its State functions, its item pool's starting state, its shop rules, its fill order) | GPL-3.0-or-later (OoTR's MIT allows the adaptation; its notice is kept) |
| `src/game/names.ts` (item actor names) | Longshot's own: `gpu/vk/oot_cheat_items.h` (the Debug tab's inventory) and `docs/dev/reference/items.md` | GPL-3.0-or-later |
| `src/game/bind.ts` (map names and groups) | Longshot's own: `assets/modding/system/discord`'s map names; the grouping by OoTR's hint areas is this mod's | GPL-3.0-or-later |
| The game's checks | **Read at run time** from the player's own game (`content.read.placements`) | none in the repository |

Not taken: dyst's SoH race randomizer draft (MIT) translates Ship of Harkinian's generator, whose randomizer has no
licence file (only its `3drando/` is OoTR's MIT), and binds through Clawshot's census of the remake's checks, which is
made from the game's files (placement ids): neither is in this mod. Clawshot (MIT) was read for what it shuffles, not
for its data. SoH and Archipelago were read for their feature lists only (Archipelago's OoT world is MIT, a port of
OoTR 7.1).

## How it works

| File | What |
|---|---|
| `src/main.tsx` | The mod: settings to input, the maps read, the worker driven, rewards and songs' gives, starting items, the world's state and age, skips, checks, hints (HUD and the stones' texts kept), HUD and page |
| `src/worker.ts` | The worker: the drop locations, the binding, the seed in steps of at most 2 s, then its check |
| `src/game/input.ts` | mod.json's settings as OoTR's |
| `src/game/bind.ts` | OoTR's drop locations bound to the game's placements by map group and drop kind |
| `src/game/names.ts` | OoTR's items as the game's actors; progressive tiers; drop kinds |
| `src/game/spoiler.ts` | The spoiler log (OoTR's JSON keys) |
| `src/game/world.ts` | The dungeons' items by the game's names; the world's states a seed's settings open |
| `src/content.ts` | The content module: the stones' texts the entry kept, given to the game's own Gossip Stones at the start |
| `src/engine/rules.ts` | OoTR's rule language parsed and compiled to closures |
| `src/engine/world.ts`, `search.ts` | The world of a seed; what Link can reach, per age, with events |
| `src/engine/settings.ts` | Defaults, presets, starting items, the modes' capabilities, what is set back and why |
| `src/engine/fill.ts`, `generate.ts` | The pool and the assumed fill; the seed, step by step: playthrough, required items, barren areas, hash |
| `src/engine/hints.ts`, `verify.ts` | Hints by OoTR's distributions; a seed checked from what it says |
| `tools/import_ootr.py` | Makes `src/data/` from an OoTR checkout: `python -I tools/import_ootr.py <OoT-Randomizer>` |

## Tests

```sh
node assets/modding/packages/mod-tools/bin/longshot-mod.js test assets/modding/examples/randomizer
```

- `test/generate.test.ts`: the same text and settings give the same seed, whatever was generated before; other
  settings another; **every offered preset's seeds beatable** (three each, in both modes), each checked by
  `verify.ts`: won from its starting items, every location reachable when the settings ask, fixed locations holding
  their vanilla items, dungeon items where their setting says, excluded locations junk, songs on songs, **every hint
  true** (way of the hero, barren, location and item hints) and every stone given one.
- `test/settings.test.ts`: the mod's settings as OoTR's, settings kept by seeds, what the game cannot do set back.
- `test/game.test.ts`: the fake game with made-up placements: binding by kind (one sure, two together, a missing one
  left), the rewards and the claim, a race keeping no spoiler, starting items granted once, checks logged, songs' gives
  changed, the world's states set, the stones' texts kept for the content module; and a game test (UNCONFIRMED) for a
  run with a seed typed in.
- `tests/game-features/placements`: `content.read.placements` in the game (UNCONFIRMED).

## What a game run must confirm

1. `content.read.placements` reads every map in `src/game/bind.ts` (the log's `maps this game does not have` is
   empty or names maps that are really absent), and chests' drops are in their placements' `Drop__DropActor`.
2. How many of OoTR's drop locations bind (`bound N of M`), and the debug line of kinds whose counts differ: the
   map groups (Lon Lon Ranch and Lake Hylia in Hyrule Field's maps?) and drop kinds (the remake's names for keys,
   maps, compasses, rupees, hearts) may need changes.
3. A bound chest gives the seed's item: its model, the item in the pouch, `granted`'s line; progressive items give
   their next tier after a map load; a key from another dungeon's chest counts for its own dungeon.
4. The worker makes a seed in QuickJS within its budget (each message under 10 s; the log's progress steps), and how
   long a seed takes from the title screen.
5. Starting items arrive in a new file, once, and not again after a load; the dungeons' keys and maps given at the
   start show on the HUD and the pause map, and a door opens with a key given so.
6. `items.checked` names the bound chests' ids, so the log's `check:` lines appear.
7. A song's teacher gives the seed's item (the `rewards.gift` site reached with `Item_Melody_*`), and whether the
   teacher still teaches when Link already has that song from elsewhere (else that location is unreachable).
8. The world's states: the forest's exit open, the Door of Time open, Kakariko's gate open, the trials cleared, each
   holding across a map change and a reload; the game's level logic not setting them back.
9. An adult start: `player.setAge("adult")` on a new file reloads Link as the adult, and the game plays on from there.
10. The stones: their labels found (`gossip stones: N stones`), and at the next start the stones say the hints (the
    content stage's log `content: ... texts`); the Mask of Truth's condition on them.
11. A cutscene named in **Cutscenes skipped** is skipped cleanly (the log's `skips: <name> asked for`).
12. The spoiler log in global storage, readable after the session.
