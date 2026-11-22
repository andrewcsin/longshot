# Actor components: how an actor names its components, and the actor kit built on it

How this game's actors name their component parameter files, what of it Longshot changes on the player's PC, and what
the actor kit (`content.actor`'s `components`, `add`, `remove` and `scripts`; `content.read.component`; `longshot-mod
types --game`) does. For contributors; mod authors want [Content](../../../assets/modding/docs/content.md#components) and
[Behaviour](../../../assets/modding/docs/behaviour.md). The behaviour trees' format is [behaviour-trees.md](behaviour-trees.md). The rest
of the content stage is [content.md](content.md).

Read on this PC from the player's RomFS (a base's `game/romfs`): every `Pack/Actor/*.pack.zs` (8,373), the shared
`Pack/ResidentCommon.pack.zs`, the loose files, and samples of the lifted code (`game-work/sa/gen`). Small read-only
scripts, nothing kept. **Nothing here has been run in the game**; what a run must confirm is
[at the end](#what-a-game-run-has-to-confirm). Nothing of the game is in this page beyond names, paths, field names and
counts.

The code: `host/mod_content.c` (the declarations and the pack spec's lines), `host/mod_content_pack.c` (the pack
builder: components through the files they name, relative values, added, copied and removed components, trees;
`mod_content_component`, a component as the actor sees it), `host/romfs_merge.c` (a donor actor's pack read for
`add-from`), `host/modapi/content_read.c` (`content.read.component`), `assets/modding/packages/mod-tools/lib/components.js`
(`types --game` and the fake game's check), `lib/fake-content.js` (the fake game's twin).

## What the packs say

| Question | Answer | Confidence |
|---|---|---|
| How does an actor name its components? | `Actor/<name>.engine__actor__ActorParam.bgyml`'s `Components`: a dictionary of references (`LifeRef`, `DropRef`, `BSARef`, `ModelInfoRef`...; a few without `Ref`: `CppExecutorParam`, `ActorGameDataSetting`, `SystemSetting`, `NpcInfoParam`) to `?<member path>`, the `?` on 99% of them. Its `$parent` (`Work/Actor/<parent>.engine__actor__ActorParam.gyml`) gives the references it does not | High (every pack) |
| A component's type | Its file's type: `Component/<Folder>/<Name>.<ns>__component__<Type>.bgyml` (`...game__component__LifeParam.bgyml`). A reference names one type across the game, with one exception class: an empty string (below) | High |
| Taking a parent's component away | The child sets the reference to `""`: 1,940 references in the game's ActorParams do it, 1,890 of them in an ActorParam with a `$parent` (`ASRef` 423, `AttentionSenderRef` 294, `ASOptimize` 259, `AnimationRef` 215...). The game's own loader takes it | High for the data; medium that the loader treats "" as "none" (it must, for the game's own actors to load) |
| Where the referenced file is | In the actor's own pack for most (`ModelInfoRef` 7,667 of 9,879), in `ResidentCommon.pack.zs` for shared ones (`LODRef` 7,363, `EventMemberRef` 5,534, `XLinkRef` 2,113), loose under `Component/` for a few (`AIScheduleRef`), and **nowhere** for some (`PreActorSettingRef`, `ActorNameRef`, `ActorGameDataSetting` always): the `?` likely means "optional: none is fine" | High for the counts; medium for the `?` |
| What a component file holds | Its values, a `$parent` of its own (`Work/Component/<Folder>/<Default>.gyml`), and **references to other files** as `"Work/<path>.gyml"`, the member `<path>.bgyml`: `LifeParam`'s `LifeParameters` (where `MaxLife` is) and `DamageParameters`; `DropParam`'s `DropTableResourceList` (a list), whose tables' `SubTableList`, whose `Items` (`DropActorName`, `DropCreateCount`, `DropProbability`). 135,404 such strings in the packs; 95,085 name a member of the same pack, the rest one of `ResidentCommon` or none | High |
| The behaviour trees' files | `BSAParam`'s `ActionSlotMainAin`, `BrainAinPath`, `UtilityAinPath`... name `Work/AI/Root/<dirs>/<name>.<kind>.ain`; the pack's member is `AI/<name>.<kind>.ainb`, by its file name alone (2,686 of the 10,388 `.ain` strings name a member of their pack so; the others are trees of `AI.Global.Product.<n>.pack.zs` or loose `AI/`) | High for the pattern; **medium** that the game finds a pack's tree by its file name (so that a new name in `Work/AI/Root/` finds the copy) |
| Do the game's queries tolerate a missing component? | Components live at fixed slots of the actor's component table (actor + 624: the notes' `+704` liftable, `+608` model...). The liftable's query (`f_82a6a600`) checks its slot for 0 and answers "not bound". Over the lifted code, 3,875 of 5,841 reads of a slot from that table are followed at once by a test for 0; the other 1,966 are used at once or tested later (not traced) | High for the query read; **low** for "every code path tolerates it": an actor's own C++ may use a component it expects without a test |

## What the actor kit makes of it

| Declared | Made on the player's PC (`packs/<name>.txt` lines, `host/mod_content_pack.c`) |
|---|---|
| `components: { Life: { "LifeParameters/MaxLife": 12 } }` | `component Life packs/<name>/Life.json`: the copied actor's file of that reference (`Life`, else `LifeRef`, found through its `$parent` chain) copied under the new name, the change made. A path through a `Work/...gyml` string of the file (or of its parents, the reference then added to the copy) goes on in that file: it is copied under the new name too (`Life/LifeParameters/<name>.game__life__LifeParameters.bgyml`) and the reference names the copy. Four files deep at most. A set where the file has the path; else added (a key its parent gives) |
| a value `{ $add: x }` / `{ $mul: x }` | Applied to the value the file (or its parent: copied into the file first) has, its type kept (an integer rounded, kept in its range) |
| `add: [{ ref, file }]` | `add-file`: the reference set to `?<file>`, a member the copied pack must have |
| `add: [{ ref, from }]` | `add-from`: that actor's component of the reference (its pack as the layers serve it), copied into the new pack with its parents and the files it names that the new pack lacks; the reference set to it |
| `remove: [ref]` | `remove`: the reference set to `""`. **Refused** when a node of the copied pack's own trees has the component's word as a CamelCase word in its name (`LiftableRef`: a node `Query`**`Liftable`**`...`): that is the detectable part of "the actor needs it". Code that uses it is not detectable (above) |
| `scripts: ["mymod.Flee"]` | Nothing in the pack: the runtime's (`longshot/behaviour` attaches them to the new actor's name; `modrt_content_scripts`) |
| a component value that is a `tree()`'s name | The value written as `Work/AI/Root/<tree>.ain` and a `tree` line: the tree's copy made into the pack as `AI/<tree>.ainb` (behaviour-trees.md) |

The new ActorParam is `{ $parent: <copied>, Components: { changed, added, copied, removed } }`: everything else is
inherited, as the game's own variants do. The pack's cache key holds each component patch, each tree's changes and
each donor pack's hash, so a changed donor makes the pack again.

**Reading** (`content.read.component(actor, name)`): the actor's pack as the layers serve it (a new actor's pack, made),
read on the reader thread and kept; the component's file merged over its own parents, `$parent` left out, and each
`Work/...gyml` value naming a file of the pack replaced by that file's values (four files deep), so a path read is the
path a change writes. As JSON by `content.read.row`'s rules.

**Types** (`longshot-mod types --game DIR`): every pack's ActorParam references and each referenced file (in its pack)'s
keys and BYML types, with the keys of the files it names one level down as paths, merged per type into
`longshot-components.d.ts` (a `<Type>Paths` type each, `ContentComponents` augmented by reference) and `.json` (the fake
game's check: an unknown component, an unknown path, a value of another type are `game.content.problems`). On this PC:
see the scratch check in the actor kit's report. Made of the player's own game files, so never committed: the
repository's `.gitignore`, the examples' and the scaffold's list them, `longshot-mod pack` leaves them out.

## What a game run has to confirm

With `assets/modding/examples/custom-enemy` (content.add, actors.read, actors.write, actors.spawn, state.read granted), a child
save in a map with Octoroks, the log open:

1. The log's `content: ... 1 actors ...` and `content: 1 new actors' packs of 1 served`: the pack built with its
   component copies (`Life/LifeParameters/Enemy_M08263cb7_Brave...`, the drop's three files) and the tree's copy.
2. The Brave Octorok the example spawns 3 s after a map is entered (`a Brave Octorok appears (<key>)` in the log; a
   `place()` of it, or a placement's `Gyaml` swapped with a typed patch, would do too) appears, takes three times an
   Octorok's hits, and drops three blue rupees (the drop table's item: whether `DropCreateCount` is the count).
3. Its tree: the copy under a new file name in `Work/AI/Root/` is found (it behaves; a tree not found would leave it
   still or crash): this decides the "file name alone" row above. Its two new nodes (a sequence its first command
   starts at, a OneShot hop before the Octorok's own behaviour): it hops, then behaves as an Octorok, and stays over a
   map change ([behaviour-trees.md](behaviour-trees.md#what-a-game-run-has-to-confirm)).
4. `remove` of a component the actor's code uses: a copy with `remove: ["ShooterRef"]` (no tree node names it, if so)
   spawns and does not crash, or crashes: this decides whether removals need more refusals than the trees' nodes.
5. `add: [{ ref: "LiftableRef", from: "Obj_Pot_A_01" }]` on a copy of an actor without one: it can be lifted.
6. `content.read.component("Enemy_Octorok", "Life")` logs `LifeParameters.MaxLife`.
7. Its scripted component: below half its life it runs from Link (`setVelocity` each frame).
