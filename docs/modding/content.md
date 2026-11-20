# Content: adding items, actors, models, placements and texts

A mod can **add** to the game, not only change it: a new item, a new enemy or character, a model of its own, an actor
placed in one of the game's maps, new texts. The game reads its definition tables while it loads, before a script's first
frame, so what a mod adds is declared in a **content module** that runs once at the start (as Factorio's data stage
does), and Longshot makes the game's own kinds of files of it on your PC. The reference is
[longshot/content](reference.md#longshotcontent); how the game defines these things, and what is confirmed, is
[docs/dev/reference/content.md](../dev/reference/content.md). The example is
[seven-rupee](../../modapi/examples/seven-rupee).

> **Preview.** Built from reading the game's files; not yet played with. [docs/dev/reference/content.md](../dev/reference/content.md#what-a-game-run-has-to-confirm)
> lists what a first run will confirm.

## The content module

```json
{
  "id": "mooki/seven-rupee",
  "runtime": "js",
  "content": "content.js",
  "entry": "main.js",
  "permissions": ["content.add", "items.grant"],
  "multiplayer": "all"
}
```

`"content"` names a JavaScript module of the mod. It runs **once**, while the game starts, before the game reads its first
file, and never again in that session:

- It has **no game**: no frames, no events, no state. It imports only `longshot` (the version, `has()`, the errors),
  `longshot/log`, `longshot/content` and the mod's own files. `longshot/content` is not importable from the entry.
- It needs the permission **`content.add`** (the player is asked: "Can add new items, characters and places to your
  game"). Without the grant it does not run, and nothing is added.
- A mod with content cannot be `"multiplayer": "local"`: what it adds is part of the world everyone plays in.
- `"entry"` is optional with a content module: a mod that only adds things needs no script.
- A throw in the content module (a declaration refused, your own bug) adds **nothing** of the mod's content; the log says
  why. The rest of the mod still loads.

What it declares is **data**: the same declarations make the same files on every PC. Longshot keeps them by the content
of your script files, so an unchanged mod runs no content script at the next start and makes nothing again. Changing the
module takes a restart (dev mode's hot reload does not run it again).

## Names: ids and game names

Each thing you declare has an **id** of yours (a letter, then letters and digits, at most 24) and gets a **game name**
made of it, which is what the game sees:

| You declare | Its game name |
|---|---|
| `item({ id: "Rupee7", from: "Obj_Rupee_Blue" })` | `Obj_M37444242_Rupee7` |
| `actor({ id: "LuckyPot", from: "Obj_Pot_A_01" })` | `Obj_M37444242_LuckyPot` |
| `model({ id: "Lantern", ... })` | `M37444242_Lantern` |
| `place({ id: "LuckyPot1", ... })` | `0x` and 16 hex digits: the placement's id |

`M37444242` is your mod's **word**: `M` and the FNV-1a 32 of its id (`local/seven-rupee` here). The first part of an
actor's name is the one of the actor it copies (`Obj`, `Enemy`, `Npc`...), as the game names its own. A game name is at
most 63 bytes: a long category leaves less room for your id. No game file and no other mod has your names, and they are
the same at every start, on every PC: a save keeps them, and a placement's check is the same check every session.

Each declaration returns its game name, to use in the next: an item placed by a pot's `Drop__DropActor`, a model given to
an actor. The runtime takes your ids too: `items.grant(":Rupee7")` (`:` and an id: your own mod's), or
`items.grant("mooki/seven-rupee:Rupee7")` from another mod; `items.held` and `actors.list({ type })` the same.

## Actors

```ts
import { actor } from "longshot/content";

const red = actor({
  id: "RedOctorok",
  from: "Enemy_Octorok",
  params: { EnemyParam: { Life: 12 } },            // a component, by its reference in the actor's parameters
  rows: { GameActorInfo: { MaxLife: 12 } },        // its row in one of the game's actor tables
});
```

A new actor is a **copy** of an existing one (`from`): its pack (`Pack/Actor/<from>.pack.zs`), as your PC's game has it
(and as the mods above yours in the list changed it), under the new name. It behaves as the actor it copies; what you
change is its parameters, its table rows and its model:

- **`params`**: changes of its component files. The key is the component's reference in the actor's parameters
  (`PouchContentRef`, `ModelInfoRef`, `EnemyParamRef`...; `Ref` may be left out), the value an object of
  [paths](files.md#typed-patches-changing-keys-not-whole-files) inside that file and their new values. The copy gets its
  own copy of that component, with your changes, found through the actor's parents if it inherits it.
- **`rows`**: changes of its rows in `ActorInfo` and `GameActorInfo` (and `PouchActorInfo`, for an item): paths in the
  row and their values. Its rows are copies of the copied actor's, set where the row has the path, added where not.
- **`model`**: a model of yours (below), in place of the copied one.

Changing behaviour (new AI, new attacks) is not content: it is the actor services and hooks of later API versions.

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

A model is **your own** `.bfres.zs` file (made with the community's model tools; Longshot does not make models), served as
`Model/<its name>.<its name>.bfres.zs`. Its textures are your own `.bntx.zs` files, served as `Tex/<file name>`: each file
is named `<your word>_<name>.bntx.zs`, so it can be no game texture's, and your model's materials must name them so. Only
your own files ship: never a file of the game, or one made from it.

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

`game.content` has `names` (your ids and their game names), `results` (each declaration's), `plan` (the declarations),
`outputs` (the files the game would make: `patches/*.json`, `packs/<name>.txt` and the component changes, your model files
as `{ from }`), `problems` (what would not apply against the fake RomFS) and `error` (the content module's throw, or
`null`). `new FakeGame({ romfs: { actors: [...], maps: [...], mals: [...] } })` gives the fake game a RomFS of names to check
against: an actor you copy that it has no pack of, a map file it lacks, is in `problems`.

## What is not yet

- A slot in the pause menu for a new item, and new item icons in it.
- New behaviour: a copy behaves as what it copies.
- New maps, and new scenes.
- The game's control tags in texts.
- Spawning an actor from the runtime (`actors.write`).
- A new item the game would remember by a flag of its own (`IsGet.<actor>`): `save.flags`.
