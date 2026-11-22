# Behaviour trees: the AINB format, and what a mod can change of it

The game's actors run behaviour trees (AINB, `.ainb`, version 0x408): this page is the format as read on this PC, what
Longshot reads and changes of it (`host/mod_ainb.c`), and what a mod's tree may and may not do. Mod authors want
[Behaviour](../../../assets/modding/docs/behaviour.md#trees). How a tree is named by an actor's components is
[actor-components.md](actor-components.md).

Read on this PC from every AINB of the player's RomFS: 11,707 files (5,036 distinct), 1,942 loose under `AI/`, `Logic/`
and `Sequence/` (not compressed), the others inside the packs. A scratch reader (Python, not in the repository) parsed
every file into a model and wrote it back from the model alone, every offset, count and index computed: **all 11,707
came back byte-identical**, and every byte of every file is read exactly once (no padding anywhere). Nothing of the game
is in this page beyond the format's layout and counts: no node's class name, no parameter name.

## The format

Little-endian; every structural rule below held on every file (high), unless it says otherwise.

| Part | Layout |
|---|---|
| Header (0x74) | `"AIB "`, u32 0x408, the file's name (a string), counts of commands, nodes, queries (nodes with flag bit 0), attachments, outputs (the last kept, not derived: medium), then offsets: +0x20 blackboard, +0x24 string pool (to the end), +0x28 enum resolve (always empty), +0x2C immediate parameters, +0x30 resident updates (+0x50 equal), +0x34 inputs and outputs, +0x38 the multi-input array, +0x3C attachments, +0x40 the attachment index, +0x44 an expression blob (0 none), +0x48 child replacement, +0x4C preconditions, +0x5C the module list, +0x60 the category's name (`AI`, `Logic`, `Sequence`) and +0x64 its number, +0x68 entry strings, +0x70 a file hash (its rule not found: low) |
| Order | header, commands, nodes, blackboard, node bodies, attachment index, attachments and their bodies, immediate, io, multi, resident, preconditions, expressions, modules, entry strings, file hash, child replacement, a 0 word, enum resolve, strings: back to back |
| Strings | NUL-terminated UTF-8, each once, every reference to a string's start, the file's name first: **a string added at the end moves nothing** |
| Command (0x18) | name, GUID, u16 root node, u16 (a second node, 9 files: low) |
| Node (0x3C) | u16 type, u16 index (its place), u16 attachments, u8 flags (bit 0 query, bit 1 a module call: medium for bits 2 and 3), name, murmur3 (seed 0) of the name, u32 0, body offset, expression counts, multi count, first attachment, first precondition and count, GUID. **Type 0 is a class of the game's code, named** (6,089 names); the others are built-ins, unnamed (a sequence, selectors by an int, a float, a string, a bool or at random, simultaneous, module interfaces, an expression...: the numbers match the community's notes on the format's earlier versions; type 500 is new in 0x408, its name unknown: low) |
| Node body | 6 (first, count) of immediate parameters by type (int, bool, float, string, vec3, user-defined), 12 of inputs and outputs (in and out of each type in turn), 10 (u8 count, u8 first) link groups by link type (0, 4, 5: data links; **2: its children**; 3: resident updates), the entries' offsets, the entries: u32 node, u32 name (or a resident index), and per parent type extra words (a selector's case, a weight) |
| Parameters | immediate `name, flags, value` (12; vec3 20; user-defined `name, class, flags`); input `name, s16 source node, s16 source output, flags, value` (16; vec3 24; user-defined 20); output `name` (bit 31 unknown: low). Flags `0x80000000\|i`: bound to blackboard entry i of the type; `0xC2000000\|i`: an expression's result. A source node of -1 is "not connected", -100 and below a multi input |
| Blackboard | 7 slots (string, int, unused, float, bool, vec3, pointer) of (u16 count, u16 first, u16 value offset, u16), 8 bytes an entry (name in bits 0-21, a file-reference index; notes), the defaults (4 bytes, a vec3 12, a pointer none), file references (16 bytes) |
| Modules | a type-0 node with flag bit 1 named `X.module` runs the file `X.module.ainb` (10,913 nodes in 2,224 files): the module list names them |

## What Longshot reads and changes (`host/mod_ainb.c`)

- **Reads** with bounds (a file a mod's pack serves is not trusted): the header, commands, nodes and their bodies'
  tables; a parameter, input, link or blackboard entry is found through them when asked, its offset checked then.
- **Shows** a file as JSON: its name, category, commands, nodes (type, name, flags, parameters with values, inputs with
  their source, outputs, links) and blackboard with defaults.
- **Changes in place** (`mod_ainb_change`): a node's parameter, an input's own value, a blackboard default, a child
  link's target; a string value appended to the pool. A file read and written with no change is the same bytes; a
  change touches its value's bytes alone. On this PC, all 5,036 distinct files read, shown, and changed to the values
  they have (a parameter, a link, a blackboard default each) came back byte-identical (`tests/test_mod_ainb.py --files`,
  a scratch check: nothing of it kept).
- **Refuses** what a value cannot change: a parameter bound to the blackboard or an expression (its source is used),
  an input fed by a node, a pointer, a link past the node's children, a value of another type, a node or name not there.
- **Re-lays out a whole file** (`host/mod_ainb_model.c`): read strictly into its sections (every byte belongs to one
  part, every section where the order above puts it, the counts the header gives the ones the file has) and written back
  with every absolute offset computed (the header's, the bodies' and their link entries', the immediate and io tables',
  the attachments' bodies', the resident pointers). On this PC all **11,707 of 11,707** AINB files of the RomFS (every
  copy, loose and in the packs) come back byte-identical (`tests/test_mod_ainb.py --romfs DIR`, local only: it reads
  the files where they are and keeps nothing; game-free: two made-up files, one with every section).
- **Adds nodes** (`host/mod_ainb_add.c`): [below](#adding-nodes).
- **Does not** rewire data links, add parameters to existing nodes or change expressions; no new kinds of nodes ever (a
  node is a class of the game's code).
- **A content stage's tree** (`mod_ainb_tree`): a member of the copied actor's pack, its file name set to the tree's
  (`<word>_<id>.<kind>`), its new nodes added, the changes made, put in the new pack as `AI/<word>_<id>.<kind>.ainb`.

## Adding nodes

`content.tree`'s `add` ([for authors](../../../assets/modding/docs/behaviour.md#new-nodes)). The nodes go after the tree's own, so no
index of the tree moves and nothing that names a node (links, inputs, multi-inputs, preconditions, entry strings,
commands) changes; the file goes through the model above, then the tree's changes are made in place over it.

**The schema** (`host/mod_ainb_add.h` has its lines). Made the first time a mod's tree adds nodes, at the content stage
(`host/modapi/content.c`), into `modcache/ainb-schema.txt`, keyed by the path, size and last write of every pack, loose
tree and NodeDefinition file of the RomFS; with no such mod nothing is read (gate 5). From two sources of the player's
own game:

- each category's NodeDefinition file (`AI/`, `Logic/`, `Sequence/NodeDefinition/Node.Product.<n>.aidefn.byml.zs`): a
  class's inputs (name, type, default) and tags. Its input names equal the trees' for every class the trees use;
- every tree of the RomFS: a class's immediate parameters, inputs and outputs by name and type (each class the trees
  use has one shape in all of them), its flags, its child slots, and the values its uses have. A parameter's default is
  the value its unbound uses have most; an input's is its NodeDefinition's when that is of the input's type, else the
  value its unconnected uses at their default (flag `0x01000000`) have most, else none: the mod must give it.

A class a new node may be: the built-ins sequence (2), simultaneous (3) and the bool (7), int (1) and random (6)
selectors; and a class of the game's code its category's trees use (the engine finds a class by murmur3 of its name and
a salt per category, and an unknown one makes a NULL node: so only names the category's trees already use), with one
shape, no attachments, flags 0, no pointer parameter or input, its NodeDefinition the trees' inputs, tagged `OneShot`,
or `Execute` with `Generic` or `Blackboard`, and none of the `Event...` tags, `Flowchart`, `Debug` or `Query`. On this
PC: 1,175 classes allowed over the three categories (911 of AI with every input defaulted), 6,914 refused with why.
`longshot-mod types --game` makes the same file of the same files (`assets/modding/packages/mod-tools/lib/ainb.js`): byte for
byte on this PC (`--romfs`).

**A new node** as the format writes one: its record (type, its index, no attachments, flags 0, its name and its
murmur3, its first attachment the index's count, no preconditions, a GUID of its own), its body (every parameter of its
class, in the class's order: the mod's value or the default; inputs unconnected, flags `0x00800000` with a value given,
`0x01800000` at the default; outputs unlinked), its children as link group 2 by its kind: 8 bytes (node, name) for a
sequence, a simultaneous and a class's named slots, `True` then `False` for a bool selector, 16 (node, "", 0, s32 case)
for an int selector's cases with its default last as (node, "", 0, 0), 16 (node, "", 0, float weight) for a random one.

**The checks**, so nothing reaches the game that fails one: per node, against the schema (the class, each parameter's
name and type, every parameter written, an input with no default given, the children by the kind's rules); then the
tree made is read again with the strict reader (counts exact, every link, input source and command root a node of it,
no cycle through child links, every new node reached from a command), and every node the mod did not name is compared
with the copy's byte for byte, as is every section that holds no node (`mod_ainb_add_check`). A tree with a
child-replacement table is refused (115 distinct files: its override node count is not traced). The pack's cache key
holds the schema's bytes. On this PC, a sequence wrapping command 0's root, with a node of an allowed class before it
(the next class each tree), was added to every tree of the packs: **8,728 of 8,728** with a command and no replacement
table made and passed the checks (256 copies have a replacement table, 781 no command). Game-free: a made-up game's
schema (its exact lines) and a made-up tree given six nodes, read back byte by byte, and every refusal.

### Data links: the next step

A new node's input fed by another node (`{ from, output }`), bound to the blackboard, or a query as a selector's
condition needs the file's data links and preconditions written as the game writes them. The rule read so far (on the
consumer: bool and float inputs as link type 0, string 4, int 5; on the producer: vec3 and pointer outputs as type 0)
gives each connection of the 5,036 distinct files its links exactly for **76.9%** (81,062 of 105,350): float 100%,
string 99.8%, bool 87.9%, vec3 59.0%, pointer 51.1%, int 39.8% (some connections have no link at all, some ints are
on the producer or on both); by node, 92.8% of nodes (195,258 of 210,381). Preconditions match for about 98% of nodes.
Not 100%, so not built: the next step is to find the rest of the rule (likely the producer's class or flags), until it
derives every file's links and preconditions exactly.

### What a game run has to confirm

Nothing of this has run in the game. `tests/game-features/trees` (UNCONFIRMED) spawns an Octorok copy whose first command
starts at a new sequence of a OneShot hop and the command's old root; it confirms:

1. The content stage makes the schema and the pack (the log's "the game's tree schema made", no "is not added").
2. The new nodes are made: the class is found in its category (not a NULL node), and the copy spawns and stays.
3. They run in order: the sequence runs the hop, then the Octorok's own behaviour (it rose, it still fights); a
   selector picks the child its input says.
4. Their parameters and input values are the ones written.
5. No crash on load, on a reload of the mod, or on a map change and back with the actor in the map (the node
   and query arrays sized by the new counts, not clamped to slot 0).
6. The tree's other nodes behave as before, and the file hash at +0x70 (kept from the copied tree) does not matter.

## Calling a mod's code from a tree

Looked for: a node that calls something chosen by a string (a class, a script, a function, a file) at run time.

| Found | What it does | Confidence |
|---|---|---|
| No generic "call by name" node | No string parameter of any node names a class, a `::` name, an `.ainb` file or call-like text (every string default of every file checked against the 6,089 class names) | High |
| Module calls | A node named `X.module` runs `X.module.ainb`: by a file name, fixed in the tree | High |
| Expressions | Expression blobs call the game's native functions by signature (47 signatures in 1,079 files: an actor's position, a blackboard read by code...) | High for the strings; the call mechanism not traced |
| Nodes naming data | Some classes take a resource's name (an action, an event, an actor file, a blackboard key): data, not code | High |
| How a type-0 node finds its code | By its class name alone (the file holds the name and its murmur3; the names are strings of the executable): a factory by name | Medium |

So `onQuery(name, args)` and `onExecute(name, args)` in scripted components are **not wired**. What would be needed,
cheapest first:

1. **A module of the mod's own**: a tree's module call names a file; a mod's `X.module.ainb` (a copy of a game module,
   changed) is reachable today by the content stage. It is still the game's nodes.
2. **A blackboard handshake**: a tree reads a blackboard entry (a query of the game's) that a scripted component sets.
   Needs a blackboard write in `actors.write` (the actor's blackboard component's layout: not read yet).
3. **One engine site** on a class's factory (the `getName`/execute slots the actor notes describe): a node of an existing
   class whose name the host maps to a mod's `onQuery`/`onExecute`. Not built. What is built is narrower:
   `actors.answer` answers three of the game's own queries (`QueryDeathIsDead`, `QueryLiftableIsThrownState`,
   `QueryLiftableIsPutState`) for the actors a mod names, at each query's store of its answer, from a table the mods'
   functions filled at the frame's serial point, as `actors.light` answers `QueryShootableGetState`
   ([actors.md](actors.md#answers)).
