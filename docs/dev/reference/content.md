# Content

How `longshot/content` works inside the game: the content stage that runs a mod's content module once at the start,
the files made of its declarations, the RomFS layers that serve them, and `content.read`, the game's data as the mods
left it. What a mod sees is [Content](../../../assets/modding/docs/content.md) in the modding docs; models, skins and
animations are [Assets](assets.md).

| What | Where |
|---|---|
| The stage's declarations, the names they gave, `content.read` | `game/crates/api/src/services/content.rs`; the stage run by `api::loader` |
| The plan: declarations checked, mod-owned names, the outputs | `game/crates/content/src/plan/` |
| Typed patches (rows, texts, placements, flags) applied to the game's files | `game/crates/content/src/patch/` |
| The RomFS layers | `game/crates/content/src/layers.rs` |
| The reader of `content.read` | `game/crates/content/src/read.rs`, `game/crates/longshot-game/src/reader.rs` |
| The checks | `cargo test -p content`, `cargo test -p api`; `tests/mod_vectors/content.json` holds the game side and the fake game (`mod-tools/lib/fake-content.js`) to the same outputs |

## The stage

A mod's content module runs once while the game starts, before the game opens its first file: the loader drives it at
`game_init` (`content_begin`, the module run in the `content` context, `content_end`, or `content_abort` when it fails).
Its calls declare what the mod adds into a `content::plan::Content`; the loader makes the outputs from it, and a later
start with the same files takes the plan from the cache instead of running the module. Every mod's declarations are
given to the runtime's services at the first acquire phase and kept for the session, so `items.grant("owner/name:id")`,
`actors.list` and the others resolve a mod's own names, and the declarations are features (`has()`) from then on.

**Mod-owned names.** A mod's word is `M` and 8 lower-case hex digits, the FNV-1a 32 of its id (`owner/name`), the same
at every start and on every PC. A new actor's or item's game name is `<category>_<word>_<id>`, the category being the
first part of the actor it copies (`Obj`, `Enemy`, `Npc`, `Item`..., `Mod` when it has none), at most 63 bytes. A
model's name is `<word>_<id>`; a message file's `<folder>/<word>_<name>.msbt`; a flag's `<word>.<id>`; a placement's id
the FNV-1a 64 of `longshot content place`, the mod's id, the map's file and the id, each followed by a NUL. A
placement's SRTHash is not known: the FNV-1a 32 of its scale, rotation and position stands in.

**The outputs**, in the stage's folder (`modcache/content/<key>/`): typed patches (`patches/rows-<table>.json`,
`texts-<code>-<n>.json`, `place-<n>.json`, `change-<n>.json`, `flags.json`, `patch-<n>.json`, `pouch.json`), each new or
changed actor's pack spec (`packs/`), behaviour-tree changes (`trees/`), the mod's files copied or made on the player's
PC by a recipe (`skins/`, `romfs/`: `bntx:`, `bwav:`, `zs:`), and `plan.json` last.

**The layers.** Layer 0 is the game's own RomFS; each mod that is on is a layer above it, in the list's order, and a
path several layers have is served the last layer's copy whole. A file made in `modcache/` (a merged archive, the
resource size table fitted to the served files) is served in the copies' place. The table is published whole: a game
open takes it with one short read lock, so it never waits for a rebuild and never sees half of one.

## New flags in the game's list

A content module's `flag` adds an entry to the game's flag list for the session. A **saved** flag (`saved: true`) is a
`bool64` flag only: a `Bool64bitKey` entry whose key is the id of the mod's placement of its id. The list is sorted by
key and the save writes the keys set of that list, 8 bytes each, in the room the save keeps for every entry, so the
stage puts the new entry in at its sorted place (`apply_flag64` in `patch/apply.rs`) and no offset of the save moves. A
key of 0 is refused (the game takes it for no flag). A saved flag of another kind is refused, since it would move the
save's offsets. Declaring a saved flag needs `save.flags`. A name whose hash the list already has is not added, and the
log says so.

`has("content.flag.saved")` stays false until a game run has shown the cases below.

## Reading the merged data

`content.read` answers from the game's data as the RomFS serves it, every mod's layer included. A call checks its names
and queues the read (at most 64 wait, all mods together); a reader thread reads through `longshot-game`'s
`ContentReader` and settles the Promise at a later frame.

- **Rows**: `RSDB/<table>.Product.<n>.rstbl.byml.zs`, the highest `<n>` the RomFS has. The rows are indexed once by
  their `__RowId`, sorted in byte order, so a lookup is a binary search.
- **Texts**: `Mals/<code>.Product.<n>.sarc.zs`, the archive of the language asked, else the game's own. An actor's name
  is the label `<actor>_Name` in the pouch's, the enemies' or the people's message file; a map's name is its label in
  `LocationMsg/Location.msbt` with `_MQ`, `_Alternative`, `_Child`, `_Adult` taken off, else the label of its `Banc/`
  folder.
- **Components**: the actor's pack (`Pack/Actor/<actor>.pack.zs`), the component resolved and made a document.
- **Placements**: the map's `Dynamic` and `Static` files. A map's answer is made in parts and settles in parts; the
  reader waits while more than 8 MiB wait to be handed to the mods, and stops a read whose Promise was let go.

The bytes may come from a mod, so nothing in them is trusted: every offset is checked, containers nest to a fixed depth
and a value's JSON is capped. A file read once (a table, a language's texts) is kept for the session.

## What a game run has to confirm

Built from reading the game's files; the feature tests are its only runs in the game. A first run should confirm:

- A new item and a new actor copied from the game's appear and behave as the copied one; a changed game actor takes its
  changes.
- An item of a mod in a pause menu slot shows its icon.
- A placement of a mod's appears in its map, and a changed placement takes its change.
- New texts show, with the named control tags (`color`, `icon`, `page`) drawn as the game draws its own.
- A replaced music stream plays, and loops where it is set to.
- A saved flag is kept through a save and a load, an older save loads with it unset, and a save made with it loads
  with the mod off.
