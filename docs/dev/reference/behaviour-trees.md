# Behaviour trees: the AINB format, and what a mod can change of it

The game's actors run behaviour trees (AINB, `.ainb`, version 0x408): this page is the format as read on this PC, what
Longshot reads and changes of it (`host/mod_ainb.c`), and what a mod's tree may and may not do. Mod authors want
[Behaviour](../../modding/behaviour.md#trees). How a tree is named by an actor's components is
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
- **Does not** add nodes, links or parameters, rewire data links or change expressions: those move the file's layout.
  The re-layout writer exists (the scratch reader's), so this is possible later; no new kinds of nodes ever (a node is a
  class of the game's code).
- **A content stage's tree** (`mod_ainb_tree`): a member of the copied actor's pack, its file name set to the tree's
  (`<word>_<id>.<kind>`), the changes made, put in the new pack as `AI/<word>_<id>.<kind>.ainb`.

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
