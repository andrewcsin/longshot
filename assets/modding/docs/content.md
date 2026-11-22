# Content: adding items, actors, models, placements, texts and flags

A mod can **add** to the game, not only change it: a new item, a new enemy or character, a model of its own, an actor
placed in one of the game's maps, new texts, flags of the game's own list. The game reads its definition tables while it loads, before a script's first
frame, so what a mod adds is declared in a **content module** that runs once at the start (as Factorio's data stage
does), and Longshot makes the game's own kinds of files of it on your PC. The reference is
[longshot/content](reference.md#longshotcontent); how the game defines these things, and what is confirmed, is
[docs/dev/reference/content.md](../../../docs/dev/reference/content.md). The example is
[seven-rupee](../examples/seven-rupee).

> **Preview.** Built from reading the game's files; the feature tests ([game tests](../../../docs/dev/game-tests.md)) are its only runs in the game, and the list below says what they have not yet confirmed. [docs/dev/reference/content.md](../../../docs/dev/reference/content.md#what-a-game-run-has-to-confirm)
> lists what a first run will confirm.

## In short

A new rupee worth seven, and a pot of the mod's own that drops it, declared by the mod's content module
(`src/content.ts`, named by `mod.json`'s `"content"`), which runs once while the game starts:

```ts
import { actor, item, place } from "longshot/content";

const rupee = item({                        // a copy of the blue rupee, worth seven green ones
  id: "Rupee7",
  from: "Obj_Rupee_Blue",
  name: { en: "Seven Rupee" },
  pouch: { BundleActorNum: 7 },
});
const pot = actor({ id: "LuckyPot", from: "Obj_Pot_A_01" });
place({ id: "LuckyPot1", map: "KokiriForest", age: "child", actor: pot, position: [-77, 117, -4],
  params: { Drop__DropActor: rupee } });   // each declaration returns its game name, for the next
```

Then the mod's script gives it like any item: `items.grant(":Rupee7")`. The whole mod, with its colour and its tests,
is [seven-rupee](../examples/seven-rupee).

## The content module

```json
{
  "id": "local/seven-rupee",
  "runtime": "js",
  "content": "src/content.ts",
  "entry": "src/main.ts",
  "permissions": ["content.add", "items.grant"],
  "multiplayer": "all"
}
```

`"content"` names a module of the mod, TypeScript or JavaScript: the game compiles `src/content.ts` as it loads it, as
it does the entry ([How TypeScript runs](scripting.md#how-typescript-runs)). It runs **once**, while the game starts, before the game reads its first
file, and never again in that session:

- It has **no game**: no frames, no events, no state. It imports only `longshot` (the version, `has()`, the errors),
  `longshot/log`, `longshot/content`, `longshot/settings` (its `get` only: the mod's own values, read only),
  `longshot/files` and the mod's own files, its JSON files too ([a mod's own files](data-files.md): a table of items
  imported `with { type: "json" }`, or read at the call with `files.textSync`). The entry imports `longshot/content`
  too, for [`read`](#reading-the-games-data), but declares nothing: a declaration there is `ContextError`.
- What it declares is kept by the mod's files and the values of its settings marked `restart`: change one of those
  (in the Mods tab, the launcher, or the mod's own `settings.set`) and the content module runs again at the next start,
  with the new values. A setting without `restart` is read as it is at the start, and a later change of it is not seen
  until the files or a restart setting change. A setting of scope `save` reads its default there (no save is loaded).
- It needs the permission **`content.add`** (the player is asked: "Can add new items, characters and places to your
  game"). Without the grant it does not run, and nothing is added.
- A mod with content cannot be `"multiplayer": "local"`: what it adds is part of the world everyone plays in.
- `"entry"` is optional with a content module: a mod that only adds things needs no script.
- A throw in the content module (a declaration refused, your own bug) adds **nothing** of the mod's content; the log says
  why. The rest of the mod still loads.

What it declares is **data**: the same declarations make the same files on every PC. Longshot keeps them by the content
of your script files (and by the path, size and time of writing of the mod's other files, the data it may read), so an
unchanged mod runs no content script at the next start and makes nothing again. A change of
a script file runs the content module again while the game runs ([hot reload](dev.md#files-content-and-patches)), and
the files it changes are served from their next load.

## Names: ids and game names

Each thing you declare has an **id** of yours (a letter, then letters and digits, at most 24) and gets a **game name**
made of it, which is what the game sees:

| You declare | Its game name |
|---|---|
| `item({ id: "Rupee7", from: "Obj_Rupee_Blue" })` | `Obj_M37444242_Rupee7` |
| `actor({ id: "LuckyPot", from: "Obj_Pot_A_01" })` | `Obj_M37444242_LuckyPot` |
| `model({ id: "Lantern", ... })` | `M37444242_Lantern` |
| `place({ id: "LuckyPot1", ... })` | `0x` and 16 hex digits: the placement's id |
| `flag({ id: "ChestOpened", kind: "bool" })` | `M37444242.ChestOpened` |

`M37444242` is your mod's **word**: `M` and the FNV-1a 32 of its id (`local/seven-rupee` here). The first part of an
actor's name is the one of the actor it copies (`Obj`, `Enemy`, `Npc`...), as the game names its own. A game name is at
most 63 bytes: a long category leaves less room for your id. No game file and no other mod has your names, and they are
the same at every start, on every PC: a save keeps them, and a placement's check is the same check every session.

Each declaration returns its game name, to use in the next: an item placed by a pot's `Drop__DropActor`, a model given to
an actor. The runtime takes your ids too: `items.grant(":Rupee7")` (`:` and an id: your own mod's), or
`items.grant("local/seven-rupee:Rupee7")` from another mod; `items.held` and `actors.list({ type })` the same. A flag is
named by its game name only (`game.flags` and `flagChanged` do not take `:id` yet).

## Actors

```ts
import { actor } from "longshot/content";

const red = actor({
  id: "RedOctorok",
  from: "Enemy_Octorok",
  components: { Life: { "LifeParameters/MaxLife": 12 } },   // a component's values (below: Components)
  rows: { GameActorInfo: { ModelVariationFmabFrame: 2 } },   // its row in one of the game's actor tables
});
```

A new actor is a **copy** of an existing one (`from`): its pack (`Pack/Actor/<from>.pack.zs`), as your PC's game has it
(and as the mods above yours in the list changed it), under the new name. It behaves as the actor it copies; what you
change is its parameters, its table rows and its model:

- **`components`** (and `params`, the same with `Ref` always added): changes of its component files, [below](#components).
- **`rows`**: changes of its rows in `ActorInfo` and `GameActorInfo` (and `PouchActorInfo`, for an item): paths in the
  row and their values. Its rows are copies of the copied actor's, set where the row has the path, added where not.
- **`model`**: a model of yours (below), in place of the copied one.
- **`skin`**: images of yours in place of textures of the copied model, and **`animations`**: animation files of yours in
  its AnimationResources ([Assets](assets.md)).

It behaves as what it copies, unless you give it a behaviour of your own: a [scripted component](behaviour.md) (`scripts`)
or a changed copy of its [behaviour tree](behaviour.md#trees), [new nodes](behaviour.md#new-nodes) and all.

## Components

An actor is made of **components**: its life, its drops, its model, its physics, its behaviour tree's slots... Each is a
file of parameters its actor names by a **reference** (`LifeRef`, `DropRef`, `BSARef`, `ModelInfoRef`; a few have no
`Ref`: `CppExecutorParam`). A new actor can change any of them, get new ones and lose some:

```ts
import { actor } from "longshot/content";

actor({
  id: "Brave",
  from: "Enemy_Octorok",
  components: {
    Life: { "LifeParameters/MaxLife": { $mul: 3 } },     // three times the Octorok's
    Drop: { "DropTableResourceList/0/SubTableList/0/Items/2/DropCreateCount": 3 },
  },
  add: [{ ref: "LiftableRef", from: "Obj_Pot_A_01" }],   // a pot's liftable component, copied
  remove: ["AttentionSenderRef"],
  scripts: ["mymod.Flee"],                               // behaviour.md
});
```

- **`components`**: by the reference, with or without `Ref` (`Life` is `LifeRef`, found through the actor's parents'
  parameters if it inherits it): an object of [paths](files.md#typed-patches-changing-keys-not-whole-files) inside the
  component's file and their values. The copy gets its own copy of the file, changed. **A path may go through a file the
  component names**: a component's value `"Work/Life/LifeParameters/X.game__life__LifeParameters.gyml"` is another
  file of the pack, and `"LifeParameters/MaxLife"` goes on inside it; that file is copied under your actor's name too,
  and the copy names it (four files down at most: the drop above is three). A path the file lacks but its parent file
  has is added to the copy.
- **Relative values**: `{ $add: x }` or `{ $mul: x }` in place of a value changes the number the game's file has (an
  integer stays one, rounded): your change follows the player's game and the other mods' changes of it.
- **`add`**: components it gets, at most 32: `{ ref, file }`, a component file the pack has
  (`Component/<Folder>/<Name>.<type>.bgyml`), or `{ ref, from }`, another actor's component of that reference, copied
  from that actor's pack with the files it needs.
- **`remove`**: references it loses, at most 32: the game's own way, the reference set to `""`. A removal is
  **refused** (and the actor not added: the log says why) when the actor's own behaviour trees have a node of that
  component's name (`LiftableRef` and a node `Query...Liftable...`). The game's code may also use one it expects:
  whether a removal is safe for an actor is for your own test in the game ([what a run must
  confirm](../../../docs/dev/reference/actor-components.md#what-a-game-run-has-to-confirm)).
- **`scripts`**: the mod's [scripted components](behaviour.md) every one of these actors runs (at most 16).

Which components an actor has, and which paths each has, are the player's game's: read them with
[`read.component`](#reading-the-games-data), or have them typed by `longshot-mod types --game`.

### Component types

```sh
longshot-mod types --game ~/my-dump        # a dump's folder, its romfs, or a runtime's
```

reads the actor components of **your own copy of the game** and writes `longshot-components.d.ts` and
`longshot-components.json` beside mod.json: a type for each component type with its paths and their types, and
`components` typed by them (an unknown path, or a number where the game has a string, is a TypeScript error); the fake
game checks your content module's components against them too (`game.content.problems`). They are made of the game's
files: **never commit or ship them** (the examples' `.gitignore` lists them, and `longshot-mod pack` leaves them out).
Each mod author makes their own, from their own game, and again after a game update. It needs Node 22.15 or later, or
the `zstd` command. It writes `longshot-ainb-schema.txt` too: the node classes of your game's behaviour trees, which
the fake game checks a tree's [new nodes](behaviour.md#new-nodes) against (the same file the game makes in
`modcache/`; never commit or ship it either).

## Items

```ts
import { item } from "longshot/content";

const rupee = item({
  id: "Rupee7",
  from: "Obj_Rupee_Blue",
  name: { en: "Seven Rupee", fr: "Rubis sept" },
  description: "A rupee in purple, worth seven.",
  getMessage: { en: "You got a seven rupee!" },
  params: { PouchContent: { BundleActorNum: 7 }, ModelInfo: { "ModelVariationAnims/0/Frame": 3.0 } },
  rows: { ActorInfo: { ModelVariationFmabFrame: 3.0 }, GameActorInfo: { "ModelVariationAnims/0/Frame": 3.0 } },
  pouch: { BundleActorNum: 7 },
});
```

An item is an actor (all of the above) with its row in the pouch's table (`pouch`: paths in its `PouchActorInfo` row,
a copy of the copied item's) and its texts: `name` (its `_Name`), `description` (its `_Caption` and `_GetCaption`: the
pause menu's and the get box's description) and `getMessage` (its `_GetMessage`; the name when left out), in the
`ActorMsg/PouchContent.msbt` of every language.

A new item has **no slot of its own in the pause menu's grid**: the grid is the game's (a layout), and an item it shows is
one of the game's. Items that need no slot (rupees, an item a script reads with `items.held`) are what works today.

## Models

```ts
import { actor, model } from "longshot/content";

const lantern = model({ id: "Lantern", file: "models/lantern.bfres.zs", textures: ["models/M37444242_Lantern_Alb.bntx.zs"] });
actor({ id: "Lamp", from: "Obj_Lamp", model: lantern });
```

A model is **your own** `.bfres.zs` file, served as `Model/<its name>.<its name>.bfres.zs`. Its textures are your own
`.bntx.zs` files (at most 64), served as `Tex/<file name>`: each file is named `<your word>_<name>.bntx.zs`, so it can be
no game texture's, and your model's materials must name them so. Only your own files ship: never a file of the game, or
one made from it.

Its textures may also be **PNG images**, made BNTX files on the player's PC, and the model is checked before an actor
uses it (its version, its name, its textures, the bones its actor's components name): [Assets](assets.md#models). No
community tool is known to write this game's models (BFRES 10.4) yet: until one can, `content.model` is for files you can
make yourself, and no mod's model has been run in the game yet. For a new look on a copied actor, a [skin](assets.md#skins)
needs no model file at all.

## Placements

```ts
import { place } from "longshot/content";

const id = place({
  id: "LuckyPot1",
  map: "KokiriForest",
  age: "child",                     // "child", "adult" or "both" (the default): which of the map's two versions
  actor: pot,                       // a game name: the game's, or one your item() or actor() gave
  position: [-77, 117, -4],         // the map's units (player.state().position, standing there)
  rotation: [0, 45, 0],             // degrees about x, y and z
  params: { Drop__DropActor: rupee },
});
```

An actor placed in one of the game's maps (`Banc/<map>/<map>_<Child|Adult>_<Dynamic|Static>.bcett.byml.zs`; `layer:
"static"` for the static file). `params` is the placement's own parameters (its `Dynamic`: a pot's drop, a chest's
contents). Its id is made of your mod's id, the map's file and your id, so it is the same every session; `items.checked`
names it as `<map>/<its id without 0x>` when the game saves it as a check. **New maps** are not possible: a map is terrain,
baked collision and lighting nobody can make yet.

## Changing the game's placements

```ts
import { change } from "longshot/content";

change({
  file: "Banc/KokiriForest/KokiriForest_Child_Dynamic.bcett.byml.zs",   // the placement's file, as read.placements gives it
  placement: "00a1b2c3d4e5f607",                                        // its id
  actor: "Obj_Heart_Piece",                                             // what is placed there from now on (optional)
  params: { NextStartPosName: "Exit_02" },                              // keys of its Dynamic it has (optional)
});
```

Changes one of the game's own placements: its actor (`Gyaml`) and keys of its own parameters (`Dynamic`) that it already
has, each value a string, a number or a boolean. Its `file` and `placement` are what
[`read.placements`](#reading-the-games-data) gives (each placement's `file` and `id`): the entry reads a map's
placements, decides, and keeps what to change in a setting marked `restart`; the content module reads that setting
([settings in the content module](settings.md#in-the-content-module)) and declares the changes, which take effect at the
next start. For an entrance randomizer (an exit's `NextBancParamNameChild`, `NextBancParamNameAdult`, `NextStartPosName`
and `NextEventName`), a randomizer's freestanding items (the actor placed) and business scrubs (their
`ScrubBusiness_ShopItemActorName0..2`). A placement the file does not have, or a key it lacks, is an error of the stage at
the start (the patch says which): the mod's content is not added.

## Texts

```ts
import { text } from "longshot/content";

text({ file: "ActorMsg/Npc.msbt", label: "Npc_Mido_Talk00", text: { en: "Hey, Fairy Boy!", fr: "Hé, gamin des fées !" } });
```

Sets a label of a message file in every language's text archive, added or in place of the game's text. A text is plain
text: line breaks are kept, the game's control tags (colours, icons, pauses) are not written by this API yet.

**Languages.** A text is one string (every language), or an object by language: `en`, `fr`, `es`, `de`, `it`, `nl`, `pl`,
`ru`, `pt`, `ja`, `ko`, `zh-Hans`, `zh-Hant`, or an archive's own code (`USen`, `EUfr`: the American and European
English differ). A language you leave out gets your manifest's `defaultLanguage`'s text, else English's, else the first.

## Flags

```ts
import { flag } from "longshot/content";

const opened = flag({ id: "ChestOpened", kind: "bool" });                         // "M37444242.ChestOpened"
flag({ id: "Visits", kind: "int", default: 0 });
flag({ id: "Mood", kind: "enum", values: ["Calm", "Angry"], default: "Calm" });
flag({ id: "Sung", kind: "bool", bind: "ocarina.sung" });                         // Longshot keeps it set
```

Adds a flag to the game's own flag list (`GameData/GameDataList.Product.<n>.byml.zs`), under your game name. The game's
code and data can then name it as one of theirs, and your entry reads and writes it with
[`game.flags`](reference.md#longshotgame) and hears it change in `flagChanged`, as the game's own flags:

```ts
import { flags, flagChanged } from "longshot/game";
import log from "longshot/log";

const OPENED = "M37444242.ChestOpened";   // (content.flag's result: your word and the id)
flagChanged.on((e) => log.info(`opened: ${e.value}`), { flag: OPENED });
flags.set(OPENED, 1);
```

| `kind` | The game's list | `default` (when left out) | `game.flags` |
|---|---|---|---|
| `bool` | `Bool` | `false` | `get` 0 or 1, `set` |
| `int` | `Int` | `0` (32 bits, signed) | `get`, `set` |
| `uint` | `UInt` | `0` (0 to 4294967295) | `get` |
| `enum` | `Enum` | the first of `values` (1 to 512 names) | `get`: the value's hash (MurmurHash3 x86 32 of its name) |
| `float` | `Float` | `0.0` | not read (the game's other code can) |
| `string` | `String64` | `""` (at most 63 bytes) | not read |

`reset` (optional) is the game's `ResetTypeValue` bits: which of the game's resets set the flag back to its default. What
each bit means is not known; leave it out (0: no reset) or copy the bits of a game flag that behaves as you want.

`bind` (optional, a `bool` flag only) has Longshot keep the flag set to something it knows, at the moment the game knows
it, on the game's own thread: for the game's event flows to branch on, with nothing waiting on your script.
`"ocarina.sung"` is set as the ocarina recognises each song, before the event flow goes on with it: true when it was
heard (sung or played on an instrument through the game's microphone option), false when it was played on the note
buttons ([game-events.md](game-events.md#songs-in-the-games-own-event-flows-a-bound-flag)).

**Not saved.** A flag of yours lives from the game's start until it quits, the same in every slot: the game never writes
it into a save. For a value kept with the playthrough, use [`storage.save.flags`](storage.md#save-flags) (kept beside the
save, the game never reads it). Flags the game itself saves are not built: adding one changes the save's layout
([docs/dev/reference/content.md](../../../docs/dev/reference/content.md#new-flags-in-the-games-list) says what is known and what a run
must show first).

A name whose hash the game's list has already (any kind) is not added, and the log says so; two mods adding one name
differently are a conflict.

## Reading the game's data

From your entry (not the content module), `read` of `longshot/content` gives facts from the game's data as it is played:
after every mod's changes, your own content included. It needs the permission **`content.read`** (low: "Can read the
names and data of the game's actors and texts"). These are facts of play, values never bytes, so a mod may hold it with
network permissions (a multiworld client naming items).

```ts
import { read } from "longshot/content";

const row = await read.row("ActorInfo", "Enemy_Octorok");               // { CalcRadius: 80, ModelProjectName: ..., __RowId }
const info = await read.row("GameActorInfo", "Enemy_Octorok");          // null: no such row
const life = info && typeof info === "object" && "Life" in info ? info.Life : null;    // (a row is a Value: narrow it)
const name = await read.actorName("Enemy_Octorok");                     // "Octorok", in the game's language
const mine = await read.actorName(":Rupee7");                           // your own item, by its id
const fr = await read.text("ActorMsg/PouchContent.msbt", "Obj_Rupee_Blue_Name", { language: "fr" });
```

- **`row(table, key)`**: a row of one of the game's tables (`RSDB/<table>.Product.<n>.rstbl.byml.zs`: `ActorInfo`,
  `GameActorInfo`, `PouchActorInfo`, `Location`...) by its key (`__RowId`: an actor's name in the actor tables), or
  `null`. Numbers and strings are as they are; a 64-bit number past 2^53 is its decimal text; a hash map's keys are
  decimal text; binary data is `null`. A table the game does not have is `UnknownNameError`.
- **`text(file, label, { language })`**: a label of a message file in a language's text archive, as plain text (the game's
  control tags, its colours and icons and the player's name, left out), or `null`.
- **`component(actor, name)`**: an actor's component as the actor has it (`read.component("Enemy_Octorok", "Life")`):
  its file with what it inherits filled in, and each file it names in that value's place, so a path read
  (`LifeParameters.MaxLife`) is the path `components` changes. `null` when the actor has no such component. For a value
  relative to the game's, `{ $mul: 2 }` in `components` is simpler: it is computed on the player's PC.
- **`placements(map, { param, actor })`** (each with its `file`, which `change` names): the actors placed in one of the game's maps (`state().map`'s name:
  `KokiriForest_Child`, `InsideTheDekuTree`), from its `Banc/.../<map>_Dynamic` and `_Static` files as the layers serve
  them: each `{ id, actor, layer, file, name?, position, params }`, `name` the placement's `Name` when it has one (a
  Gossip Stone's message label), `id` the placement id that `items.checked` names a check by and
  `rules.rewards` takes, `params` its placement's parameters (a chest's `Drop__DropActor`). `param` keeps the ones
  whose parameters have that key, `actor` those of that actor (`Obj_GossipStone_A_01`). `null` when there is no such
  map. This is how a randomizer or a tracker learns the
  game's checks from the player's own game at run time, with no table of ids in the mod. Each call reads the files
  again: read a map once. A map's placements are at most 8 MiB as JSON: past it the read is `LimitError` (read fewer,
  with `param` or `actor`), and a map file that cannot be read is `HostError`; either way none of that map is given. The
  placements are made into values in your mod's heap (64 MB): a very large map that
  does not fit there is `LimitError` too, its values let go. A
  placement whose `Translate` is not three numbers, or whose id is 0, is left out.
- **`actorName(actor, { language })`**: what the game calls an actor: its `_Name` label in `ActorMsg/PouchContent.msbt`,
  `ActorMsg/Enemy.msbt` or `ActorMsg/Npc.msbt`, or `null` (most objects have none).
- **The language**: the game's own (`language.txt`, the Insert menu's Game language) unless you give one: an archive's
  code (`USen`, `EUen`, `EUfr`, `USfr`, `JPja`...) or a language (`en`, `en-GB`, `fr`, `fr-CA`, `es-419`, `pt-BR`,
  `zh-Hans`...). One the game has no archive of is `ArgumentError`.
- **Each answers with a Promise**, at a later frame. The first read of a table, or of a language's texts, in a session
  reads that file (some 2 MB) on a thread of Longshot's, never in your callback's time; it is then kept for the session,
  so later reads answer at the next frame. Ask in your start or in `update`, keep what you need.

In the fake game, `game.contentData({ tables: { ActorInfo: [{ __RowId: "Enemy_Octorok", ... }] }, texts: { USen: {
"ActorMsg/Enemy.msbt": { Enemy_Octorok_Name: "Octorok" } } }, language: "en-US", components: { Enemy_Octorok: {
LifeRef: { LifeParameters: { MaxLife: 4 } } } }, placements: { KokiriForest_Child: [{ id: "00a1b2c3d4e5f607", actor:
"Obj_TreasureBox", params: { Drop__DropActor: "Item_Bomb" } }] } })` gives the game's data; your content module's rows, texts,
component changes, placements (`place`) and changed placements (`change`) are applied over it, as the game's layers do (a new actor's `read.component` is its copied actor's,
changed).

## Conflicts

What you declare becomes [typed patches](files.md) of your mod, applied in the list's order with everyone else's: two mods
adding a row of the same key, setting one field of one row or one text's label differently are a conflict, named in the
log and on both mods' Mods tab lines, the lower mod's used. Your own names never meet another mod's.

## Testing in the fake game

`longshot-mod test` runs your content module before your entry, as the game does, and gives the test what it made:

```js
export default {
  "the rupee is worth seven": async (game, assert) => {
    await game.start();
    assert.equal(game.content.names.Rupee7, "Obj_M37444242_Rupee7");
    assert.deepEqual(game.content.outputs["patches/rows-PouchActorInfo.json"].rows[0].set, { BundleActorNum: 7 });
  },
};
```

`game.content` has `names` (your items' and actors' ids and their game names), `results` (each declaration's), `plan` (the declarations),
`outputs` (the files the game would make: `patches/*.json`, `packs/<name>.txt` and the component changes, your model files
as `{ from }`), `problems` (what would not apply against the fake RomFS) and `error` (the content module's throw, or
`null`). `new FakeGame({ romfs: { actors: [...], maps: [...], mals: [...] } })` gives the fake game a RomFS of names to check
against: an actor you copy that it has no pack of, a map file it lacks, is in `problems`. Your `bool`, `int`, `uint` and
`enum` flags are in the fake game's flags from the start (`game.flag(name)`), as they are in the game's.

## What is not yet

- A slot in the pause menu for a new item, and new item icons in it.
- New kinds of behaviour tree nodes: a [tree](behaviour.md#trees) is made of the game's own nodes (its [new
  nodes](behaviour.md#new-nodes) too: each a class of the game's code), and a tree node cannot call a mod's script ([why](../../../docs/dev/reference/behaviour-trees.md#calling-a-mods-code-from-a-tree)).
- New maps, and new scenes.
- The game's control tags in texts.
- Flags the game saves (`save.flags`): a new item the game would remember by a flag of its own (`IsGet.<actor>`), a chest
  that stays open. Your flags are the session's.
- `:id` for a flag in `game.flags` and `flagChanged`: name it by its game name.
