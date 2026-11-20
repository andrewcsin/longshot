# Content: how the game defines items, actors, maps and texts, and the content stage built on it

How this game defines the things a mod wants to add (items, actors, models, placements in maps, texts), what of it
Longshot can write on the player's PC, and what the content stage built on that does. For contributors; mod authors want
[Content](../../modding/content.md). This is the research behind the Modding API plan's M5 piece 6 (the spec's 6.2,
"mod-owned ids", and the content stage the spec calls a prepare stage), done as [items.md](items.md) and
[actors.md](actors.md) were: read on a PC that has the dump, from the player's RomFS (a base's `game/romfs`) with the
repo's own readers (`host/byml.c`, `restbl.c`'s SARC walk, `nx2/text_assets.py`'s MSBT reader, the zs dictionaries of
`Pack/ZsDic.pack.zs`), and small read-only scripts. **Nothing here has been run in the game**: what is read is said, and
what a run has to confirm is listed [at the end](#what-a-game-run-has-to-confirm). Nothing of the game is in this page or
in the repository beyond names, paths and field names.

The code: `host/mod_content.c` (declarations, mod-owned names, the files made of them), `host/mod_content_pack.c` (a new
actor's pack), `host/mod_text.c` (message files and the texts patches), `host/mod_patch.c` (the rows and placements
patches), `host/modapi/content.c` (the content module's run and its cache), `host/romfs_merge.c` (the new packs served),
`host/mods.c` (the stage at the start). The fake game's twin: `modapi/packages/mod-tools/lib/fake-content.js`.

## The answer, short

| Question | Answer | Confidence |
|---|---|---|
| Where is an actor defined? | `Pack/Actor/<Name>.pack.zs`: a SARC (zstd, the `pack.zsdic` dictionary) of BYML parameter files, AI graphs (`.ainb`) and the like. Its entry point is `Actor/<Name>.engine__actor__ActorParam.bgyml`, whose `Components` dictionary names the actor's component files by reference (`"PouchContentRef": "?Component/PouchContentParam/X.game__component__PouchContentParam.bgyml"`) and whose `$parent` names the ActorParam it inherits from as `Work/Actor/<Parent>.engine__actor__ActorParam.gyml`. A pack carries every file of its actor's inheritance chain (the red rupee's pack holds the green one's ActorParam, its parent) | High (read in many packs) |
| Is there an actor registry? | **Yes, three tables**: `RSDB/ActorInfo.Product.<n>.rstbl.byml.zs` (one row per actor: model project and file names, heap sizes, radii, the model's colour animation), `RSDB/GameActorInfo.Product.<n>.rstbl.byml.zs` (life, physics layer, the model variation), and, for items, `RSDB/PouchActorInfo.Product.<n>.rstbl.byml.zs`. Each is a BYML array of dictionaries keyed by `__RowId` (the actor's name), **sorted by that key** in byte order. ActorInfo has a row for all but a handful of packs (13 packs, all `..._Base` parents, have none; 3 rows have no pack) | High for the shape and order; medium for "an actor without an ActorInfo row is not created" (not run) |
| Tags? | `RSDB/Tag.Product.<n>.rstbl.byml.zs`: not rows but a bit table (`PathList` of actor paths in three parts, `TagList`, `BitTable` and a `RankTable` for fast counts). A new actor gets **no** tags (it is not in the path list) | High for the shape; whether a missing actor has "no tags" or fails is **not known** |
| How is an item defined? | An item is an actor (its pack) plus its `PouchActorInfo` row (`PouchCategory`, `PouchTabCategory`, `PouchGetType`, `BundleActor`, `BundleActorNum`, `MaxNumGameData`, `SellingPrice`...) and its pouch component (`Component/PouchContentParam/...`, the same fields). The pouch's add (`f_8112d570`, [items.md](items.md)) takes the actor's name | High for the files; medium for which of the two (the row or the component) the game reads for a given field |
| Rupees? | Each colour is an actor (`Obj_Rupee_Green`, `_Blue`, `_Red`, `_Purple`, `_Gold`); green, blue, red and purple share one model and differ only in a frame of its colour animation (`ModelVariationFmabFrame` in ActorInfo, `ModelVariationAnims/0/Frame` in the ModelInfo component and GameActorInfo). A rupee worth more than one is a **bundle** of green ones: its pouch component and row say `BundleActor` (the green rupee) and `BundleActorNum` (how many) | High for the files; that a bundle of 7 is worth 7 is inferred, not run |
| Item counts in GameData? | `GameData/GameDataList.Product.<n>.byml.zs`: flags by hash in typed lists (`Bool`, `Int`, `Bool64bitKey`...). Rupees are `PlayerStatus.CurrentRupee` ([items.md](items.md)); pouch items are not flags of their own (the pouch keeps names). A new item needs **no** new flag as long as it is a pouch item; one the game would remember by an `IsGet.<actor>` flag (songs) would need a new flag in the game's list, not built (below) | Medium |
| How is an item's name looked up? | `Mals/<language>.Product.<n>.sarc.zs`, one archive per language (16), a SARC of MSBT files. Items are in `ActorMsg/PouchContent.msbt` under labels `<Actor>_Name`, `<Actor>_Caption`, `<Actor>_GetCaption`, `<Actor>_GetMessage` (and `ShopCaption`, `SecondGetCaption`...). Enemies in `ActorMsg/Enemy.msbt`, characters in `ActorMsg/Npc.msbt` | High for the labels' pattern; that the game builds the label from the actor's name is inferred |
| The message format | Every message file of the 16 languages is the same kind: little-endian, UTF-8 (encoding 0), version 3, two sections (`LBL1`, `TXT2`), labels in hash slots (`h = h * 0x492 + byte`, slot `h % slots`; checked on all 703 labels of one file). Host-written files read back byte-identical (`tests/test_mod_content.py` on made-up files; checked on the player's file on this PC) | High |
| How is a map defined? | `Banc/<Map>/<Map>_<Child or Adult>_<Dynamic or Static>.bcett.byml.zs` (zstd, `bcett.byml.zsdic`): a dictionary whose `Actors` is an array of placements; the static file also has `Rails`, `AiGroups` and others. The map's other data (terrain, baked collision under `Phive`, navigation, lighting, `Banc/GameBancParam/<Map>_<Age>.game__banc__GameBancParam.bgyml`) is elsewhere | High |
| A placement | A dictionary: `Gyaml` (the actor's name), `Hash` (uint64: the placement's id), `Phive/Placement/ID` (uint64, the same value), `SRTHash` (uint32), `Translate` (three floats), `Rotate` (three floats, radians), `Scale`, `Dynamic` (the placement's own parameters, as `Drop__DropActor: "Obj_Rupee_Green"` on a pot), `Links`, `Presence`, `Bakeable`, `Name`... The actors are **not** sorted by hash | High for the fields; **`SRTHash`'s rule is not known** (not a CRC-32 of the floats in any order tried); low for what the game does with it |
| The ids `items.checked` reports | The placement's `Hash`: a check is a `Bool64bitKey` flag of that key ([items.md](items.md#checks-the-bool64bitkey-flags)) | High (the boss heart containers read it so, in the game) |
| Models and textures | `Model/<Project>.<Fmdb>.bfres.zs` (the model project and file names an actor's ModelInfo component and ActorInfo row give); textures are separate files, `Tex/<Name>.bntx.zs`, named by the model's materials. Item icons are `UI/Tex/Icon/<Actor>.bntx.zs` and `UI/Tex/IconSh/<Actor>_Sh.bntx.zs` | High for the paths; that a model's textures are found by name in `Tex/` is inferred |
| The pause menu's items | `UI/Pouch/PouchTable/PouchTable.game__ui__PouchTable.bgyml`: a fixed grid, each button (`BtnName`, a layout pane) holding the actors it can show. A new item has **no** button: it is not shown in the menu | High |
| Name rules | Actor names are `[A-Za-z0-9_]`, at most 63 bytes (the longest are 63: a 64-byte buffer is the likely reason); the first part, up to `_`, is a category (`Obj`, `Enemy`, `Npc`, `Item`, `Land`...). No game name (actors, packs, models: 11,002) has a part `M` + 8 hex digits after its first, which mod-owned names use | High for the data; medium for the buffer |
| New maps | **Not feasible**: a map needs its terrain, baked collision, navigation and lighting, made by tools nobody has (spec 6.5). Placements in the game's maps are | — |

## What the content stage makes of it

A mod's content module declares; the host makes, on the player's PC, the game's own kinds of files of the player's own
copies. Nothing of the game ships: a new actor is the player's copy of an existing pack with the mod's changes added.

| Declared | Made |
|---|---|
| `content.actor({ id, from, params, rows, model })` | **A new pack** `Pack/Actor/<name>.pack.zs`: the copied actor's pack as the layers serve it (another mod's member files and patches in), with a new `Actor/<name>.engine__actor__ActorParam.bgyml` whose `$parent` is the copied actor's and whose `Components` name each changed component, each the copied actor's file of that reference (found through the `$parent` chain), with the changes, under the new name (`Component/PouchContentParam/<name>.game__component__PouchContentParam.bgyml`). This is the game's own pattern (the red rupee's pack is the green one's with an ActorParam whose parent is green's). **Rows**: a copy of the copied actor's row in ActorInfo and GameActorInfo under the new key, at its sorted place, the row's `ActorName` renamed when it named the copied actor, the declared paths set |
| `content.item({ ..., name, description, getMessage, pouch })` | An actor as above, a copy of its `PouchActorInfo` row, and its texts in every language's `ActorMsg/PouchContent.msbt`: `<name>_Name`, `_Caption` and `_GetCaption` (the description), `_GetMessage` |
| `content.model({ id, file, textures })` | The mod's own `.bfres.zs` served at `Model/<word>_<id>.<word>_<id>.bfres.zs`, and its textures at `Tex/<file name>` (each named `<word>_...`, so it is no game texture). An actor's `model` sets its ModelInfo component's and ActorInfo row's project and file names |
| `content.place({ id, map, actor, position, rotation, scale, params, age, layer })` | A placement added to `Banc/<map>/<map>_<Child, Adult or both>_<Dynamic or Static>.bcett.byml.zs`: `Hash` and `Phive/Placement/ID` the mod-owned id, `Translate`, `Rotate` (degrees made radians), `Scale`, `Dynamic` the params, an `SRTHash` (see below) |
| `content.text({ file, label, text })` | The label set in that message file of every language's archive |

**Typed patches** (`host/mod_patch.h`, `docs/modding/files.md`) were the missing types: rows of a table by key
(`"rows"`), placements by hash (`"placements"`), texts by label (`"texts"`, with `host/mod_text.c` the bounded MSBT reader
and writer the repo did not have). They are files a mod may ship too; the content stage writes its own and serves them as
the mod's, so conflicts are named as every typed patch's are ("Both A and B set ActorInfo's Obj_X/CalcRadius").

**Mod-owned names** (`host/mod_content.h`): a mod's word is `M` and the FNV-1a 32 of its id; a new actor is
`<category>_<word>_<id>` (the category is the copied actor's, so code that tells actors by it treats the copy as its
kind); a placement's id is the FNV-1a 64 of its mod, map file and id. The same at every start and on every PC, so a check
of a mod's placement is the same check in every session, and a save that took it keeps it.

**SRTHash.** The game's rule was not found. The stage writes an FNV-1a 32 of the placement's floats: a run has to say
whether the game checks it (a placement it rejects, or recomputes).

**The cache.** `modcache/content/plans/<key>.json`: the declarations, by the content of the mod's script files and
mod.json; a start with the same files runs no script. `modcache/content/<key>/`: the outputs (by the plan, the text
archives' and tables' names, and the mod's model and texture files' sizes and last writes); a start with the same writes
nothing. The new packs are made in `modcache/files/` by the content of the pack they copy, the spec and its changes
(`host/romfs_merge.c`), so the next start with the same files reads none of them. The resource size table follows by
itself: a new pack is a file the layers serve, so `fit_sizes` estimates it and its new members (`restbl_pack_raise` with no
game copy). `modcache/content/` folders of plans and outputs no mod uses any more are not trimmed yet (they are small).

**The runtime** knows each loading mod's names: `items.grant` and `items.held` take `owner/name:id` (or `:id`, the mod's
own), and `actors.list({ type })` too.

## Contexts and permissions

The content module runs in context `content` (`modapi/schema/api.toml`): its own QuickJS runtime
(`modrt_create_content`), made once while the game starts (`hos_mods_init`, before the game's first file is opened) and
destroyed when its module returns. It imports only `longshot`, `longshot/log`, `longshot/content` and the mod's own files
(`host/modapi/runtime.c` `content_module`). A mod's entry imports `longshot/content` too, for its `read`
([below](#reading-the-merged-data)); the declarations' context is `content`, so they are `ContextError` there. A mod with `"content"` needs
`"runtime": "js"`, the permission `content.add` (medium: "Can add new items, characters and places to your game"), and
`"multiplayer"` other than `"local"` (what it adds is part of the world). A mod with a content module and no `entry`
loads with its content only (no script starts).

## Reading the merged data

`longshot/content`'s `read` (`content.read`, spec 9.3; `modapi/schema/content.read.toml`) gives a mod's entry facts from
the game's data after every mod's changes: `row(table, key)`, `text(file, label, { language })`, `actorName(actor, {
language })`. The code: `host/mod_read.c` (the formats: a table's rows indexed by key and made JSON from the bytes as they
are, a message text made plain), `host/modapi/content_read.c` (the calls, the reader thread and the cache). The fake
game's twin: `FakeContentData` in `modapi/packages/mod-tools/lib/fake-content.js`.

| What | How | Confidence |
|---|---|---|
| The file read | The one the RomFS layers serve for its path (`hos_romfs_resolve`: a mod's whole file, a merged or patched copy in `modcache/files/`, a content stage's rows), else the game's own under `hos_romfs_dir`; a table's file is `RSDB/<table>.Product.<n>.rstbl.byml.zs` and a language's `Mals/<code>.Product.<n>.sarc.zs`, the names listed once from the game's RomFS (the last by name where several) | High for the layers (the game's own reads go the same way); a table a mod adds that the game lacks is not listed |
| A table | A BYML array of dictionaries, each keyed by `__RowId` (the shape the content stage's rows patches write, read on this PC in `ActorInfo`, `GameActorInfo`, `PouchActorInfo`); indexed by key at its first read (some 8,000 rows in `ActorInfo`, a few ms), the row found made JSON straight from the bytes | High |
| A text | The message file found in the SARC archive, read with `host/mod_text.c` (kept read, 32 files an archive), its label looked up; the text's control tags left out: in the game's UTF-8 files a tag is `0x0E`, u16 group, u16 type, u16 size and its parameters, `0x0F`, u16 group, u16 type its end (read on this PC: `ActorMsg/Enemy.msbt`'s names start with one, group `0xC9`, type `0x0D`, no parameters) | High for the format; what each tag means is not read |
| An actor's name | `<actor>_Name` in `ActorMsg/PouchContent.msbt`, then `Enemy.msbt`, then `Npc.msbt` (the labels' pattern above: `Enemy_Octorok_Name` is "Octorok" in `USen`) | High for the labels; that the game names every actor so is not claimed (most objects have no label) |
| The language | `hos_game_language()` (`host/nn_applet.c`: what `GetDesiredLanguage` gives the game, from `HOS_LANGUAGE` or `language.txt`) mapped to its archive (`en-US` USen, `en-GB` EUen, `fr` EUfr, `fr-CA` USfr, `es` EUes, `es-419` USes, `pt-BR` USpt, `de` EUde, `it` EUit, `nl` EUnl, `pl` EUpl, `ru` EUru, `ja` JPja, `ko` KRko, `zh-Hans` CNzh, `zh-Hant` TWzh) | Medium: which archive the game itself opens for each language was not traced in its code; the codes are the archives' names |

**Threads.** A call runs on the main thread at the acquire phase, as every API call: it checks its arguments (a table is
letters and digits; a message file a path of letters, digits, `_ - .` and `/` with no empty, `.` or `..` part, so nothing
escapes the archive; a key or label 1 to 255 bytes), lists the tables and archives the first time (two folders' names),
resolves a mod's own name (`:id`, `owner/name:id`), queues the request (1,024 at most, every mod's) and returns its Promise.
The reader thread (made at the first call) reads, decompresses (`hos_zs_read`) and indexes the file the first time it is
asked for and settles the Promise (`lsapi_host_settle`), which the script sees at the next frame's settling. No table is
parsed inside a mod's callback, where its CPU budget would count it. With no call, there is no thread, no listing and no
read (gate 5).

**The cache.** Every file read is kept for the session, 64 MiB at most together (the least recently used let go past it,
read again when asked); a file that cannot be read is said once in the log (`mods: content.read: <file>: why`) and its
reads are `null` for the session. Each first read is logged with its size and time (`mods: content.read: RSDB/ActorInfo...
read (1889 KiB, its rows indexed, 4.2 ms)`). It goes with the process.

## What a game run has to confirm

One run of the example `modapi/examples/seven-rupee` (content.add and items.grant granted), a child save in Kokiri
Forest, with the log open:

1. The log's `mods: local/seven-rupee: content: 1 items, 1 actors, 0 models, 1 placements, 0 texts (its module run, made
   now)` and `mods: content: 2 new actors' packs of 2 served`; a second start says `the plan kept` and `made before`, and
   reads no pack whole (`mods: merged files: ... as made before`).
2. The game starts at all with the new rows in `ActorInfo`, `GameActorInfo` and `PouchActorInfo` (a sorted table the game
   binary-searches is the reason they are put in at their sorted places) and the new labels in the text archives.
3. The grant: `items.granted` fires for `Obj_M37444242_Rupee7` and the wallet goes up by **7** (a rupee given through the
   pouch's add: whether the add takes a rupee actor at all, and reads `BundleActorNum` from the row or the component, is
   not known).
4. The pot: in Kokiri Forest (child, near the other pots) there is a pot where the example places it; breaking it drops a
   purple-coloured rupee (the colour frame) worth 7 when taken, with the pickup's text "You got a seven rupee!".
   `items.checked`, if the pot is a check, names `KokiriForest/<the placement id>` (0x…, the example's `place()` result).
5. What the game does with a placement whose `SRTHash` is not its own rule, and with an actor that has no `Tag` row: the
   pot is there and breaks (no rejection), or not.
6. A new actor's name in the pouch: the item is kept across a save and a load (the pouch stores the name: 20 bytes here).
7. Its name read back: the log's `its name in this game: Seven Rupee` (`read.actorName(":Rupee7")` over the merged
   `PouchContent.msbt`), and `mods: content.read: Mals/USen.Product.110.sarc.zs read (...)` once; with the Game language
   row on French, the French name.
8. With the mod switched off: the pot is gone, the rupee is not given; a save made with the rupee still loads (an unknown
   pouch name: what the game does with it is the question the spec's profiles answer).

## Not covered, and next

- **New maps**: not feasible (above). New *scenes* of an existing map's data are not looked at either.
- **Shops and chests giving a mod item**: a chest's item is a placement's `Dynamic` parameter of the chest's actor (`TBox_*`
  actors exist per item); a mod can set it with a placement patch (`set` of an existing chest's `Dynamic`), but which key
  names the item was not read.
- **A menu slot** for a new item (`PouchTable`): the grid is a layout's panes; adding one needs a layout change.
- **Tags** for a new actor (`Tag.Product`'s bit table, with its rank table) are not written.
- **Behaviour**: a new actor behaves as the one it copies; new behaviour is actor services and hooks (spec 6, 10).
- **`actors.spawn`**: the runtime knows the names, but spawning is `actors.write`, not built ([actors.md](actors.md)).
- **New flags in the game's own list** (the pouch's `IsGet.<actor>` for a new item, a new chest's opened flag): not
  built. `GameData/GameDataList.Product.<n>.byml.zs` holds the flags in typed lists (`Bool`, `Int`, `Bool64bitKey`...),
  each with a `SaveFileIndex` (0 is `slot_NN/progress.sav`, -1 not saved), and a `MetaData` of each save file's offset
  and size (`SaveDataOffsetPos`, `SaveDataSize`, `AllDataSaveOffset`, `AllDataSaveSize`): a flag added to a saved list
  changes the save's layout, which those sizes describe, so a typed patch's `add` alone would leave them wrong. The lists
  are not sorted by hash. How the game lays a save out from the list (and whether it recomputes the sizes) was not read;
  a flag with `SaveFileIndex` -1 (not saved) may be the safe first step. A mod's own flags that only its script reads are
  `storage.save.flags` ([storage.md](../../modding/storage.md#save-flags)), kept beside the save, never in it.
