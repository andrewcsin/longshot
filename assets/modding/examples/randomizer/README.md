# Randomizer

An Ocarina of Time randomizer for the remake, as a Longshot mod: **OoT Randomizer 9.1's logic, presets and hints**, a
seed from a text, a solver that proves every seed beatable, a spoiler log, race seeds without one, and the five hash
icons racers compare. It changes what the game's chests give through Longshot's API (`rules.rewards`), reads the
game's own checks from the player's game at run time (`content.read.placements`), and holds **no game data**: no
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
   a tracker reading the log. Near a gossip stone, its hint shows on the HUD.
4. Not a race: the **spoiler log** (OoTR's JSON, with this mod's additions) is in the mod's global storage
   (`spoiler/<digest>/<n>`, `spoiler/last` names the newest), on this PC.

A save remembers its seed: loading a file started with another seed says so on the mod's page.

## Racing

Everyone in a race uses the same **seed text**, the same **settings** (the preset and every row changed from it, or
share the "More OoTR settings" JSON) and **Race seed** on. Compare the five hash icons before the start. The hash is
made from the text, the settings, the race toggle and **which of the game's checks bound**: two PCs whose games bind
differently (another game update, a mod that changes the maps) see different icons, as they would play different
seeds. A race seed writes no spoiler log; its hash differs from the same seed with one.

## What the game cannot do yet

The generator is OoTR's whole fill (the **Shuffle** setting's "Everything OoTR shuffles", for its spoiler log), but in
the game the mod changes only what Longshot's API lets it change: **the drops of the game's placements** (chests, and
any placement with a `Drop__DropActor`). Everything else stays the game's own, and the seed's logic knows it: a song
stays the song its teacher teaches, an NPC's gift stays the gift, and the fill works around them. A setting that would
need what the API cannot do is set back to what the game does, and the seed lists it (`adjusted_settings` in the
spoiler log, the mod's page): open forest, Door of Time, Zora's Fountain, Gerudo's Fortress, Kakariko's gate, the
rainbow bridge and Ganon's boss key conditions, Ganon's trials, the starting age, song / token / shop / scrub / cow /
NPC / dungeon reward shuffles.

A drop location the mod could not bind (its kind found a different number of times in its maps than OoTR lists, or
its area has no map the mod knows) keeps the game's item, and the logic counts it there. The Fire Temple's keys stay
where the game has them (OoTR's logic counts a key for a door its ROM opens; the game keeps that door), and a dungeon
whose keys all stay the game's own is given its keys by the logic (OoTR's key logic cannot follow some vanilla
layouts, the Water Temple's): the game's own layout is the one its designers made to be completed.

### The API gaps, and what would close them

| # | What | Why a randomizer needs it | Proposed shape |
|---|---|---|---|
| 1 | ~~A map's placements~~ | The game's checks by id, from the player's game | **Added** with this mod: `content.read.placements(map, { param })` ([content.md](../../docs/content.md#reading-the-games-data)) |
| 2 | Rewards for what is not a drop | Songs, NPCs' gifts, minigames, trades, cutscene items, Great Fairies, shops' stock, scrubs, cows, Gold Skulltula tokens, freestanding items (placed as items, not dropped) | `rules.rewards.add({ where: { location } \| { gift: "<event or actor>" } \| { song: "<song>" } \| { shop, slot }, give: { item, count?, price? } })`, applied where the game gives the item (the event action `OneShotAddOrRemovePouchContent`, the song's `IsGet` flag, the shop's stock) |
| 3 | The content module sees the mod's settings | Gossip stones' texts in the game's own text boxes, per seed; a seed's items shown in shops | `content` context: `settings.get` (read only), the content stage run again when a `restart` setting changes |
| 4 | The world's state by name | Open forest, Door of Time, King Zora, the carpenters, Kakariko's gate, the bridge, trials, Ganon's boss key by condition | `world.open(name)` / named story flags the game's list has, documented: `game.flags` with the flags' names listed for mods (a table of the story's flags in the docs, read from the game's code) |
| 5 | The starting age, a spawn | Adult starts, random spawns | `player.setAge(age)` at a save's first load; `player.spawnAt(entrance)` |
| 6 | Dungeon items in `items.grant` / `held` | Starting with keys, maps, compasses; keysy; boss keys by condition (Ganon's) | `grant("SmallKey:<dungeon>")`, `held(...)`; and the doors: `world.unlock(door)` |
| 7 | Taking an item back | A vanilla gift that should be another item (before gap 2) | `items.remove(item, count)` |
| 8 | Entrances | Entrance shuffle (dungeons, interiors, grottos, overworld, warp songs, owls, spawns) | `world.entrances()` and `rules.entrances.add({ from, to })` |
| 9 | Ice traps, new items with an icon | OoTR's ice traps, triforce pieces, key rings, silver rupee pouches | `content.item` with a pause-menu slot and icon (content.md's "What is not yet") |
| 10 | Cutscene skips | OoTR's skips (Rauru, escape, guard stealth, Epona race...) | named skips the host knows (`game.skip("rauru")`), as Skip title is |

Master Quest dungeons: the remake has none.

## Parity

What OoT Randomizer 9.1, Ship of Harkinian's randomizer, Archipelago's OoT world and Clawshot (the remake's own
randomizer: RomFS mods made from the player's dump) do, and this mod: **engine** is the generator (its full mode, in the
spoiler log), **game** what reaches the game today. Y yes, P partial, N no, G an API gap (above).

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
| Songs | Y | Y | Y | Y | Y (song / dungeon / any) | G2 |
| Gold Skulltula tokens | Y | Y | Y | P | Y | G2 |
| Small keys / boss keys | Y | Y | Y | P | Y: vanilla, own dungeon, any dungeon, overworld, anywhere, removed | P: where a key's chest binds (keysy G6) |
| Ganon's boss key | Y | Y | Y | P | Y: + Light Arrows cutscene, stones, medallions, rewards, tokens, hearts | P: placed only (G4) |
| Maps and compasses | Y | Y | Y | P | Y | P (bound chests) |
| Key rings, silver rupees | Y | Y | N | N | N | N |
| Shops (shopsanity, prices) | Y | Y | Y | P | Y (random prices, wallets) | G2 |
| Scrubs | Y | Y | Y | P | Y | G2 |
| Cows | Y | Y | Y | N | Y | G2 |
| Freestanding items | Y | Y | Y | P | Y | G2 (placed items) |
| Pots, crates, beehives, wonderitems | Y | Y | Y | N | N (not placements the save keeps) | N |
| Grass, fish, fairies, souls, abilities | N | Y | N | N | N | N |
| Kokiri Sword | Y | Y | Y | Y | Y | Y (a chest) |
| Ocarinas, egg / letter, child and adult trade, Gerudo card, beans, merchants | Y | Y | P | N | Y | G2 |
| Ocarina notes | Y | Y | N | N | N | N |
| Open forest / Door of Time / fountain / fortress / Kakariko | Y | Y | Y | P | Y | G4 |
| Rainbow bridge conditions | Y | Y | Y | P | Y | G4 (vanilla) |
| LACS condition, trials | Y | Y | Y | N | Y | G4 |
| Triforce hunt | Y | Y | Y | N | N | N |
| Starting inventory | Y | Y | P | N | Y | Y (items.grant: pouch items and songs; keys G6) |
| Starting age | Y | Y | Y | N | Y | G5 |
| Item pool (plentiful ... minimal) | Y | Y | Y | N | Y | Y |
| Ice traps | Y | Y | Y | N | N | G9 |
| Damage multiplier, OHKO | Y | Y | Y | N | logic only | N (damage-tuner shows rules.damageTaken) |
| Hints: always, sometimes, WotH, goal, barren (foolish), item, song, overworld, dungeon, important checks, junk | Y | Y | Y | P | Y (dual and entrance as sometimes; goal as path of the hero) | P: on the HUD near a stone (G3) |
| Hint distributions | Y, 17 | 4 | 7 | 1 | Y: OoTR's files | Y |
| Spoiler log, race mode, hash icons | Y | Y | Y | P | Y | Y |
| Entrance shuffle | Y | Y | P | N | N | G8 |
| Master Quest | Y | Y | Y | N | N | N (none in the remake) |
| Multiworld | Y | N | Y | N | N | N (items.grant with keys is a client's core: check-gift) |
| Cutscene skips | Y | P | Y | P | N | G10 |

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
| `src/main.tsx` | The mod: settings to input, the maps read, the worker driven, rewards, starting items, checks, hints, HUD and page |
| `src/worker.ts` | The worker: the drop locations, the binding, the seed in steps of at most 2 s, then its check |
| `src/game/input.ts` | mod.json's settings as OoTR's |
| `src/game/bind.ts` | OoTR's drop locations bound to the game's placements by map group and drop kind |
| `src/game/names.ts` | OoTR's items as the game's actors; progressive tiers; drop kinds |
| `src/game/spoiler.ts` | The spoiler log (OoTR's JSON keys) |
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
  left), the rewards and the claim, a race keeping no spoiler, starting items granted once, checks logged; and a game
  test (UNCONFIRMED) for a run with a seed typed in.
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
5. Starting items arrive in a new file, once, and not again after a load.
6. `items.checked` names the bound chests' ids, so the log's `check:` lines appear.
7. Gossip stones' actor type matches `/Gossip/` (the HUD's hint); else the type to look for.
8. The spoiler log in global storage, readable after the session.
