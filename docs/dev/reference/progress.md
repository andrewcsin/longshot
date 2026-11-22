# The progress editor

The Debug tools' **Progress** page (the Debug tab with Debug tools on, then Progress) moves the story to any dungeon with
a slider, and sets the game's saved flags one by one. Its game side is `host/oot_progress.c` (the catalog:
`host/oot_progress_catalog.c`), its page `gpu/vk/menu/progress.cpp`, vk_menu.cpp's page 6.

## Where the flags come from

The game keeps its progress in GameDataMgr, each flag named by the MurmurHash3 (x86, 32 bits, seed 0) of its name. The
page's first open starts a reader thread over the player's own RomFS, as the boss heart containers' ids are read
(`host/oot_heart_containers.c`): nothing of the game is written in this repository.

- **Which flags there are:** `GameData/GameDataList.<build>.byml.zs` (the `zs.zsdic` dictionary of
  `Pack/ZsDic.pack.zs`). It lists each flag's hash, kind, save file and reset type. The page keeps the kinds a slot's save
  holds (`SaveFileIndex` 0, `progress.sav`): Bool, Int, Enum and Bool64bitKey. In the game's data that is about 10,200
  Bools, 1,100 Ints, 100 Enums and 11,700 Bool64bitKeys.
- **Their names:** the list holds hashes only. Every run of name characters in `Event/EventFlow` and `Logic` (a few
  tens of MB, read in a fraction of a second) is hashed whole and by its parts between `.`, `[` and `]`, and matched. An
  Enum is also tried as `Step_` and each beginning of a run that ends before an `_`: the story's chapters are named
  `Step_SageOfForest`, their other names begin `SageOfForest_IsAfter_...`. This names about a quarter of the Bools and
  nearly half of the Enums; the rest are shown by their hash.
- **An Enum's values** are the hashes of its `RawValues`' names, which GameDataList holds.
- **A chest's "opened"** is a Bool its AI names at run time: `AI/TreasureBox.module` asks
  `QueryGetNonStructGameDataStruct` with the chest's instance id, and the flag is `IsTreasureBoxOpen.<its placement id in
  decimal>` (the Kokiri Sword's chest: `IsTreasureBoxOpen.16757992849254467386`). GameDataList declares one for each of the
  game's 194 chests; on a finished save every dungeon chest's is 1. The one chest model with none (`Obj_TBox_A_04`, 6
  chests) is a Bool64bitKey by its placement id instead. Every map (`Banc/<folder>/*.bcett.byml.zs`) gives its chests
  (`Obj_TBox...` actors) and what each gives (`Drop__DropActor`): a milestone's when the folder is one of its areas, the
  overworld's otherwise (their own section of the page; the slider leaves them).
- **The Bool64bitKey flags** are the placements a finished game has collected or broken: in a finished save 100 Gold
  Skulltulas, 80 silver rupees, 13 pieces of heart, the 8 boss heart containers, broken rocks and cracked walls. A save
  lists only those set.
- **Kept or temporary:** a flag whose reset type has bit 1 or bit 32 is taken as temporary (left at a scene change, or a
  talk's), and a milestone leaves it alone. This is a guess from what carries those bits (a missed song, the room Link is
  in), not from the game's code.

## The story slider

The story is the game's own chapters: Enum flags `Step_<chapter>` with ordered steps (`NotReady`, `Ready`, `Step01`, ...,
`DefeatBoss`, `GoToWarpPoint`, `Complete`). The world asks whether a chapter is at or past a step (the BoolExp flags
`<chapter>_IsAfter_<step>_Exp`). The slider's positions are the main chapters' steps after `NotReady`, in the story's
order, and each milestone's marker is its last chapter's `Complete`:

| Milestone | Chapters | Its flags' first word | Rewards given |
|---|---|---|---|
| Deku Tree | Meet_DekuTree, Get_StoneOfForest | InsideTheDekuTree, Gohma | Kokiri Sword, Deku Shield, Fairy Ocarina, Kokiri's Emerald |
| Hyrule Castle | Goto_HyruleCastle | HyruleCastle | Zelda's Letter, Zelda's Lullaby |
| Dodongo's Cavern | Get_StoneOfFire | DodongoCavern, KingDodongo | Saria's Song, Goron's Bracelet, Goron's Ruby |
| Jabu-Jabu's Belly | Get_StoneOfWater | InsideJabuJabuBelly, Barinade | Zora's Sapphire |
| Door of Time | DoorOfTime | DoorOfTime | Ocarina of Time, Song of Time, Master Sword |
| Forest Temple | SageOfForest | ForestTemple, PhantomGanon | Hookshot, Minuet of Forest, Forest Medallion, Prelude of Light |
| Fire Temple | SageOfFire | FireTemple, Volvagia | Goron Tunic, Bolero of Fire, Fire Medallion |
| Water Temple | SageOfWater | WaterTemple, Morpha | Iron Boots, Zora Tunic, Serenade of Water, Water Medallion |
| Shadow Temple | SageOfShadow | ShadowTemple, BottomOfTheWell, BongoBongo | Lens of Truth, Nocturne of Shadow, Shadow Medallion |
| Spirit Temple | SageOfSpirit | SpiritTemple, Twinrova | Silver Gauntlets, Mirror Shield, Requiem of Spirit, Spirit Medallion |
| Ganon's Castle | AllSage | InsideGanonCastle | Light Medallion, Light Arrow |
| Ganon | Defeat_Ganon, EscapeFromCrumblingGanonCastle | FinalBattleField, DungeonBossGanon | |

This table (`MILESTONES` in `host/oot_progress.c`) is the only part written by hand: the order and the words. A flag is a
milestone's when its name begins with one of its first words (then `_` or `.`), or `DungeonInfo.<dungeon>.`, or one of
its name's parts begins with one of its other words (a boss's); the first milestone that matches takes it. Pieces of
heart and Gold Skulltulas are collectibles, not the story's: no milestone takes a flag whose name says one
(`HeartPiece`, `Skulltula_Gold`, `Token_Gold`, ...) or a chest that gives one. A boss's heart container is the story's.

Moving the slider from where the story is to another position (Confirm; going back asks a second Confirm):

1. Every chapter goes to its step at the new position: those before it `Complete`, those after `NotReady`.
2. Every milestone whose marker lies between the two positions is done (forward) or undone (back): its kept Bool flags
   set or cleared; its chests that matter to the story opened or closed (one that gives a key item, or a dungeon's small
   key, map, compass or boss key; rupee, ammunition and seed chests are left as they are), with the key items they give;
   the overworld's chests that give one of its rewards opened or closed with it (the Kokiri Sword's with the Deku Tree,
   the Hookshot's in the Graveyard with the Forest Temple, the Iron Boots' in the Ice Cavern with the Water Temple, the
   Silver Gauntlets' and the Mirror Shield's at the Desert Colossus with the Spirit Temple); and its rewards given or taken. Items go through
   the Inventory editor's own path (`hos_oot_item_set` in `host/hos_main.c`): only its items, as it unlocks and relocks
   them; ammunition, rupees, hearts and a dungeon's keys are left (the dungeon's map, compass and boss key are its
   `DungeonInfo` flags).
3. The changes are queued and made on the game's thread, 48 a frame with at most 4 items (each an event).

The world follows at the next map change: a scene already loaded keeps what it read when it loaded.

## What a change lasts

A change is the game's data in memory, as the game's own changes are until it saves: a save the player makes keeps it, a
reload without one undoes it. From the first change on the page the game side keeps a snapshot (each flag's value before
its first change, each item the page gave or took). Leaving the page with changes asks:

- **Keep** (Confirm): the snapshot is dropped and the changes stay; the next save the player makes keeps them.
- **Put back** (Back): every changed flag and item is set back to the snapshot.

Until one or the other, the game's autosaves at a map change wait (`hos_oot_trace_save` in `host/hos_main.c`, the
same place the Autosave option skips them), so a change can reach a save file only through a save the player makes. A
put back after such a save undoes the game's data, not the file.

## How a change is made

On the game's thread (`hos_oot_progress_frame`, each frame from host/hos_main.c's debug tools):

| Kind | How |
|---|---|
| Bool | `GameDataMgr_SetBool` (`f_806a2b20`, mgr, value, hash): queues the live value and the save's copy |
| Int | the Int setter (`f_80183b70`, mgr, value, hash), as host/game code on the Modding API branch found it |
| Enum | the Enum setter (`f_80400980`, mgr, value's hash, hash) |
| Bool64bitKey | its entry's byte written in place (`mgr+0xc58`: a count, then 16-byte entries sorted by id, the value at `+12`) |

The Enum setter was found by its container's offsets: the containers are 0xc0 apart (Bool `+0x008`, Int `+0x0c8`,
Float `+0x188`, Enum `+0x248`), and the Int setter probes its table at the container `+0x18` and queues at `+0x30`. A
search of the lifted code for functions with an atomic compare-exchange that read `+0x260` and `+0x26c` and queue at
`+0x278` and `+0x280` found the Int setter's shape at the Enum container in two functions; `f_80400980` takes the
arguments in the Int setter's order. GameDataMgr's queue drain (`f_80bb9980`) has no part for Bool64bitKey, so the game
writes those in place too; whether such a write reaches the save is one of the things a game run confirms (below).

While the page is drawn the game's thread reads every flag's value each quarter second (the containers' tables walked
whole); the page shows them, and redraws when one changed.

## What a game run has to confirm

On a save at the start of the game:

1. The page opens and lists the flags (the log: `progress: N flags of a slot's save, M named; the story ...`).
2. The slider moved to after the Forest Temple: after a map change, the Forest Temple's Sage is awake, its chests are
   open, the Fairy Bow, the Hookshot and the medallions before it are in the inventory, and the map change's autosave
   waited (the log). Kept and saved, a reload keeps it all, chests included; put back,
   the next map change shows the game as it was.
3. An Enum stepped by hand (a chapter on the Story section) and a Bool toggled are what the next read shows.
4. Moving back to before the Forest Temple undoes it after a map change.
