# The progress editor

The Debug tools' **Progress** page (the Debug tab with Debug tools on, then Progress) does or undoes each dungeon, part of
the story and side quest at once, and sets the game's saved flags one by one. Its game side is `host/oot_progress.c` (the catalog:
`host/oot_progress_catalog.c`), its page `gpu/vk/menu/progress.cpp`, vk_menu.cpp's page 6.

## Where the flags come from

The game keeps its progress in GameDataMgr, each flag named by the MurmurHash3 (x86, 32 bits, seed 0) of its name. The
Debug tab shown (or the page's first open) starts a reader thread over the player's own RomFS, as the boss heart
containers' ids are read (`host/oot_heart_containers.c`): nothing of the game is written in this repository.

The read opens about 2,900 small files. Windows Defender checks a file the first time it is opened (8-10 ms, whatever its
size), and again once new definitions arrive (often several times a day) or its cache has let the file go: one file after
another that was 25 s at the page's first open, against 0.6 s for files already checked. The files are read and unpacked on
8 threads (`read_many`; more gain nothing), about 4 s when none are checked yet, and used in their order on the reader's
thread, so the result is the one a single thread gives. The log's `progress: read in N ms` line says where the time went.

- **Which flags there are:** `GameData/GameDataList.<build>.byml.zs` (the `zs.zsdic` dictionary of
  `Pack/ZsDic.pack.zs`). It lists each flag's hash, kind, save file and reset type. The page keeps the kinds a slot's save
  holds (`SaveFileIndex` 0, `progress.sav`): Bool, Int, Enum and Bool64bitKey. In the game's data that is about 10,200
  Bools, 1,100 Ints, 100 Enums and 11,700 Bool64bitKeys.
- **Their names:** the list holds hashes only. Every run of name characters in `Event/EventFlow` and `Logic` (a few
  tens of MB) is hashed whole and by its parts between `.`, `[` and `]`, and matched. An
  Enum is also tried as `Step_` and each beginning of a run that ends before an `_`: the story's chapters are named
  `Step_SageOfForest`, their other names begin `SageOfForest_IsAfter_...`. This names about a quarter of the Bools and
  nearly half of the Enums; the rest are shown by their hash.
- **An Enum's values** are the hashes of its `RawValues`' names, which GameDataList holds.
- **A chest's "opened"** is a Bool its AI names at run time: `AI/TreasureBox.module` asks
  `QueryGetNonStructGameDataStruct` with the chest's instance id, and the flag is `IsTreasureBoxOpen.<its placement id in
  decimal>` (the Kokiri Sword's chest: `IsTreasureBoxOpen.16757992849254467386`). GameDataList declares one for each of the
  game's 194 chests; on a finished save every dungeon chest's is 1. The one chest model with none (`Obj_TBox_A_04`, 6
  chests) is a Bool64bitKey by its placement id instead. Every map (`Banc/<folder>/*.bcett.byml.zs`) gives its chests
  (`Obj_TBox...` actors) and what each gives (`Drop__DropActor`): a group's when the folder is one of its areas, the
  overworld's otherwise (a folded list of their own; no group moves them but the ones that give its items).
- **An area's title card** is shown on the first visit: the game keeps `IsVisitLocation.<location>`, a Bool (a field
  of the Struct `IsVisitLocation`), for each row of `RSDB/Location.*.rstbl` (`Work/Location/<location>.game__location__Location.gyml`):
  36 areas, every one 1 on a finished save. The names come from the table's rows. A dungeon's goes with its group (done,
  its card is not shown again); the overworld's are the page's **Areas visited** list.
- **The Bool64bitKey flags** are the placements a finished game has collected or broken: in a finished save 100 Gold
  Skulltulas, 80 silver rupees, 13 pieces of heart, the 8 boss heart containers, broken rocks and cracked walls. A save
  lists only those set.
- **Kept or temporary:** a flag whose reset type has bit 1 or bit 32 is taken as temporary (left at a scene change, or a
  talk's), and no group sets it. This is a guess from what carries those bits (a missed song, the room Link is
  in), not from the game's code.

## The groups

The page is a list of groups that fold: the story's parts, then the side quests, then Everything else: the overworld's
chests, the areas visited, and every other named flag in lists by kind (below). A group's switch (Confirm on its line, or a click on its value) does all of it, or undoes it when it is
done; open (Right, or a click on its name), it lists its chapters' steps, its chests, the items it gives and its flags,
each set by hand, so a group can be left part done. Its line says **Done**, **Part done** or **Not done** from the values
read (its chapters' steps, its flags and the chests it opens; not its items).

A group lists last, under "Left as they are by its switch", the other named flags of its maps (their names begin with its
maps' folder, or with its `shown` words): where Link is, a room's switches, a fight, a boss rush's records. Its switch never
sets them (the flags above that its words leave out); they are there to find and set by hand. The Boss rush's are
`DreamWorld`, `DreamBossStage` and `Npc_Dream`; Jabu-Jabu's Belly's lift is the game's own spelling, `InsidejaubjabuBelly`.

Everything else's lists (`kCategories` in `gpu/vk/menu/progress.cpp`, by the first words of a name; the counts in the game's
data at the time of writing, ~1,580 flags in all): **Places** (~330, each under its area in the order the game comes to
them, the game's misspellings too: `Lostwood`, `HountedWasteland`, `DessertClossus`), Items and rewards found, People
(`Npc_...`), Cutscenes seen (`HavePlayedEvent.`), Navi's hints, Mini-games, Signs and notes read, Objects, enemies and
switches, Game state, Conversations (`HaveTalked...`, ~410), and Other flags (~100: side quests' steps no group has).

The first line searches. Confirm (or a click) gives it the keyboard (the menu's text field: Enter keeps the search, Esc
puts it back), and the lines are then the ones whose words or game name hold every word typed, from every group and list
as if all were open, each under its group and heading; the line says how many were found. Back clears a search before it
leaves the page. A scroll bar beside the lines says where they are in the whole; the mouse drags it, and a click on its
track takes the lines there. While a group or list runs past the top,
its line stays pinned there (and, in a list of places, the place's heading under it), so its name and its fold stay in
sight: a click on it folds it, and Q (the left shoulder) from inside it goes back to it, where Left folds it.

A line whose value steps (a chapter's step, any Enum or Int) shows it between arrows with where it is among its steps
(`Step 05 (9 of 12)`): Left and Right, or a click on either half, step it; Confirm takes a chapter to its last step, or
from there back to its first. A chapter stepped by hand moves no other chapter (the hand-off below is a group's).

A chapter is named and its steps told in the game's own words: its quest log (the challenge menu's pages,
`ChallengeMsg/Info_<chapter>.msbt` in the text archive of the player's language, `romfs/Mals`, the one the game loaded:
host/texts.c's `hos_texts_mals`), read with the catalog. Each step has what has happened (the label of its name, `Step05`)
and what to do next (`Step05_NextAction`); the chapter its title (`Name`: `Step_DoorOfTime` is "Three Spiritual Stones").
Under each chapter's line is its step's next action; the strip under the lines tells the chosen line in more words: a
chapter's step (what has happened, and the steps before and after it), a group's switch and where its chapters are, a
flag's game name and kind. The words are read from the player's own files when the page opens; none is in the repository.

Each line has the game's own picture of what it is beside its name: an item's (a reward, a chest's drop, a dungeon's key,
map or compass: the pause menu's, `UI/Tex/Icon/<pouch name>`), a song's symbol (`OcarinaMelodyIcon_00..12` of the
common UI textures, the pause menu's order), a side quest's map marker, a chest's or a boss's marker, a heart container.
The renderer decodes them from the player's RomFS in memory, on threads of their own when the page first asks (about half a
second once Defender has checked the files; `ui::icon`, gpu/vk/vk_imgui.cpp): each item's file (on 8 threads), and the
common UI textures streamed beside them (244 MB unpacked: only
the table at their head and the ~30 textures named kept), each cut to its shape and made 64 pixels square in one
texture. Nothing is written: no build step, no file in the game folder. The medallions and the Spiritual Stones are
3D models on the pause screen, with no flat picture: their lines have none. Until the icons are made, or without the
game's files, the page draws its lines without them.

The story is the game's own chapters: Enum flags `Step_<chapter>` with ordered steps (`NotReady`, `Ready`, `Step01`, ...,
`DefeatBoss`, `GoToWarpPoint`, `Complete`); the world asks whether a chapter is at or past a step (the BoolExp flags
`<chapter>_IsAfter_<step>_Exp`). A group ends at a chapter's step: `Complete`, or one before it when the chapter holds
more than one group (the Ice Cavern and the Water Temple are `Step_SageOfWater`'s; the Bottom of the Well and the Shadow
Temple `Step_SageOfShadow`'s; Gerudo Fortress and both halves of the Spirit Temple `Step_SageOfSpirit`'s). Done, its
chapter goes to that step (not back from a later one); undone, back to where the group before it in the same chapter
ends (`NotReady` for the first), not on from an earlier one. The groups of different chapters are free of each other, as
the game lets the temples be done in any order.

A chapter can wait for another: the game's chapter table (`RSDB/Challenge`, each row's `DependFlagName`,
`<chapter>_IsCompleted_Exp`) says which, and the game's end of that chapter moves it from `NotReady` to `Ready` (the Door
of Time waits for Hyrule Castle). A group done does the same for the chapters that wait for its own, when it leaves it
complete; undone, one still at `Ready` goes back to `NotReady`, and a chapter undone rests at `Ready` (not `NotReady`)
while the one it waits for is complete. Without it the next chapter never starts: the Door of Time's events (Zelda's
escape, the Ocarina of Time) wait for `Ready` and on.

`Step_DoorOfTime` is the game's "Three Spiritual Stones": Ready after Hyrule Castle, Impa's talk (Step01) and Zelda's
Lullaby (Step02) at its end, then the stones: the Goron Ruby's Step2_1 (Srep2_1_1 once told of the Zoras), the Zora
Sapphire's Step2_2, both Step03 ("Head to Hyrule Castle"). Hyrule Castle done takes it to Step02; after any group, a
chapter between Step02 and Step03 is set from the stones' chapters (`Get_StoneOfFire`, `Get_StoneOfWater`) complete, as
the game's own end of each does (`stones_step`), and a group undone rests there too. Then Zelda's escape (Step04) and the
Ocarina of Time.

The Door of Time's chapter is two groups. Ocarina of Time ends at Step05: the Song of Time learnt (`Dm_MelodyGet_Time`),
the door still shut, so playing the song at the altar opens it as the game does (the altar's event asks
`DoorOfTime_IsAfter_Step04_Exp`; the stones are counted as they are placed, `DoorOfTime_GetStoneCount`, which the page
leaves). Door of Time is the door opened (`Dm_TimeTemple_0010`, Step06; `Market_Child_TimeTempleDoor_Opened`) and the
Master Sword (`Complete`).

| Group | Chapter, to the step | Its flags' first word | Items it gives |
|---|---|---|---|
| Deku Tree | Meet_DekuTree, Get_StoneOfForest | InsideTheDekuTree, Gohma | Kokiri Sword, Deku Shield, Fairy Ocarina, Kokiri's Emerald |
| Hyrule Castle | Goto_HyruleCastle; DoorOfTime, to Step02 | HyruleCastle | Zelda's Letter, Zelda's Lullaby |
| Dodongo's Cavern | Get_StoneOfFire | DodongoCavern, KingDodongo | Saria's Song, Goron's Bracelet, Goron's Ruby |
| Jabu-Jabu's Belly | Get_StoneOfWater | InsideJabuJabuBelly, Barinade | Zora's Sapphire |
| Ocarina of Time | DoorOfTime, to Step05 | | Ocarina of Time, Song of Time |
| Door of Time | DoorOfTime | DoorOfTime, TimeTemple; TimeTempleDoor | Master Sword |
| Forest Temple | SageOfForest | ForestTemple, PhantomGanon | Hookshot, Minuet of Forest, Forest Medallion, Prelude of Light |
| Fire Temple | SageOfFire | FireTemple, Volvagia | Goron Tunic, Bolero of Fire, Fire Medallion |
| Ice Cavern | SageOfWater, to Step05 | IceCavern | Iron Boots, Zora Tunic, Serenade of Water |
| Water Temple | SageOfWater | WaterTemple, Morpha | Water Medallion |
| Bottom of the Well | SageOfShadow, to GetGlassTruth | BottomOfTheWell | Lens of Truth |
| Shadow Temple | SageOfShadow | ShadowTemple, BongoBongo | Nocturne of Shadow, Shadow Medallion |
| Gerudo Fortress | SageOfSpirit, to Step03 | GerudoFortress, GerudoValley | Gerudo's Card |
| Spirit Temple (child) | SageOfSpirit, to Step07_00 | DesertColossus | Requiem of Spirit, Silver Gauntlets |
| Spirit Temple (adult) | SageOfSpirit | SpiritTemple, Twinrova | Mirror Shield, Spirit Medallion |
| Ganon's Castle | AllSage | InsideGanonCastle, GanonCastle | Light Medallion, Light Arrow |
| Ganon | Defeat_Ganon, EscapeFromCrumblingGanonCastle | FinalBattleField, DungeonBossGanon | |

The side quests are groups of their own chapters, which no story group moves: Epona (`Get_Epona`, Epona's Song),
Biggoron's Sword, the masks, the scarecrow, Song of Storms, the Great Fairies (their gifts), the Fire and Ice Arrows,
Gerudo Training Ground (its flags only: it has no chapter), the running race, Richard the dog, Poe hunting, the diving
and target games, fishing and the boss rush.

Where the steps split a chapter is read from where the game uses them: `SageOfSpirit_IsAfter_Step01_Exp` and `Step03`
are the Gerudo Fortress map's, its guards' and a carpenter's, Gerudo Valley's and the Wasteland's guide's; the arrival
event (`Dm_SY_BancChangeArrive`) sets Step04 at the Desert Colossus cutscene and Step06 to Step07_00 at the Spirit
Temple from the Colossus; Steps 08 to 10 are the temple's rooms 33 and 34. `SageOfShadow`'s steps name the Lens
(`GotGlassTruth`, `GetGlassTruth`); `SageOfWater`'s Step01 to Step05 are read on the way to and through the Ice Cavern,
Step07 on in the temple. The exact step a group ends at is one of the things a game run confirms.

This table (`GROUPS` in `host/oot_progress.c`) is the only part written by hand: the order and the words. A flag is a
group's when its name begins with one of its first words (then `_` or `.`), or `DungeonInfo.<dungeon>.`, or one of its
name's parts begins with one of its other words (a boss's); else the last group of a chapter its name names
(`SageOfWater_EscapeFromWaterTemple` is the Water Temple's; a side quest's flags drop `SubEvent_`). Pieces of heart and
Gold Skulltulas are collectibles, not the story's: no group takes a flag whose name says one (`HeartPiece`,
`Skulltula_Gold`, `Token_Gold`, ...) or a chest that gives one. Nor one whose name says where Link is or a fight going
on (`InBattle`, `PlayerPos`, `IsIn`, `AreaCheck`, `WasReset`, `FightBegain`, ...): on a finished save those are off.
Nor a talk had (`HaveTalked...`: a conversation's, not progress); talks are in the Conversations list.

Done, a group's:

- chapters go to its step (above);
- kept Bool flags are set;
- chests that matter to the story are opened, with the key items they give: one that gives a key item (the Inventory
  editor's) or a dungeon's small key, map, compass or boss key. Rupee, ammunition and seed chests are left as they are;
- the overworld's chests that give one of its items are opened (the Kokiri Sword's with the Deku Tree, the Hookshot's in
  the Graveyard with the Forest Temple, the Iron Boots' with the Ice Cavern, the Silver Gauntlets' and the Mirror
  Shield's at the Desert Colossus with the halves of the Spirit Temple);
- items are given. Items go through the Inventory editor's own path (`hos_oot_item_set` in `host/hos_main.c`): only its
  items, as it unlocks and relocks them; the dungeon's map, compass and boss key are its `DungeonInfo` flags.

Undone, the same are cleared, closed and taken. The changes are queued and made on the game's thread, 48 a frame with at
most 4 items (each an event). The world follows at the next map change: a scene already loaded keeps what it read when it
loaded.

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

The page (gpu/vk/menu/progress.cpp, in the renderer's library) calls none of this by name: it reaches host/oot_progress.h's
functions through `MkwVkHost`'s `progress` table (gpu/vk/vk_api.h, version 46), which host/rx_backend.c fills. With an
older host the page has no catalog and says it is not ready.

## What a game run has to confirm

On a save at the start of the game:

1. The page opens and lists the flags (the log: `progress: N flags of a slot's save, M named; the story ...`).
2. The Forest Temple's group done (and the groups before it): after a map change, the Forest Temple's Sage is awake, its chests are
   open, the Fairy Bow, the Hookshot and the medallions before it are in the inventory, and the map change's autosave
   waited (the log). Kept and saved, a reload keeps it all, chests included; put back,
   the next map change shows the game as it was.
3. An Enum stepped by hand (a chapter on the Story section) and a Bool toggled are what the next read shows.
4. The Forest Temple undone undoes it after a map change; a group left part done (one chest of it opened by hand) says
   Part done.
5. The stones move the Three Spiritual Stones: Hyrule Castle done says Step02 ("Find the two remaining Spiritual
   Stones"), with Dodongo's Cavern Step2_1, with Jabu-Jabu too Step03; the steps' words are the quest log's.
6. Each split chapter's step is where the game has that part done: the Ocarina of Time at Step05 (the song opens the door
   at the altar), the Ice Cavern at Step05 (Iron Boots, Serenade), the
   Bottom of the Well at GetGlassTruth, Gerudo Fortress at Step03 (the card), the child Spirit Temple at Step07_00.
