# Storage: keeping a mod's data

> **Preview, API 0.x: written and tested without the game, not yet confirmed in it.** How `storage.save` follows the
> game's save slots rests on what the game does with its save files ([what a game run must
> confirm](#what-a-game-run-must-confirm)). While the API is 0.x, a new minor version may change anything here.

A script mod keeps its own data through `longshot.storage`: a key-value store with string keys and structured values,
in three scopes. There are no paths: a mod reaches only its own data, and nothing it stores ever lands in the game's own
save files, which stay as the unmodded game writes them. It needs the `storage` permission ("Can keep its own data on
this PC", low risk). The members are listed in [the reference](reference.md#storage); this page says how they behave.

**Contents:** [The three scopes](#the-three-scopes) · [Values and keys](#values-and-keys) · [Quotas](#quotas) ·
[storage.save and the game's saves](#storagesave-and-the-games-saves) · [Migrating your data](#migrating-your-data) ·
[Testing it](#testing-it) · [On the disk](#on-the-disk) · [For the launcher](#for-the-launcher) ·
[What a game run must confirm](#what-a-game-run-must-confirm)

## The three scopes

| Scope | Lives | For | Quota |
|---|---|---|---|
| `storage.global` | With the mod, for all play on this PC | Caches, records, totals across every save | 16 MB |
| `storage.profile` | With the mod list the game was started with | Settings-like state for one set of mods | 4 MB |
| `storage.save` | With the save slot | Anything that is part of a playthrough | 4 MB a slot |

Each has the same members: `get(key)`, `set(key, value)`, `remove(key)`, `keys()`, `used()`, `schema()` and
`setSchema(n)`; `storage.save` also has `slot()`, the slot its data belongs to.

```js
const { storage } = longshot;

const seen = storage.save.get("seen") ?? {};          // null when the key has none
seen[mapName] = true;
storage.save.set("seen", seen);                       // a copy is kept

storage.global.set("bestTime", Math.min(time, storage.global.get("bestTime") ?? Infinity));
storage.profile.get("showTimer") ?? true;
storage.global.remove("oldCache");
storage.save.keys();                                  // ["seen"], in byte order
```

A **profile** is, until the launcher has profiles, the mod list the launcher started the game with (`HOS_MODS_LIST`,
one per launcher instance); a game started without one shares the profile "default". When profiles come, each is a
list of its own, and the data stays where it is.

Every call answers at once: reads come from memory, and writes go to the disk in the background. `storage.global` and
`storage.profile` are written about a second after their last change, and when the game closes; `storage.save` is
written when the game saves (below).

## Values and keys

A value is JSON's data: `null`, a boolean, a finite number, a string, a list of values, or a plain object of string
keys and values ([the reference's Values](reference.md#values)). What JSON cannot hold as it is, is refused with
`BadArgument` naming where it is, never quietly changed or dropped: `undefined` (also as an object's property: leave
it out, or use `null`), functions, symbols, BigInts, `NaN` and the infinities, strings with a lone surrogate, arrays
with holes, and objects that are not plain (`Map`, `Set`, `Date`, class instances, typed arrays, handles, proxies).
Store a `Map` as `Object.fromEntries(map)` or `[...map]`, a `Date` as `date.getTime()`.

- `get` returns a **fresh copy** each time: changing it changes nothing stored until you `set` it again.
- `set(key, null)` removes the key, as `remove(key)` does; `get` of a key with no value is `null`.
- `-0` comes back as `0`, and an object's keys come back in JavaScript's own order (whole-number keys first).
- A key is 1 to 256 bytes of UTF-8 text. A value is at most 262,144 bytes as JSON text, and at most 64 lists and
  objects deep.

Reading and writing a value costs its size in time, inside your callback's 5 ms: keep values that change every frame
small, and split big data over several keys.

## Quotas

| | Limit | Past it |
|---|---|---|
| `storage.global` | 16,777,216 bytes a mod | `LimitExceeded`, and nothing changes |
| `storage.profile` | 4,194,304 bytes a mod and list | the same |
| `storage.save` | 4,194,304 bytes a mod and slot | the same |
| Keys in one scope | 8,192 | the same |
| One value | 262,144 bytes as JSON | `BadArgument` |

A scope's size is each key's bytes and its value's JSON text, added up; `used()` says it. A change that does not make a
scope bigger is always allowed, so a scope found over its quota (written by a version with a bigger one) can still be
cleaned up.

## storage.save and the game's saves

`storage.save` holds the data of the playthrough that is running. The game's save is the truth, and the mod's data
follows it:

- **Changes are kept in memory** until the game saves. Nothing of `storage.save` is on the disk before that.
- **When the game asks to save**, the data is taken as it is at that frame; **when the game has written its save
  file**, that data is committed to the same slot. A crash between the two leaves the slot's last committed data,
  as the game's own save would be.
- **When the game loads a slot** (the file select), `storage.save` holds that slot's committed data, and `slot()`
  says which.
- **When the game goes back to its save** (reading the slot's save file again, as loading it does), changes since the
  last save are dropped with the game's: a tracker never gets ahead of the save.
- **On the title screen** there is no playthrough: `storage.save` is empty and `slot()` is `null`, and a new game
  starts empty. (The game does not say yet when it is on the title screen: until the `game.state` service lands,
  see [below](#what-a-game-run-must-confirm).)
- **A new game** has no slot until its first save: `slot()` is `null`, and the data is kept until then.
- **A slot deleted** takes its mod data along, and **a slot copied** by the launcher too ([For the
  launcher](#for-the-launcher)). A copy the game makes by reading one slot and saving it as another carries the data
  as a load and a save do.

So data that must survive belongs in `storage.save` only if it should also go back with the game; a count that must
never go back (how many times anything happened on this PC) belongs in `storage.global`.

The game can load a slot at any frame. Read `storage.save` when you need it rather than keeping a copy in a variable:
`get` of a small value is cheap. A mod that keeps one should compare `storage.save.slot()` and `schema()` before
trusting it.

## Migrating your data

Each scope carries a **schema number**, yours: 0 until you set one. When your data changes shape between versions,
give the new shape a new number and migrate data that has an older one:

```js
const SCHEMA = 2;
function migrateSave() {
  const from = storage.save.schema();
  if (from === SCHEMA) return;
  if (from === 1) {                               // 0.1.0 kept a list of names; 0.2.0 keeps { name: frame }
    const done = storage.save.get("done") ?? [];
    storage.save.set("firstDone", Object.fromEntries(done.map((n) => [n, 0])));
    storage.save.remove("done");
  }
  storage.save.setSchema(SCHEMA);
}
```

`storage.global` and `storage.profile` can be migrated once, when the entry module runs. `storage.save` is a different
slot's data after every load, so check it where you use it (the [save-tally example](../../modapi/examples/save-tally)
does it at every `update`; `schema()` is cheap).

Data written by a **newer version of your mod** than the one running (a player went back a version) is never handed to
the older one: every call on that scope throws `NewerData`, naming both versions, and the file is kept exactly as it is,
for the newer version to find again. The same holds for data from a newer Longshot. Catch it if your mod can work
without that scope.

## Testing it

The fake game keeps storage the way the game does, and a test drives the game's save moments:

| Call | What it does |
|---|---|
| `game.saveGame(slot)` | The game saves into the slot (default: the playthrough's own, else 0): `storage.save` is committed to it |
| `game.loadSlot(slot)` | The game loads the slot: `storage.save` holds its committed data |
| `game.reload()` | The game goes back to its last save: changes since are dropped |
| `game.copySlot(from, to)`, `game.deleteSlot(slot)` | As the launcher or the file select does it |
| `game.toTitle()` | The title screen: no playthrough |
| `game.storedData(scope, slot)` | What is stored, as plain values: `"global"`, `"profile"`, `"save"` (the playthrough's), or `"save"` and a slot (that slot's committed data) |
| `game.seedStorage(scope, data, { schema, modVersion, slot })` | Data as an earlier (or later) version of the mod left it |
| `new FakeGame({ modDir: game.modDir, manifest: game.manifest, storage: game.storageSnapshot() })` | A restart: the same disk, a new run |

[save-tally's tests](../../modapi/examples/save-tally/test/tally.test.js) use each of them.

## On the disk

Under the user folder, beside the game's `save` folder and never inside it:

```
<user folder>/modstore/
  global/<owner>~<name>.json                         storage.global
  profile/<list>/<owner>~<name>.json                 storage.profile; <list> is "default" or "list-<16 hex digits>"
  save/<user id>/slot_NN/<owner>~<name>.json         storage.save of save slot NN
```

The user folder is the one the game keeps its saves in (`~/.local/share/longshot` on Linux, `%APPDATA%\Longshot`
with the launcher on Windows: [where Longshot keeps saves](../saves.md#where-longshot-keeps-them)). Each file is
one mod's scope, as JSON:

```json
{"format":1,"mod":"local/save-tally","modVersion":"0.2.0","scope":"save","slot":0,"schema":2,"data":{
"firstDone":{"example.first-goal":1}
}}
```

`format` is Longshot's (1); `modVersion` the version of the mod that wrote it; `schema` the mod's own number; `data`
the keys, in byte order, one a line. A profile's file also names its list (`"profile"`). A file is written whole or
not at all (written beside itself as `.hosnew`, flushed, then moved over the old one). One that cannot be read as such
a file is kept aside as `<file>.bad` and the scope starts empty, with a warning in the game's log.

The `<list>` of a profile is `list-` and the FNV-1a 64-bit hash, in hex, of the path `HOS_MODS_LIST` named (with `/`
for `\`), and the file says the path.

## For the launcher

The launcher copies, imports, exports and backs up the game's slots ([moving your saves](../saves.md)); the mods' data
of a slot is `modstore/save/<user id>/slot_NN/` beside them, and should go the same way:

- **Copying slot A to slot B**: replace `slot_BB/` with a copy of `slot_AA/` (or remove `slot_BB/` when A has none).
- **Deleting a slot**: remove its `slot_NN/`.
- **Importing saves from an emulator or Hookshot** replaces the slots: remove `modstore/save/<user id>/` of each slot
  replaced, since that data belonged to the playthrough that was there. Emulators run no script mods, so an export
  takes nothing of `modstore`.
- **Backups** of the save folder should take `modstore/save/<user id>/` with them, and an undo put both back.
- **Copying a save between instances** takes `modstore/save/<user id>/`; `global` and `profile` stay with the PC and
  the list.

The game keeps the slots and their mod data together itself (its deletions, loads and saves are seen at its file
calls), so the launcher only has to when it moves files with the game closed.

## What a game run must confirm

Written and tested without the game. These rest on the game's own save code and need a run in the game:

- **Which file calls are a load and a save.** The game's slot moments are seen where it reads and writes
  `slot_NN/progress.sav`: an open for reading is a load, a write that ends (or a rename onto it) a save, a slot folder
  or `progress.sav` made anew while another slot is loaded a new game, and a deletion a deletion. If the file select
  reads every slot's `progress.sav` to show it (rather than `caption.sav`), or the game loads a slot it read earlier
  without reading it again, `slot()` would name the wrong slot.
- **Going back after a game over.** The data goes back exactly when the game reads its save file again. If the game
  restores from a copy in memory instead, the mod's data would not go back with it.
- **Copies in the game.** If the game copies a slot by making the other slot's files anew while one is loaded, the
  copy is taken for a new game there and starts empty.
- **The save request.** The data is taken at the save request site (the one Transition autosave uses), at the next
  frame; requests the game makes elsewhere fall back to the data as it is when the save is written.
- **The title screen.** It is seen through the `game.state` service, which does not exist yet: until it does, a new
  game started after playing another slot, without a restart and in a slot the game does not make anew, begins with
  that slot's data.
