# The game's map data: where it is and how to read it

A study for the map editor (lighting data per map): what the game's own files say about each map, so that every placed
object is known by name, model and transform without the camera having seen it. Format facts only: field names,
layouts and counts. No game file, value or picture is in this page, and none belongs in the repository
([the rule](../CONTRIBUTING.md#the-rule-with-no-exceptions)).

Every statement carries where it comes from:

- **[F]** verified on the files of one install (program `0400486024DEC000`, update v131072), read in place and
  read-only with throwaway scripts that are not in the repository. A count is over the whole romfs unless it says
  otherwise.
- **[R]** read in the reference, [hookshot-mod-studio](https://github.com/moose-modder/hookshot-mod-studio) (GPL-3.0,
  commit `75b278c`): its README, `docs/plan.md`, `pipeline/README.md` and the readers under
  `crates/modstudio-formats` and `crates/modstudio-core`. Not checked here. Nothing of its code or text is copied.
- **[I]** inferred from the shape of the values in the files (a unit-length triple, a range): the layout is [F], the
  meaning is a reading of it and not confirmed against the game.
- **not verified** where neither was possible. [What is not known](#what-is-not-known) says what would settle each.

The reference covers the containers, textures, models and the path from an actor to its model. It does not cover the
placement lists, the lights or the environment: those sections are [F] or [I] throughout.

## 1. Where the files are

Longshot never copies the game: the built game folder holds the dump's `romfs` unpacked (`<game folder>/romfs`, 50
top-level folders), and the host is started with it (`--romfs`, `hos_romfs_dir` in `host/nn_fs.c`). [F] A base made
by `scripts/dev_packs.py` is built from the same folders and its runtimes hard-link the base's `romfs`
([development guide](development.md#testing-a-change-against-a-base)).
A mod's `mods/<name>/romfs/...` replaces single files of it ([mods](mods.md)); a reader that wants what the game
loaded resolves a path the way `host_path` in `host/nn_fs.c` does: `hos_mods_romfs` first, then the romfs folder.

What makes up a map (a *scene* below; 80 of them) [F]:

| What | Files | Count |
|---|---|---|
| Scene settings | `Banc/GameBancParam/<Scene>.game__banc__GameBancParam.bgyml` | 80 |
| Placement lists | `Banc/<Location>/<Scene>_Static.bcett.byml.zs` and `..._Dynamic.bcett.byml.zs` | 160 (80 pairs, 33 location folders) |
| Tables keyed by scene name | `Banc/BancBasedResource/*.byml.zs` (start positions, areas, map parameters) | 7 |
| Actors (what a placement names) | `Pack/Actor/<Actor>.pack.zs` | 8,373 |
| Models | `Model/<Project>.<Model>.bfres.zs`; animations `Model/<Project>.anim.bfres.zs`; 5 `.bfres.mc` | 6,464; 1,427; 5 |
| Textures | `Tex/<name>.bntx.zs` | 20,667 |
| Shared model strings | `Shader/ExternalBinaryString.bfres.zs` | 1 |
| Collision | `Phive/StaticCompoundBody/<Location or Scene>/<Scene>[_X#_Z#].Nin_Ounce_NVN2.bphsc.zs`; shapes `Phive/Shape/...bphsh.zs` | 1,772; 5,877 |
| Navigation | `Phive/NavMesh/<Scene>...bphnm.zs`, `Phive/StitchedNavMesh/<Scene>/X#_Z#...` | 78; 768 |
| Terrain | `TerrainArc/<Location>[_#]/#.hght`, `.mate`, `[adult.\|child.]bake_ao.extm`, `bake_gi.extm` | 51,261 |
| Baked lighting | `Bake/Light/<Scene>.bklight.zs`, `Bake/Scene/<Scene>_G...bkres.zs`, `Bake/Probe/Scene/<Scene>/...` | 80; 2,037; 9,834 |
| Light placement per scene | `System/GameGraphics/LocationalLightScenePlacement/*.bgyml` and the settings it names | 47 |
| Lights on actors | `System/GameGraphics/LocationalLightRig*Setting/*.bgyml` | 200 |
| Environment | `gsys/EnvSetParam`, `agl/*Param`, `WorldMgr/WorldParam`, `Pack/EnvPalette.pack.zs`, `Env/*.genvb.zs` | see [5](#5-lighting-the-games-artists-authored) |
| Fog volumes | `System/GameGraphics/VolumeFogAreaParam/*.bgyml` | 188 |
| Occlusion | `PreComputedCulling/<Scene>/Boxes.bbox.zs`, `PreComputedCulling/RuntimeId/*.bcul.zs` | 51; 35,313 |

A scene's name is `<Location>`, `<Location>_Adult`, `<Location>_Child` or `<Location>_Adult_Alternative`, or a
one-off stage name; its lists sit in the location's folder. [F] `GameBancParam.Banc.Main` is
`Work/Banc/Scene/<Location>/<Scene>.bcett.json`, the name the game's sources had, and both lists of the scene repeat
it as their `FilePath` (160 of 160). [F] Its `<Location>` is the folder of the scene's lists: for all 80 scenes the
lists named `<Scene>_Static` and `<Scene>_Dynamic` are in `Banc/<Location>/` (`host/oot_banc.c` found both for 80 of 80),
and `Banc.Main` can be a parent's: a child scene need not carry its own. `WorldAabbMin` and `WorldAabbMax` are
dictionaries of `X`, `Y`, `Z` (whole numbers in some files, floats in others), present in all 80 once `$parent` is
resolved. [F]

## 2. Containers

### zstd frames (`.zs`)

- One zstd frame per file. Every `.zs` in the romfs states its decompressed size in the frame header and has no
  content checksum. [F] A frame the game is to load must state its size. [R]
- The dictionaries are in `Pack/ZsDic.pack.zs`: a frame made without a dictionary, holding a SARC of four files of
  131,072 bytes each. A frame names its dictionary by the zstd dictionary id in its header. [F]

  | Dictionary | Id | Used by |
  |---|---|---|
  | `zs.zsdic` | 1 | everything not named below |
  | `bkprb.zsdic` | 2 | `Bake/Probe/.../*.bkprb.zs` |
  | `bcett.byml.zsdic` | 3 | the placement lists |
  | `pack.zsdic` | 4 | `Pack/*.pack.zs`, `Pack/Actor/*.pack.zs` |
  | none | | `Tex/*.bntx.zs`, `UI/*.bntx.zs`, `RSDB/*`, `PreComputedCulling/*.bcul.zs`, the sound archives (`.bars.zs`), three tables under `System`, `ZsDic.pack.zs` |

- The loose `.bgyml` files are not compressed. [F]

### SARC (`.pack`, `.sarc`, `.bkres`, `.genvb`, the dictionary pack)

Little-endian. A 0x14-byte header (`SARC`, header size u16 at 4, byte-order mark `0xFEFF` at 6, the start of the file
data u32 at 0x0C), then `SFAT` (count u16 at +6, hash multiplier u32 at +8, `0x65`), then one 16-byte node per file
(name hash u32, attributes u32, data start u32, data end u32, both from the start of the file data), then `SFNT`
(8-byte header) with the zero-terminated names, each padded to 4 bytes. A node's name is at `(attributes & 0xFFFF) * 4`
in the names when `attributes >> 24` is set. [F] (every pack read this way: all 8,373 actor packs name all 148,314 of
their files). The name hash is `h = h * 0x65 + byte` over the name, and the nodes are sorted by it. [R]

### BYML (`.byml`, `.bgyml`, `.bcett.byml`)

Every `.bgyml` and placement list read is `YB`, version 7, little-endian. [F] Two big-endian ones exist (`BY`, version
7): `GameData/*.byml.zs` and the `bkdat.byaml` inside each `Bake/Scene/*.bkres.zs`. [F]

Header: `YB`, version u16, then three u32 offsets: the key table, the string table, the root. A string table is the
byte `0xC2`, a count (u24), `count + 1` u32 offsets from the table's start, then the zero-terminated strings. A
container is a type byte and a count (u24):

- array `0xC0`: one type byte per element, padded to 4, then one u32 per element;
- dictionary `0xC1`: per entry the key's index in the key table (u24), the value's type (u8), the value (u32);
- hash maps `0x20` (u32 hashes) and `0x21` (u64): per entry the hash and a u32 value, then one type byte per entry. [R]

The u32 is the value itself for a string `0xA0` (its index in the string table), bool `0xD0`, s32 `0xD1`, f32 `0xD2`
and u32 `0xD3`; it is an offset for s64 `0xD4`, u64 `0xD5`, f64 `0xD6`, binary data `0xA1`/`0xA2` and containers;
`0xFF` is null. [F] for the types the map data uses: dictionaries, arrays, strings, bool, s32, f32, u32 and u64; the
rest [R].

Three conventions of the parameter files [F]:

- **`$parent`.** A file may name another of its kind, `Work/<folder>/<name>.<type>.gyml`, and leaves out what it
  takes from it. In the romfs that is `<folder>/<name>.<type>.bgyml` (drop `Work/`, `.gyml` becomes `.bgyml`); in a
  pack it is in the same pack (3,620 of 3,620 actor parents). 44 of the 80 scene settings have one. A reader resolves
  the chain key by key, and **dictionaries merge, they do not replace**: a child that has a `Components` dictionary with
  `LODRef` alone still has its parent's `Components.ModelInfoRef`. Read as a replacement, only 6,325 of the 7,457 placed
  actors reach a model instead of 6,589 ([4](#4-from-an-entry-to-its-model)). Arrays and single values replace. The value
  of a key is the nearest file's that has it whole (`host/oot_banc.c` looks up `Components.ModelInfoRef` and
  `WorldAabbMin.X` that way). [F]
- **References** are the same kind of path, with a leading `?` inside packs (`?Component/...bgyml`). [F+R]
- **Enumerations** are a u32: MurmurHash3 (x86, 32 bits, seed 0) of the value's name. Confirmed for `Point`, `Spot`,
  `Amplifier`, `Dynamic`, `Actor` and `InstanceID` in the light files. The game data's flags use the same hash
  (`state_murmur` in `host/oot_state_tap.c`).

## 3. The placement list

The root is a dictionary. Both lists have `Actors` (one static list has none) and `FilePath`. The static list also
has `AiGroups`, `Rails`, `FarDeleteGroups`, `SimultaneousGroups` (arrays of arrays of entry hashes), `PhiveHeader`
(`PlacementGroups`: groups that move together [I], with `GroupGUID`, `GroupID`, `Trans`, `Rot`, `Type`, `TypeData`)
and sometimes `PlgGdTable`. [F]

An entry of `Actors` [F] (counts over all 120,834 entries):

| Key | Type | In | What |
|---|---|---|---|
| `Gyaml` | string | all | the actor: `Pack/Actor/<Gyaml>.pack.zs` exists for all 7,457 distinct values |
| `Hash` | u64 | all | the entry's id: unique within a list; `Phive.Placement.ID` repeats it in every entry |
| `SRTHash` | u32 | all | 77,161 distinct values; its function is not verified |
| `Translate` | 3 f32 | 120,761 | position; left out in 73 entries (the origin [I]) |
| `Rotate` | 3 f32 | 103,380 | Euler angles in radians (never beyond pi); the order of the axes is not verified |
| `Scale` | 3 f32 | 35,729 | 12,143 of them not uniform |
| `Name` | string | 5,752 | an instance name; not unique (608 names repeat) |
| `Dynamic` | dictionary | 12,177 | the actor's own parameters by name: s32, f32, bool, string or 3 f32. 448 distinct keys in the static lists, 126 in the dynamic ones |
| `Presence` | dictionary | 2,793 | `FlagName` (a game data flag), `IsNegation`, `IsCheckLazy`: the entry exists while the flag says so [I] |
| `Links` | array | 3,741 (static only) | `Name` (the kind of link, 56 kinds, `Reference` most often), `Gyaml` (10 values), `Src` (this entry's hash), `Dst` (the hash of another entry of the same list: 12,176 of 12,176) |
| `Rails` | array | 346 (static only) | `Name`, `Gyaml`, `Dst`: the hash of an entry of the root's `Rails` |
| `Phive` | dictionary | all | `Placement.ID`; `Placement.GroupID`/`GroupGUID` for an entry in a moving group; `ConstraintLink` |
| `Bakeable` | bool | 64,853 | always true where present |
| `MoveRadius`, `ExtraCreateRadius` | f32 | 375; 65 | |
| `IsPhysicsStable`, `IsForceActive` | bool | 460; 8 | |

A rail (root `Rails`, static lists only) has `Hash`, `IsClosed`, optionally `Name`, `Gyaml` and `Dynamic`, and
`Points`: each with `Hash`, `Translate`, optionally `Rotate`, `Control0`/`Control1` (curve handles), `NextDistance`,
`PrevDistance`, `Connections` (`RailHash`, `RailPointIndex`). An `AiGroups` entry has `Hash`, `Logic` and
`References` (`Id`, `Path`, `Reference`: an entry's hash in 13,709 of 14,834; the others carry a `Logic` of their
own). [F]

**Conditions.** There is no layer field. The age is the scene itself (`_Adult` and `_Child` are two scenes with two
pairs of lists; 221 hashes occur in more than one list, always in variants of one location); a story state is the
entry's `Presence` flag, or an `_Alternative` scene (the scene settings carry an `AlternativeGameData` flag name). No
time-of-day field was found on an entry: some actors' own parameters name it (`..._Nocturnal`). [F]

**Static against dynamic.** The split is not scenery against actors. The static lists hold what other entries refer
to or what has logic: areas, anchors, enemies, characters, switches, and 8,407 `Land_` pieces; only they have links,
rails and groups. The dynamic lists hold entries nothing links to: 78,095 of their 87,863 are `Land_` scenery
pieces, the rest objects, effect locators (`EftLoc_`), trees and start positions. 274 actor types occur in both.
What the two names mean to the game when it loads is not verified. [F]

**Sizes.** [F]

| | Smallest | Median | Largest | All scenes |
|---|---|---|---|---|
| Static list | 0 | 295 | 2,052 | 32,971 |
| Dynamic list | 2 | 933 | 4,223 | 87,863 |
| A scene, both | 4 | 1,468 | 6,236 | 120,834 (120,598 distinct hashes) |

The lists are not everything a scene draws: the terrain is in `TerrainArc`, foliage in the files
`GameBancParam.FoliageScene` names, and 916 of the 8,373 actor packs are never placed [F], so those actors, if used,
are made at run time (drops, what a spawner or an event creates: not verified which).

## 4. From an entry to its model

1. `Gyaml` names the pack `Pack/Actor/<Gyaml>.pack.zs`, a SARC of parameter files. [F]
2. `Actor/<Gyaml>.engine__actor__ActorParam.bgyml` is in it (8,373 of 8,373), often with its parents' files beside
   it. Its `Components` dictionary names the actor's parts, 120 kinds; `ModelInfoRef` is the model's. [F]
3. `ModelInfoRef` is `?Component/ModelInfo/<x>.engine__component__ModelInfo.bgyml`; with `$parent` resolved it gives
   `ModelProjectName` and `FmdbName` (also `SubModels[]` with the same two keys, `ModelVariationAnims[]`,
   `BoneNameForRepresentativeBone`). [F+R]
4. The model is `Model/<ModelProjectName>.<FmdbName>.bfres.zs`. [F+R] Of the 7,457 placed actor types, 6,589 lead to
   a file that exists (6,024 distinct models), 613 have no `ModelInfoRef` (areas, anchors, effect locators, sound),
   254 have a model info without an `FmdbName` (59 of them name a model info that is not in the pack) and 1 has an
   `FmdbName` and an empty `ModelProjectName`, so the file it names, `Model/.<name>.bfres.zs`, is not there. (Counted with
   the dictionaries of `$parent` chains merged: [2](#byml-byml-bgyml-bcettbyml).) `FmdbName` equals the actor's name for 5,691 of them: it must be read, not assumed.
5. Other parts of the same pack that matter later: `PhysicsRef` (collision shapes, `Phive/ShapeParam`), `LODRef`,
   `ModelBindRef`, `ELinkRef` (effects), `LocalDepthShadowRef`. [F] (names only)

### The model file (BFRES)

All 6,464 model files are version 10.4, little-endian, with one model each. [F] The layout below is the reference's
[R]; reading the files with it gave every name, every dictionary equal to its array and every sub-structure's magic
where the offsets say, for all 6,464 files, which is what [F] means in this section. A field marked (R) inside an
[F] item was not read there. The meshlets' own data (896 shapes [F], nearly all `Land_` [R]) and `.bfres.mc` were not
read; what the counts, bounds, skeleton and materials hold was, with the reader `host/oot_model.c`, over all 6,464 files:
[reading a model](#reading-a-model-shapes-bounds-skeleton-materials). The vertex and index data were read later, with
`host/oot_model_mesh.c`: [the model's vertex and index data](#the-models-vertex-and-index-data).

- **Header** `FRES`: version u32 at 0x08, byte-order mark at 0x0C, the file's name at 0x20
  (`<Project>.<Model>`, as the file is called: 6,464 of 6,464), the model array at 0x28 and its count (u16) at 0xDC,
  the buffer info at 0xB0 with the GPU data's offset at +8 of it (R), flags (u8) at 0xEE: bit 1 names may be ids, bit
  2 this file is the string table, bit 3 the GPU data is outside the file (R). [F]
- **Strings.** A name is a u64 field: 0 is empty; otherwise an offset to a u16 length and the bytes; or, in a file
  with flag bit 1 (6,406 files), a value at or beyond the file's size is an id into
  `Shader/ExternalBinaryString.bfres.zs`. That file (flag bit 2) has its u64 id array at 0xB8 and a dictionary of the
  454 strings at 0xC0. [F]
- **Dictionary**: count (s32) at +4, then 16-byte nodes from +8, a root first; node `i + 1` holds the name of element
  `i` at +8. [F]
- **Model** `FMDL` (0x78 bytes): name at +0x08 (the `<Model>` of the file's name: 6,464 of 6,464), skeleton at
  +0x18, vertex buffers at +0x20 (R), shapes at +0x28, materials at +0x38, the material dictionary at +0x40; counts
  (u16) at +0x68 vertex buffers, +0x6A shapes, +0x6C materials. [F]
- **Skeleton** `FSKL`: flags at +0x04 (`& 0x7000 == 0x1000`: rotations are Euler angles (R), 6,461 files; else
  quaternions), the bone dictionary at +0x08, the bone array at +0x10, the matrix-to-bone list at +0x18, the
  inverse matrices at +0x20 (both [F], see [below](#reading-a-model-shapes-bounds-skeleton-materials)), counts (u16) at +0x38 bones, +0x3A smooth matrices, +0x3C rigid matrices. [F]
- **Bone** (0x58 bytes): name at +0x00, parent (s16, -1 none) at +0x22, smooth and rigid matrix index (s16) at +0x24
  and +0x26, flags at +0x2C, scale 3 f32 at +0x30, rotation 4 f32 at +0x3C, translation 3 f32 at +0x4C. The bones'
  order is the array's, and the dictionary's is the same. [F] 5,675 models have a single bone; the most is 757.
- **Shape** `FSHP` (0x60 bytes): flags at +0x04 (bit 4: meshlets), name at +0x08, material index (u16) at +0x52, bone
  at +0x54, vertex buffer at +0x56, skin bone count at +0x58, influences per vertex (u8) at +0x5A, level-of-detail
  count (u8) at +0x5B. [F] 23,418 shapes; 20,558 are not skinned.
- **Material** `FMAT` (0xB0 bytes): name at +0x08, shader info at +0x10, the texture name array at +0x20 and its
  count (u8) at +0xA3, the sampler dictionary at +0x38, render info data, counts and offsets at +0x40, +0x48, +0x50,
  the parameter values at +0x58. Sampler `i` goes with texture `i`. [F] 21,515 materials.
- **Shader info**: its first u64 points to the shader's description: archive name at +0x00, shading model at +0x08,
  the render info list at +0x10 (16-byte entries: name, type u8 at +8: 0 s32, 1 f32, 2 string) with its count (u16)
  at +0x48, the parameter list at +0x20 (24-byte entries: name at +8, the value's offset u16 at +16, its type u16 at
  +18) with its count at +0x4A. Parameter types 12 to 15 are 1 to 4 floats (R). [F] 21,492 materials use archive
  `Model`, shading model `model`.

### Materials: textures and emission

- A texture name is the file `Tex/<name>.bntx.zs`: 17,765 of the 18,247 names materials use. [F] The 482 others
  were not followed up (numbered files `Tex/<name>.<n>.bntx.zs` exist, 443 of them). Textures are for the console's
  GPU layout; decoding is [R].
- **Samplers** [F] (uses over all materials; 67 names): `_a0` 19,878 (colour [R]), `_n0` 20,406, `_rgh0` 14,832,
  `_mt0` 3,245, `_ao0` 2,074, and the emission ones: `_ec0` 1,142, `_ec1` 60, `_em0` 371, `_em1` 18, `_e0` 341, `_e1`
  101. `_ec` is an emission colour texture [R]; `_em` and `_e` read as emission by their names, and the materials that have any of them
  have `ns_enable_emission` in 98% of 1,820 cases ([below](#shader-options-and-emission)). 992
  models have a material with one of them. `bake0`/`bake1` (13,373 each) name placeholder textures in the 250 models
  looked at, not per-model files: where the baked lighting is bound at run time is not verified.
- **Parameters by name** [F]: `ns_emission_intensity` (float), `p_bake_emission_intensity` (float),
  `p_bake_emission_single_color` (4 floats), `p_gohst_edge_emission_color` (4 floats), `p_warp_emission_color0`
  (4 floats), `p_warp_emission_intensity` (float); also `gsys_bake_st0`/`gsys_bake_st1` (4 floats: the bake texture's
  placement [I]), `p_chara_light_scale`, and the generic `ns_param_scalar0..7`, `ns_param_color0..5` [R]. Every
  material of the main shader carries the same 129 parameters, so a parameter being there says nothing: its value
  and the emission samplers do. The materials' shader options are read: [below](#shader-options-and-emission).
- **Render info by name** [F]: `gsys_render_state_mode`, `gsys_alpha_test_*`, `gsys_render_state_display_face`,
  `gsys_env_obj_set`, `gsys_static_depth_shadow`, `gsys_dynamic_depth_shadow`, `gsys_bake_texel_param`,
  `r_disable_bake_texture`, `r_nbake_cast_ao`, `gsys_cube_map`.

### Reading a model: shapes, bounds, skeleton, materials

What `host/oot_model.c` reads, all [F] (a throwaway run loaded all 6,464 files without a failure, with the sanitizer; the
counts are over those files). Nothing here is from the reference's text except where marked [R] or [I].

**Container and names.** Bytes 8 to 0x0B are `00 04 0A 00` and 0x0C to 0x0D `FF FE` in every file (the major version is the
byte at 10). The flags byte at 0xEE is 2 in 6,406 files, which are those with at least one shape and one material, and 0 in
the other 58, which have neither. Only a file with flag 2 has names as ids: a name field that is at or beyond the file's
size is the id of a string in `Shader/ExternalBinaryString.bfres.zs`: its u64 ids (454, ascending) at +0xB8, its dictionary
at +0xC0 with the string of id `i` at node `i + 1`, +8 (a u16 length and bytes in that file). Every name of the 6,406 files
resolves. The model count at +0xDC is 1 in all.

**Vertex buffer** `FVTX` (0x58 bytes each, the array at FMDL +0x20): the vertex count is a u32 at +0x50; the size of the
buffer is the first u32 of what +0x30 points to and its stride the first u32 of what +0x38 points to; count times stride is
the size in 22,522 of 22,522 buffers. The 896 meshlet shapes name a slot that is all zero (no `FVTX`: their vertices are in
the meshlets), so a vertex count is not known for them here.

**Shape** `FSHP`, the fields beyond those above: mesh array at +0x18 (0x38 bytes per level of detail), skin list at +0x20,
bounding boxes at +0x38, bounding spheres at +0x40, skin bone count (u16) at +0x58, influences per vertex (u8) at +0x5A (0:
not skinned, 20,558 shapes; 1: rigid, 1,017 shapes; 2 to 8: smooth, 1,843), level-of-detail count (u8) at
+0x5B (0 for a meshlet shape; most 10). A mesh: index count (u32) at +0x2C, sub-mesh count (u32) at +0x34. Level 0 has not
the most indices in every shape (168 of 4,354 in a one-in-five sample), so its count is not a bound for the others.

**Bounds (what the file stores).** There is no bound for the model as a whole: neither `FMDL` nor `FSKL` has one. Each
shape has two arrays, and none of the 23,418 shapes lacks either:

- *Boxes* at +0x38, 24 bytes each: centre (3 f32) and half size (3 f32). For each level of detail, in order, one box for each
  of its sub-meshes and then one for the whole mesh, so the count is the sum of (sub-meshes + 1); the array ends where the
  sphere array begins. The whole-mesh box is the union of the sub-mesh boxes (within 0.1%) in all 4,354 shapes of a
  one-in-five sample. A meshlet shape has one box.
- *Spheres* at +0x40, 16 bytes each: centre and radius (4 f32). One for each skin bone, and one when the shape is not
  skinned (the radius is not zero in 22,522 of 22,522 shapes that are not meshlets). A meshlet shape has one, right after its
  box. It is not made from the box: its centre is the box's in 297 of 3,824 unskinned shapes of the sample, and its radius is
  smaller than the box's half diagonal in 3,335, equal in 358 and larger in 131 (what it covers is not verified [I]).
- *Space.* An unskinned shape's vertices, and so its bounds, are in the space of the bone at +0x54: of 80 such shapes in a
  sample, on bones whose rest position is more than 5 units from the origin, 79 have a box centre nearer to the origin than to
  that position (a box in the model's space would lie around the bone). A skinned shape's bounds are in the model's space
  at rest (12 of 12 one-influence shapes on such bones; smooth ones not tested). A bound of the whole model is therefore the
  union of each shape's level-0 whole-mesh box, an unskinned shape's moved by its bone's rest pose ([I] for the union;
  the transform is [F] by the next item). No vertex position is needed: every shape has a box.

**Skeleton.** The rotation mode is `flags & 0x7000`: 0x1000 (Euler angles: 6,461 files) or 0 (quaternions: 3 files);
nothing else occurs. The bone flags carry more (the skeleton's 0x1100, 0x1200, 0x1280 and 0x0100 are different scale
modes [I]): the pose below ignores them and still matches. A bone's matrix is `[R·S | t]`: the columns of the rotation
scaled by the bone's scale, then its translation; the Euler rotation is `Rz·Ry·Rx` (angles x, y, z at +0x3C, +0x40, +0x44;
the fourth value is unused), a quaternion is x, y, z, w; and a bone's rest pose in the model's space is its parent's times
its own. **Check:** the inverse matrices at FSKL +0x20, 3x4 floats row by row (48 bytes), one for each smooth matrix, times
the bone's pose is the identity (within 0.01) for 37,781 of 37,781 smooth matrices of all the files. A parent always comes
before its children in the array (a third of the files looked at).

**The matrix palette.** FSKL +0x18 is a list of u16, `smooth + rigid` entries long: entry `k` is the bone whose matrix is
number `k`. The smooth matrices come first (`k < smooth`: the bone's smooth index at +0x24 is `k`), the rigid ones after
(the bone's rigid index at +0x26 is `k` itself, not counted from zero: a bone with 44 smooth matrices before it has rigid
index 44). That holds for 40,321 of 40,321 entries of the 624 models that have a palette; the other 5,840 have none (no
skinned shape) and 5,675 of all models have one bone. A shape's skin list (+0x20, `skin bone count` entries of u16) is a list
of **bone indices**, not palette positions: all are below the bone count and ascending (2,860 of 2,860 shapes), every one
has a smooth or a rigid index, and in each one-influence shape every one has a rigid index. A vertex's own bone indices
(the `_i0` attribute: not read) therefore index this list [I]; the matrix a bone has in a draw is the palette entry at its
smooth index (smooth skinning) or rigid index (one influence). Whether the game uploads the whole palette or a shape's own
bones, and in which order, is not verified.

### The model's vertex and index data

What `host/oot_model_mesh.c` reads, written from the structure the files show and checked on them (all [F] unless marked): the
self-check `scripts/model_mesh_check.py` reads every shape of all 6,464 files and prints counts only. The layout was first
learned from the public description of the format (the reference above); what is written here is what the files confirmed.

**Where the data is.** The container header's u64 at 0xB0 points to a small record whose u64 at +8 is the start of the GPU data;
it lies inside the file in all 6,464 files, and every vertex or index offset below is counted from it.

**Vertex buffer** `FVTX` (0x58 bytes, see above for the vertex count at +0x50, the sizes at +0x30 and the strides at +0x38):
- attributes: a u64 offset at +0x08 to the attribute records, their count (u8) at +0x4C, the buffer count (u8) at +0x4D (1 in
  all 22,522 buffers: every attribute is in the one buffer, and the reader refuses an attribute that names another);
- the data offset (u32) at +0x48, from the GPU data's start; the buffer holds `vertex count x stride` bytes (never fewer than
  the size at +0x30: checked);
- an **attribute record** is 0x10 bytes: the name (a u64 like any name: inline in all 22,522 buffers, never an id), the format
  (u32) at +0x08, the byte offset in the vertex (u16) at +0x0C, the buffer (u16) at +0x0E.
- Attribute names met: `_p0` position (in all 22,522), `_n0` normal, `_t0` tangent, `_u0` to `_u2` texture coordinates,
  `_c0`, `_c1` colours, `bake` the baked-light coordinates, and for skinned shapes `_i0`, `_i1` (the bone indices) and `_w0`,
  `_w1` (the weights).
- A **format** is a u32 that reads `channels << 8 | type`: the channels' layout in the high byte (0x15 four 16-bit values,
  0x18 three 32-bit, 0x19 four 32-bit, 0x0B four 8-bit, 0x0E three 10-bit and two, 0x12 two 16-bit, 0x09 two 8-bit, 0x02 one
  8-bit, 0x0A one 16-bit, 0x17 two 32-bit), the type in the low byte (1 unsigned normalised, 2 signed normalised, 3 unsigned
  integer, 5 float). The **position** formats met (shapes): `0x1505` four half floats (the fourth is 1) in 20,158 and
  `0x1805` three 32-bit floats in 2,364; nothing else. The reader also decodes `0x1905` (four floats), the 16- and 8-bit
  normalised ones (`0x1501`, `0x1502`, `0x0B01`, `0x0B02`) and the 10-bit ones (`0x0E01`, `0x0E02`: three 10-bit fields in a
  32-bit word, the first in the low bits, over 1023 or, signed, over 511), by their definition and on invented data only
  [I]: a normalised position is then a fraction of 1, with no scale of its own (none occurs). Other formats seen, for the
  record: `_n0` and `_t0` `0x0E02` (22,500 and 21,837 buffers), `_u0` `0x1201`, `0x1202`, `0x1205`, `0x1705` and `0x0901`,
  `bake` `0x1201` (13,252) and `0x0901`, `_c0` `0x0B01` (7,607) and `0x1505`, `_i0` `0x0B03`, `0x0203`, `0x0903`, `0x1503`,
  `0x0A03` and `0x1203` (integers), `_w0` `0x0B01` (1,499) and `0x0901` (344) (unsigned normalised: a vertex's four
  weights sum to 1 in the buffers read).
- A half float has 11 significant bits, so a position at 70 units is stored in steps of 0.03; the bounds the file stores for
  the shape were made from the exact values, and differ from the decoded positions by up to one step (0.38 at the largest
  coordinates: the check's tolerance is a step at the largest coordinate).

**Mesh** (one for each level of detail, 0x38 bytes at the shape's +0x18, level `l` at `+ 0x38 * l`), the fields beyond the
index count (+0x2C) and the sub-mesh count (+0x34) that the facts reader keeps: the index data's offset (u32, from the GPU
data's start) at +0x20, the primitive type (u32) at +0x24, the index format (u32) at +0x28, the first vertex (u32) at +0x30.
- The primitive type is **3 in all 165,612 meshes** (a triangle list); the reader refuses any other and names it. No strip,
  fan or line occurs.
- The index format is 1 (16-bit) in 165,405 meshes and 2 (32-bit) in 207; 0 (8-bit) is not met and is read by definition.
- A vertex of a triangle is `index + first vertex` into the shape's vertex buffer; the first vertex is not 0 in 143,090 meshes
  (the shapes share a buffer, and so do the levels of detail of one shape: a level uses part of it), so it matters. Every
  index of every level of detail of all 22,522 shapes is within the buffer (0 out of range).
- The index data of a level is `index count x width` bytes at the offset; 3 divides the count in all.

**Which space the positions are in.** Checked by the shape's own box (the whole-mesh box of level 0), which `host/oot_model.c`
reads, against the bounds of the positions the level 0 triangles use (the `local_min` and `local_max` of `ModelMesh`):
- **not skinned** (influences 0): 19,662 of 19,662 match, to within the half-float step (the worst is 0.4 of the tolerance).
  The positions are in the space of the bone at the shape's +0x54, and `ModelMesh.pos` has that bone's rest pose applied
  (`model_bone(...)->world`); the result lies inside the box moved by the same pose in 19,662 of 19,662.
- **one influence**: 1,017 of 1,017 match with no pose applied: the stored positions are in the model's space already, and
  that is what the reader returns, whatever the bone says.
- **several influences** (smooth, 1,843 shapes): the positions are returned as stored, and **the shape's box does not describe
  them**: 13 of 1,843 equal it, the others differ by anything from centimetres to the size of the model. What was found:
  a smooth shape's box is the union, over the bones of its skin list, of boxes each made *in that bone's own space*, from the
  vertices that have a weight on that bone: in two shapes that were taken apart (one with 3 bones, one with 7) the box was
  reproduced to the millimetre from the stored positions by `inverse rest pose of the bone x position` for each bone, which
  also shows that the stored positions are in the model's space at rest. The same rule explains 167 of the 1,843 and not the
  others (a shape's bone with no vertex weighted to it still seems to add a box of its own). It is [I] beyond those, and
  nothing in the editor depends on it: the smooth shapes are the characters and the animals, not the buildings.
  The skin indices `_i0`/`_i1` index the shape's skin list (the bones it names, above), not the palette, in the shapes that fit
  the rule.
- A **posed** (animated) skinned shape is not what the reader returns: it has the rest pose only. A person pointing at a
  character in the game will see the posed one; the mesh is where the character stands in its bind pose.
- 896 shapes are **meshlet** shapes (no vertex buffer): [below](#meshlet-shapes). All 23,418 shapes of the game's files read; there is no refusal.

**Damaged or odd data the reader meets in the files.** Degenerate triangles are in the files: 145,816 of 42,356,745 level 0
triangles (0.34%) have a repeated index or no area; 371 shapes have more than 1% of them. A level 0 mesh's positions use
the vertices its triangles name, in the order of their first use (the buffer is shared, so the rest are not the shape's). A position that is not a number, or beyond 1e7 units (1e9 after the bone's pose), is a damaged file and is refused.

**Connected pieces** (the shape's surfaces). Triangles that share a vertex position form a piece (positions within 0.5 mm
count as the same: a texture or normal seam splits a vertex in two with the same position, and it must not split a pane). Over
the 22,522 level 0 meshes: 7,123 shapes are one piece, 9,004 have 2 to 10, 6,395 have more, the most is 6,619, and 512,187 pieces
in all. For the 3,395 shapes whose material has emission facts (an emission sampler or `ns_enable_emission`): 1,577 one piece,
1,141 with 2 to 10 and 677 with more (the most 3,024). Where this is not what a person means by one surface: panes modelled as
one mesh with their frame are one piece with it; one pane built of several parts (a grid of muntins, a bevel) is several; a
piece can be a whole wall or a whole floor (a shape that is one connected mesh); and a surface that two shapes draw together
(a pane of one shape in a frame of another) is two. A piece is named by its centre in millimetres and its triangle count
(`ModelPieceName`), which survives a reload of the same file and not a changed mesh.

**Surfaces as a tree** (shape names, over all 6,406 models with shapes, 23,418 shapes; counted with `model_node_groups_of`). A shape is
named `<node>__<material name>`: 23,389 (99.88%) split that way with the suffix equal to the shape's own material; 27 have no
`__<material>` (the name is a plain word, "Foliage") and 2 are the material's name alone. The node is the modelling tool's node name:
21,603 distinct nodes for 23,418 shapes; 1,285 nodes (5.9%) have 2 or more shapes (the sub-object with several materials), in 883 models;
20,318 have one. 3,474 models have only one node. 6,911 of the nodes (32%, 7,849 shapes) are the tool's defaults (`polySurface<n>`,
`pCube<n>`, `Mesh_<n>`, `ModelParts<n>`, `LoadGeo<n>_<m>`, `Displaced_Model_<n>`, `low<n>`, `group<n>_..._pPlane<n>`, `owl_geometry_...generator...`),
and 1,537 models have no meaningful node at all. A "flattened group path" has no separator: 357 shapes contain `group<digits>`
markers, 64 of them two or more, joined by the same `_` as the words, so the levels cannot be split back reliably (not attempted).
**Bones**: 734 models have more than one bone, and in 148 of them (2.3% of all models) shapes hang on more than one bone; 88.5% of the
bones that carry shapes are roots, the deepest is 20; a bone's name appears in the shape's node in 246 of 4,282 shapes of the multi-bone
models. The bone tree is the skeleton of characters and animals, not a grouping of a building's surfaces. **Emission shapes** (3,461): 2,844
are alone under their node, 617 have a sibling of another material (a pane with its frame); 991 sit in a generic node (672 alone).
The editor's tree for one placed object is therefore: object, then sub-object (node name, `ModelNodeGroups`), then surface (one shape, its
material), then piece. Skip the bone level (show it only where shapes sit on two bones or more). Collapse a node with one shape into
its surface (20,318 of 21,603 do); show a generic node as "part <n>" with its material names, not as its tool name; and where a model has
a single node, start at the surfaces. `model_shape_node`, `model_node_is_generic` and `model_node_groups(_of)` in `host/oot_model_mesh.h`
do the splitting and the deterministic grouping (nodes in byte order, a group's shapes ascending).

**Filtering: what the data can tell** (counts over all 6,464 models and the 80 scenes; `host/oot_model_class.h`).
*Surfaces never seen in the picture.* Two render-info flags say a surface is drawn into the shadow maps only:
`gsys_dynamic_depth_shadow_only` = 1 (81 materials) and `gsys_static_depth_shadow_only` = 1 (8; none has both): 89 materials, 98 shapes,
87 models, and the names agree (`Mt_BakeShadowProxy_Outer`, `Mt_ShadowProxy`, `Mt_shadow`, `Mt_LightLeak`; 29 of the 31 materials
named `*Proxy*` and 56 of the 61 that look like those names carry the flag). Judged "not drawn" by the flag's name, not by a test in the game
[I]. `gsys_cube_map_only` = 1 (12 materials, 13 shapes, 12 models) says drawn only when the environment map is captured. Together 111 shapes
(0.5%) in 95 models; 14 models have nothing else (their placed objects: 468 entries in all scenes). Not recognisable: collision geometry
(it is not in the model files: `PhysicsRef`), occluders, helper meshes: no material or shape name says collision, hidden, invisible or
occluder (0 of 21,515); no shape flag exists beyond meshlets; the name `shadow` alone is no mark (the Shadow Temple and `Mt_EyeShadow` carry it:
865 materials, 89 flagged). *Material classes* (`model_material_class`, first rule that holds; materials / shapes / models): shadow-only 89 / 98 / 87,
capture-only 12 / 13 / 12, special (a shader archive other than `Model`: terrain, foliage) 23 / 25 / 16, water (option `o_water_type` or
`o_water_volume`, or `gsys_pass` `xlu_water`) 420 / 420 / 212, decal (`gsys_pass` `seal`: cracks, wrinkles, trim) 376 / 441 / 303,
translucent (the blend class) 526 / 541 / 350, cut-out 1,815 / 2,092 / 1,002, solid 18,254 / 19,788 / 5,927. Emission is a property, not a class:
3,229 materials, 3,461 shapes (of which 343 are water, 417 translucent, 585 cut-out, 42 decals), so "emissive" alone is not "a light".
*Placed objects* (120,834 entries, 160 actor-name prefixes; `model_object_class`, rules are naming guesses): scenery (`Land_` with a model)
85,613 (70.9%, median 928 a scene), props 8,005 (6.6%), enemies 1,437, characters 1,015, and the ones without a model, 24,764 entries (20.5%,
868 actor types; 18,888 in the static lists): areas 12,394 (10.3%), anchors 6,718, effect locators 1,929, logic 1,600, events 1,324, cameras 414,
sounds 385. 45 entries have a model with no shape. The list does not decide a class (274 types are in both). *Recommendation*: switches for
the surface classes above, **off by default: shadow-only and capture-only** (111 shapes; a scene with one is rare: median 0 of 1,468
objects, 1,582 in all); decals, water, translucent, cut-out are drawn things and stay on, with switches; for objects, **off by default
the classes with no model** (areas, anchors, events, cameras, sounds, effects, logic: 20.5%), as they have no surface to point at. Wishes the
data does not support: "collision" or "occluder" geometry, telling a shadow stand-in *object* from a prop other than by all its surfaces being
shadow-only (468 entries), anything about whether the game hides an object at run time (`Presence` flags, scripts), and a size class that
is not a guess (a model's size is known, a placement's scale is, and a person's "small" is not).

**Meshlet shapes** (896 shapes in 779 models, every shape of those models; 683 `Land_`, 88 `Obj_`, 4 cube maps, 3 armour, 1 `Npc_`:
cliffs, cave and room walls, outer ground, gates, a mountain; placed 5,771 times in 76 of the 80 scenes, 4.8% of all entries). The shape's
flags have bit 4, its vertex buffer is an empty slot, and the record at +0x18 is not a list of meshes but a meshlet record: the buffer's
description (a u32 size) at +0x10, the buffer's place (a u64 offset from the GPU data) at +0x18, the triangle count and the meshlet count of each level
of detail at +0x20 and +0x28, 64 and 124 (the most vertices and triangles of a meshlet) at +0x3C and +0x40, the number of buffers (1 in all) at +0x44
and of levels of detail (3 in the files looked at) at +0x45. The buffer starts with a 0x54-byte header: the origin (3 floats, equal to the
shape's box minimum in all 64 shapes compared), the step (a float, 0.0005), flags (u32: 0x40 tangents, 0x400 and 0x800 a colour set each, 0x2000 and
0x10000 a texture coordinate set each beyond the first), then 16 running totals of meshlets, one for each level (the last repeated): level 0, the finest,
is the first `total[0]` meshlets, level `l` those from `total[l-1]` to `total[l]`. The meshlet records follow, `40 + 8 per coordinate set beyond the first +
8 per colour set` bytes each. In a record (u32 words): words 0 to 2 hold three 21-bit steps from the origin (x in the low bits, then y, then z; the
rest of the field is the meshlet's extent, not read); word 4 the triangle count in bits 16 to 23 and the vertex count in 24 to 31; word 5 the byte offset of the
meshlet's bits from the end of the header in bits 4 to 31 (and the normals' width less 6 in the low four); word 6 the bits of one vertex in bits 0 to 8 and the widths of
x, y and z offsets in bits 16 to 20, 21 to 25, 26 to 30. A meshlet's bits are its vertices, `bits per vertex` each with no padding (the three offsets first, in
steps from the meshlet's base, then fields the reader does not use: normals, tangents, colours, coordinates), then its triangles: three indices each, local to the
meshlet, in the smallest width that addresses its vertices (at least 1 bit), with no padding between. A position is `origin + (base + offset) x step`. The vertices of
neighbouring meshlets are not shared (a vertex on a border is in both), so a mesh has more vertices than the shape's surface needs: the pieces' weld joins them.
**Checked** over all 896 shapes by `scripts/model_mesh_check.py`: all decode; the level 0 triangle count equals the shape's own table in 896 of 896; every index is
in range (the bits are checked inside the buffer first); no decoded position lies outside the shape's box by more than 0.00025 (one step is 0.0005), and the box
equals the decoded bounds within a step and a half in 112 shapes, is larger than the geometry by up to 0.1% of its size in 88, up to 1% in 500, up to 10% in 196 and
more in none. So the geometry is sure and the box is a loose bound of it: the stored box is probably the bound of the mesh before it was cut into meshlets [I]
(not explained further). Positions are in the bone's space like an ordinary shape's: all 896 are unskinned, and the bone's rest pose is applied. The other levels of detail
decode the same way (they were not compared with the table).
**Two large scenery objects with many pieces**: `Land_TempleOfTime_Inside_A_01` (26 shapes: 2 to 40,985 triangles, 5.8 MB in all, pieces 1 to 309 a shape) and
`Land_HrlCity_Ground_A_02` (28 shapes, 2.3 MB) are **not** meshlet shapes: all 54 shapes are ordinary vertex buffers and load; the reader returns meshes for all of them.

**Why a mesh is refused or caveated** (`ModelMesh.reason`, `model_mesh_reason_text`): 1 the model file is not there or is not a model; 2 the model has no such shape; 3 the
shape has no geometry (no levels of detail); 4 a primitive type, index format, position format or buffer layout that is not read; 5 "meshlets: not decoded": a meshlet
record that does not parse as described (two buffers, no levels, an index past the vertices); 6 an offset, count or size that does not fit the file, or a position that is
not a number within 1e7; 7 not a refusal: "smooth-skinned: only the rest pose is known" (the mesh is given). None of 1 to 6 happens for the game's own 23,418 shapes.

**Not settled.** What the stored box of a meshlet shape is (below); the rule of the smooth shapes' boxes beyond the cases above; whether a second
vertex buffer, a strip or another primitive type, a position with its name as an id, or a normalised position with a scale
ever occurs (none does in these files, and the reader refuses or reads them by definition); which of a smooth vertex's
influences count when the weights are not 1 in sum.

### Shader options and emission

**Layout of a material's options (all [F]).** `FMAT` +0x10 points to the shader info, whose first u64 points to the shader
assignment (archive at +0x00, shading model at +0x08, render info list +0x10, parameter list +0x20, dictionaries of the
shader's attributes, samplers and options at +0x30, +0x38 and +0x40, render info count (u16) at +0x48: 35 in 21,514
materials, the other has 9; parameter count (u16) at +0x4A: 129 in the same). The option dictionary names *all* the
shader's options (up to 118 in the files); a material lists only some of them (at most 62, 25 on
average, 540,614 in all), as follows:

| Shader info | What |
|---|---|
| +0x46 u16 | `bits`: how many of the material's options are two-way |
| +0x48 u16 | `n`: how many options the material has in all |
| +0x28 | the bits: u64 words, bit `i` is the value (0 or 1) of option `i`, for `i < bits` |
| +0x30 | `n - bits` name fields (the string values: "2", "300", "1001" ...), the values of options `bits` to `n - 1` |
| +0x38 | `n` u16: option `i`'s place in the assignment's option dictionary. Null in 4,831 of 21,515 materials: then it is `i` (and `n` is not more than the dictionary) |

That the first `bits` options are the two-way ones, and the table, is shown by the values [I]: every option whose name starts with
`ns_enable_` or `o_enable_` holds 0 or 1 (143,846 of 143,846), which the two readings tried before (the options in dictionary order,
or the choices before the bits) did not give. An option the material does not list is off or at the shader's default: nothing here says which. +0x44 and
+0x45 (u8) look like the counts of the two name arrays at +0x08 (attributes) and +0x18 (samplers) [I]; not read.

**Render info.** The list at the assignment's +0x10 has 16-byte entries (name, type at +8: 0 s32, 1 f32, 2 string); the
material's counts (u16 each) at FMAT +0x48, offsets (u16 each, into the data) at +0x50 and data at +0x40 give each one's
values, 4 bytes a value or 8 for a string. The state the editor needs: `gsys_render_state_mode` is `opaque` (18,629
materials), `mask` (1,735), `translucent` (765) or `custom` (386); `gsys_render_state_blend_mode` is `none` (20,503) or
`color` (1,011: every `translucent` one, 202 `custom` ones and 39 `opaque` ones); `gsys_alpha_test_enable` is `true` in
1,927 (every `mask` one and 192 others, 146 of them `opaque`) and `gsys_alpha_test_func` `gequal` (21,374) or `greater`
(140). (The one material of the scene-material shader has 9 render infos and none of these.) The reader's class (`ModelMaterial.blend`): **blended** when the blend mode is
`color` or the mode `translucent` (1,011 materials), else **cut out** when the alpha test is on or the mode `mask` (1,874),
else **opaque** (18,630). `custom` with no blending and no alpha test (184) is opaque in this rule. How the game treats `custom`, and an `opaque`
mode with blending (39) or a test (146), is not verified.

**Emission, over all 21,515 materials** (the study's 992 models with an emission map is confirmed: 1,820 materials carry
one; the emission samplers are `[_]ec<n>`, `[_]em<n>` and `[_]e<n>`).

- The option **`ns_enable_emission`** separates them: it is listed, with value 1, in 3,193 materials and in the other
  18,322 it is not listed at all (it is never 0). An emission map alone does not: of the 1,820 materials with one, 1,784 have
  the option and 36 do not (28 models, mostly `Land_InsideJabu_*` and `Land_Kokiri_Interior_A`; every emission value of
  those 36 is at its default, so the map is for something else or unused), and 1,409 materials have the option and no
  emission map (their emission is not from a texture: see `ns_emission_select`).
- **`ns_emission_select`** is listed in 2,798 materials, 2,723 of them with `ns_enable_emission`. Its value is one of 1, 3,
  4, 6, 7, 110, 111, 112, 200 to 207, 1000 and 1001. What comes with them: 1, 3, 4, 6 and 7 (734 materials) go with an
  `_ec` map in 708 and with some emission map in 712; 110 to 112 (121) never with a map; 1000 and 1001 (1,275) with a map in
  667; 200 to 207 (668) with one in 375. What each value picks is not verified.
- The parameters follow it: `ns_emission_intensity` is not 1.0 in 948 materials (927 of them with `ns_enable_emission`;
  the other 21 also have a changed `p_bake_emission_intensity`), from -0.6 to 60,000 (87 distinct values);
  `p_bake_emission_intensity` is not 1.0 in 384 (0 to 5000); `p_bake_emission_single_color` is not (1, 1, 1, 1) in 377 (each
  of its four values 0 to 1); `p_gohst_edge_emission_color` is not (1, 1, 1, 1) in 181 (up to 60); `p_warp_emission_color0`
  is always (1, 1, 1, 1) and `p_warp_emission_intensity` always 0. The two `p_bake_` ones come with the options
  `o_enable_bake_emission` (257 materials) and `o_enable_bake_emission_single_color` (330): of the 384, 339 have one of the two
  and 45 neither. Other emission options: `o_enable_replace_emission` (49), `o_replace_emission_select` (223),
  `o_enable_death_petrified_emission` (9). All of them are listed only when on, and occur only with `ns_enable_emission`.
- **So** a surface that emits is one whose material lists `ns_enable_emission`; where the light comes from is the option
  `ns_emission_select` and the emission map (`_ec`: a colour map [R]); how much is `ns_emission_intensity`, with the
  `p_bake_` pair for the baked lighting. A reader that wants "emissive materials" reads the option first, then the maps and
  the values.

## 5. Lighting the game's artists authored

The reader for all of this is `host/oot_scene_light.c` (`host/oot_scene_light.h`: placed lights, rig lights, environment, fog volumes, baked
list), checked by `tests/test_scene_light.py` with invented files. Run over the 80 scenes of the install it read everything below without a
failure ([F] throughout, with the counts the reader gave). Layouts and counts are [F]; a word on what a value *means* is [I] unless it says
otherwise. Values are given as format facts (a key, a type, a count, a range of the values in the files): none of them is a game value to
copy. A key a file leaves out is left out by the reader too (the reader invents no default; `has` bits say which keys a light had). A name
in these files is bytes, often Japanese UTF-8.

### Scene settings

`GameBancParam` (with `$parent` resolved) names, for all 80 scenes, `EnvSetName` and `WorldMgrName`; for 77 a
`LocationalLightScenePlacement`; for 52 a `DungeonParam`. It also holds `SceneShadowSetting`, `OverwriteWaterFogParam[]`
(`Color`, `MulColor`, `EmissionColor`, densities, fades), `RenderingMode`, `EnvEffectType`, `CloudEnvType`,
`SceneBakeType`, `IsEnableBakeLight`, `IsEnableBakeAO`, `IsEnableBakeLightResource`, `BakeUSD`, `AreaIndex`,
`TerrainSceneName`, `FoliageScene` and `OptimizeChangeBancUnits[]` (the scenes loaded ahead: `BancParamName`,
`BasePos`, `LoadRadius`). `EnvSetName` is a name (`gsys/EnvSetParam/<name>.gsys__EnvSetParam.bgyml`); the other two are references
(`Work/...gyml`). The name of 24 scenes is `Master_Field`, which has no file in `gsys/EnvSetParam` (18 files, 17 names that are used):
those scenes have no environment set; the reader says so (`env_set_missing`) and still reads their world.

### Lights placed in a scene

`System/GameGraphics/LocationalLightScenePlacement/<name>.game__gfx__LocationalLightScenePlacement.bgyml` (47 files; 43 are named
by a scene, 35 scenes name one that is not called after them, so follow the reference), with `$parent` (8 files: the two ages of 4 locations lead to a `..._Common` file): dictionaries
merge, so a child's group of the parent's name has its own lights and the parent's. The one a scene names read through its chain gives
(the scene's, and its parent's lights that the child lacks) **267 lights in the 77 scenes that name one, 153 distinct** (the same file shared
by several scenes: 43 files; `host/oot_scene_light.c` reads 153 distinct by file, group and name):

```
Hash                      u32
GroupSetting.<group>      Hash u32, EnableGroupOffset bool
  PlacementSetting.<light>
    Position {X, Y, Z}    world space (the same space as a placement's Translate)
    LightType             Point | Spot | Amplifier (hashed; left out in 36 lights, 32 of them point lights)
    PointLightSetting     Work/System/GameGraphics/LocationalLightPointSetting/<x>...
    SpotLightSetting      Work/System/GameGraphics/LocationalLightSpotSetting/<x>...
    AmplifierLightSetting Work/Game/LocationalLightAmplifierSetting/<x>...
    Latitude, Longitude   f32, degrees: a spot's direction (Latitude -180 to 137, Longitude -180 to 150: not an elevation within 90)
    IsSetPositionDirect, IsValidVolumeFog  bool
    BakeType              hashed, `Dynamic` where present (9 lights)
    RandomHash u32, SearchHash string (31 lights)
```

- **Identity.** A light has no id of its own. The key it is under (`<group>`, `<light>`: the artists' names, unique inside the merged file)
  is the identity: stable for these files, new when renamed. `RandomHash` (267 of 267) is another identifier by its name; what the game
  uses it for is not known. `SearchHash` names the light for a game object that looks it up.
- **Kind.** `LightType` says which of the three settings is the light's [I] (the layout is [F]; that the game takes the one it names is a reading): of the 267, 214 give it; 76 name a point and a spot setting both
  (the spot one is the light, by `LightType`); 49 have only a point setting and no `LightType` (the reader takes the setting that is there
  for the kind: a point light). 4 name no setting at all, so they are no light (10 `PointLightSetting` keys hold an empty string, each beside a spot setting). The files named all exist:
  117 point, 161 spot and 51 amplifier ones.
- **Conditions.** None of the keys above is a time of day or a flag: group and light have no `Presence`-like key. `EnableGroupOffset` is a
  bool of the group (what offset: not known); `IsValidVolumeFog` presumably says the light also lights the volume fog; the time of day
  enters through the rig lights' `IsUseTimeTalbe` below.
- **Direction.** `Latitude` and `Longitude` are degrees. That they are an elevation and an azimuth is a guess, and so is the order of axes;
  `sl_direction` in the reader makes `(cos lat sin lon, sin lat, cos lat cos lon)` for every caller, one place to change.

The settings they name (each may have a `$parent`, 4 spot files, 16 rig spot files and 1 rig amplifier file do; the keys of a file are
those it has, with its parents' added; a range is over the values in the files):

| File kind | Count | Keys (count of files having it) |
|---|---|---|
| `LocationalLightPointSetting` | 16 | `Name` 15, `Color` 6 `{R,G,B,A}`, `ColorTemperature` 11 (2000 to 8909), `IsUseColorTemperature` 11, `Intensity` 14 (0.6 to 500), `SourceRadius` 13 (0.1 to 2.5), `IsEnableExposure` 11, `IsEnableFlickering` 5, `FlickeringSpeed` 5, `FlickeringIntensityRate` 5 |
| `LocationalLightSpotSetting` | 32 | the same and `InnerAngle` 11 (0 to 20), `OuterAngle` 29 (7.5 to 60), `SourceAttenuationDistance` 23 (0 to 14); `Intensity` goes to 17,000, `SourceRadius` to 15, `ColorTemperature` 1600 to 8000 |
| `Game/LocationalLightAmplifierSetting` | 27 | `Name` 16, `InitAmplifyCoef` 25 (0.05 to 3), `Scale` 26, `Rot` 12, `StartChangeDist` 24, `EndShangeDist` 26 (sic): a box that scales lights inside it [I] |
| `LocationalLightMgrInitializeParam` | 2 | the pools' sizes: `Light_PointNum`, `Light_SpotNum`, `Light_AmplifierNum`, `Light_LineNum`, `Rig_ObjNum` (Main: 400, 600, 112, 64, 512) |

A colour is `{R,G,B,A}` (components 0 to 1, whole numbers where a file writes one; an `A` that is left out the reader reads as 1), a vector `{X,Y,Z}`.
Whether `Color` or `ColorTemperature` is used is `IsUseColorTemperature` (a Kelvin value [I]: 1600 to 15000 over all kinds); the
conversion to a colour is the caller's. What the units of `Intensity` are is not known (0 to 60,000 over the kinds, so not one unit).
Flicker is a speed and a rate of the intensity (0 to 0.7 and 0 to 0.8).

### Lights attached to objects

`System/GameGraphics/LocationalLightRigSettingList` (2 files, `Main` and `UI`) lists `LightRigGroupSettingPathList` of
`LocationalLightRigGroupSetting` files (15 and 2 of the 17), each a `LightRigSettingList` array; **341 entries** in all (324 in the 15 of the
Main list, 17 in the UI's). They hold for every scene (the list is the game's, not a scene's); an entry applies to a placed object of a scene
by the key below. Keys of an entry:

| Key | What |
|---|---|
| `Actor` | `Work/Actor/<Actor>.engine__actor__ActorParam.gyml` (200 entries; 180 name a pack that exists) |
| `InstanceID` | u64: one placement's `Hash` (121 entries; 102 are a hash of some scene's lists) |
| `RefineType` | `Actor` (198 entries) or `InstanceID` (119) (hashed): which of the two keys the entry uses. 24 entries have none (no key: 17 of the UI list, 7 of the Main) and 4 have both an `Actor` and an `InstanceID` |
| `Fmdb` | a model name, with `Actor` (2 entries) |
| `BonePrefix`, `IsExactMatchBoneName` | the bone the light hangs on. Of the 279 entries whose actor is known (178 `Actor` ones with a pack, 101 `InstanceID` ones with a hash in the lists, each by the actor of the placement: **279, as the study found**) 275 name a bone of the actor's model exactly, 3 a prefix of several (`..._` and the like; all three without `IsExactMatchBoneName`), 1 a bone the model does not have (the bone read from the model's skeleton, [4](#4-from-an-entry-to-its-model)). The key is in 289 entries (true in 279); of the 38 resolved entries without it true, 34 name a bone exactly all the same |
| `LightType` | `Point`, `Spot`, `Amplifier` (hashed): 266 spot, 42 amplifier, 2 point; 31 entries give none |
| `SpotLightRigSetting`, `PointLightRigSetting`, `AmplifierLightRigSetting` | the setting file, with `...RigHash` (u32). An entry may name two or three; `LightType` is the light. Spot 267 (266 files, 1 empty), point 56 (33 files, 11 files of the *spot* folder, 12 empty), amplifier 42 (40 files, 2 that are not there) |
| `IsEnableExclusiveBind` | bool (118 entries) |

The rig settings (`LocationalLightRigSpotSetting` 133 files, `...RigPointSetting` 29, `...RigAmplifierSetting` 19) have the keys of
the scene settings above and `PositionOffset {X,Y,Z}` (131 of the spot ones; -20 to 100 in a component [I]: an offset on the bone),
`Latitude`, `Longitude` (-180 to 180), `IsEnable`, `IsValidVolumeFog`, `IsUseTimeTalbe` (sic: 17 files), and for amplifiers
`StartChangeDist`, `EndChangeDist`, `Scale`, `Rot`, `InitAmplifyCoef` (0.1 to 40). A rig light is in the *bone's* space [I]: the offset and
the angles are relative to it.

`System/GameGraphics/LightTimeTableList` (`Main`) holds `TimeTableList`: **12 named tables** of 4 to 8 entries (69), each `Color`,
`Hour` (1 to 20), `Intensity` (50 to 12,000) and `Name`; a rig light with `IsUseTimeTalbe` follows one, named by its object's
`Dynamic.GameModelController_LightTimeTableParamKey` (20 placed objects have the key; the reader gives it by the object's hash: the table
list is the same for every scene). The actor `LocationalLight_Amplifier_ParamChangeActor` (10 placements) changes amplifiers by
`Dynamic.LightSearchHash01..05` and `AmplifyCoef01..05` (not read).

### Environment, ambient, sky and fog

The reader (`sl_env`) gives, for a scene:

1. **The set** `gsys/EnvSetParam/<EnvSetName>.gsys__EnvSetParam.bgyml` (18 files, with `$parent`): strings that name the parts (`Bloom`, `ColorCorrect`, `DoF`, `EnvMapRuntime`, `EnvSet`, `Light`, `LocalExposure`,
   `OccludedEffect`, `Shadow`, `ShadowPrePass`, `Sky`, `Star`, `Name`, textures) and `EnvObj[]`, an array of `agl/EnvObjMgrParam` files
   (1, 3 or 4), each an `EnvObj[]` array of light files. The lights are
   `agl/DirectionalLightParam` (23 files): `Name`, `Group`, `Enable`, `Direction` {X,Y,Z}, `DiffuseColor`, `BacksideColor`, `Intensity`,
   `ViewCoordinate` (bool: a direction in the view's space [I]); `agl/HemisphereLightParam` (10): `Name`, `Group`, `Enable`, `Direction`,
   `SkyColor`, `GroundColor`, `Intensity`; the rest are projectors (`agl/ProjectorParam`, 7: not read). The reader gave 728 lights over
   the 56 scenes with a set (9 directional and 4 hemisphere files in all). The files hold the *authoring defaults* of the lights (the main light
   `dir_main` has a colour and an intensity of its own); the sun the game lights with comes from the palettes
   and the world (below) [I]. `gsys/EnvObjSetMgrParam` (4) groups the lights by name for a mode (`Default`) and is not read.
2. **The world** `WorldMgr/WorldParam/<x>.game__wm__WorldParam.bgyml` (52 files, 49 named by the 80 scenes; `$parent`: the worlds of the scenes `HyruleField_Adult` and
   `HyruleField_Child` name a parent, `MainField`, that is not in the files, so their chain ends before it): `MainLightAzimuth` (-150 to 347
   degrees) and `MainLightElevation` (30 to 90) where the file has them (49), `MainLightMinElevation`, `IsSolarMotion`, `SunriseHoure`/`SunriseMin`,
   `SunsetHoure`/`SunsetMin`, `SunSize`, `MoonSize`, `SunMoonDist`, wind (`MinWindSpeed`, `MaxWindSpeed`, `FixedWindDir*`), the volume
   fog's distances and noise (`VolumeFogEndDistance`, `VolumeFogNoiseParams.*`, `VolumeFogResScale*`) and the references: `DefaultEnvPalette`
   (a palette, 50 files), `IndoorFixedEnvPalette` (a fixed palette, 21), `AreaUniquePalette` (an area palette, 30), `BasePalette_Bluesky`
   and `BasePalette_Cloudy` (time tables, 30 each), `ConditionEnvTimePalette[]` (5 files: `GameDataCondition` with its own `BasePalette_*`:
   the pair replaces the base while the game data condition holds [I]) and `WeatherData` (a `WeatherFileName` and `WeatherWorldSetting[]`:
   weather files, not read). A time table may carry its own main light (`MainLight_Azimuth`, `MainLight_Elevation`: 25 of the 32 tables; `IsForceMainLight`: 24).
3. **The palettes**, in `Pack/EnvPalette.pack.zs` (a SARC, `pack.zsdic`, 422,424 bytes; every `.bgyml` inside, `$parent` inside the pack:
   149 of the 191 palettes, 12 of the 32 tables, 1 of 26 fixed, 2 of 13 area ones have one): under `WorldMgr/` 191 `ResEnvPalette`, 32
   `ResEnvPaletteTimeTable`, 26 `ResFixedEnvPaletteParam`, 13 `ResEnvPaletteAreaUnique`, 12 `ResWeatherInfluenceParam`.
   - A **palette** (`ResEnvPalette`) is the ambient and the sky of one moment. What lights a scene (the reader's summary): `AmbientIntensity`
     (0.1 to 96), `HemiLightColorTop` and `HemiLightColorBottom` (sky and ground colour), `HemiLightIntensity` (0 to 100), `SkySunColor`
     (a colour whose alpha goes from 1 to 18) and `SkySunColorIntensity` (0 to 100,000), `FogColor`, `FogStart` (-200 to 20), `FogEnd` (0
     to 1000), `ExposureValue` (0 to 18), `BloomIntensity`, `BloomThreshold`, `BgDifColor`, `BgDifIntensity` (0 to 700,000),
     `BgDifTemperature` (2800 to 15000), `WhiteBalanceTemperature`. Not in the summary but in the values the reader keeps (by key path):
     `HemiLightIsEnableExposureLink`, `SkyLightBounceScale`, `DirectionalLightBounceScale`, `CubeMapAmbientColor`, `CharaLightIntensity`,
     `SubCharaLightIntensity`, `FieldObjCharaLightIntensity`, `SpecularIntensity`, `AddSpecLightIntensity`, `SSRIntensityScale`, the sky
     (`SfParam_*`, `SkyRParam_*`, `SkyArbitraryColor*`, `SkyCubeMapCoef`, `SkyLightAdhocScale`, `AfParam_*`, `EffectCloudColor0..3`), the clouds
     and caustics, `ExposureBakeLight*` (Correct, Min and Max luminance), `ExposureShadowCorrect`, `Bloom*` (`BloomClampedLuminance`,
     `BloomComposePower`), `WhiteBalanceTint`, `LocalDepthShadow*`, `DepthShdowStrength`, `HumidityWetRatio`, `RainExposureRate`, and the volume
     fog: `VolumeFogIsEnabled`, `VolumeFogEnableFog1/2`, `VolumeFogDisableScatterFog`, `VolumeFogParams1/2` (`MieColor`, `MieDensity`,
     `MieAnisotropy`, `EmissionColor`, `EmissionDensity`, `AbsorptionColor`, `AbsorptionDensity`, `RayleighDensity`, `NearDensity`,
     `FarDensity`, `NearFadeStart/End`, `FarFadeStart/End`, `EHFFalloff`, `EHFYOffset`, `NoiseStrength`, `UseHeightMap`,
     `EnableProjectionShadow`), `VolumeFog*Scale`. Not every palette has every key (`ExposureValue` is in 124 of 191, `AmbientIntensity` in 70).
   - A **time table** (`ResEnvPaletteTimeTable`): `TimeTableArray[]` (1 to 11 entries; 88 in the 20 tables of the 80 scenes) with `Name`,
     `Hour` (0 to 23), `Min` (0 to 40, in 61), `BlendTime` (0 to 80: seconds [I]; `Hour` is missing in 1 of the 151 entries, which the reader gives as 0), `IsBlendCurve`, `Curve` (`Type` `Hermit`, `MaxX`, `Data[]`
     4 floats) and `EnvPalette` (a palette); and `MainLight_Azimuth`, `MainLight_Elevation`, `IsForceMainLight`, `IsLeavesShadowOverWrite`,
     `LeavesShadowViewAt`, `LeavesShadowViewPos` where the table has them. The entries' hours rise in all 32 tables: the table says which
     palette starts at which hour, and the game blends over `BlendTime`; how the game picks a table, the weather and the hour is not verified
     (the keys: which of `BasePalette_Bluesky` and `BasePalette_Cloudy`, which condition).
   - A **fixed palette** (`ResFixedEnvPaletteParam`): what an indoor or fixed place *overwrites*: `ExposureValue`, `BloomIntensity`,
     `HemiLightIntensity`, `CharaLightIntensity`, `SpecularIntensity`, `WhiteBalance*`, `VF*` volume fog overrides, each with an `IsOverwrite*`
     flag (`IsOverwriteBloom`, `IsOverwriteExposure`, `IsOverwriteHemiLightIntensity`, `IsOverwriteVolumeFog`, ...), so a value is applied only
     when its flag is true [I].
   - An **area palette** (`ResEnvPaletteAreaUnique`): `Name`, `EnvEffect` (hashed), and relative values (`WhiteBalanceTemperature` 0 to 800,
     `CalcMie`, `CalcRayleigh`, `DirectionalLightIntensity`, `VFDensityScale*`, `SkySunColor`) [I]: a change to what the palettes give.
   - Reachable from the 80 scenes' worlds: **93 palettes, 13 fixed, 10 area, 20 time tables** (94, 13, 10, 21 from all 52 world files: the
     3 world files no scene names). The pack's 191 and 32 are more: 97 palettes are named by no world and no table (the names suggest events and demos; what names them is not known),
     and 11 tables by no world. The reader keeps the palettes by their file and gives
     each slot (default, indoor, area, bluesky, cloudy, and each condition's) its index.
4. **Per room**: `Scene/Component/DungeonParam/<x>` (24) has `RoomParam[]` with `Label` and, for 39 rooms, `EnvParamFile` (the 5 files of
   `Pack/DungeonRoomEnvParam.pack.zs`, 3 of which name a `ResEnvPaletteAreaUnique` [I]); a placement's `Dynamic.DefaultDungeonRoomIndex`
   (4,148 entries) says which room it is in [I]; `Game/AdjacentRoomsInfo` (14) lists rooms by index (`From`, `To[]`). Not read.
5. **Fog volumes**: the actor `VolumeFogArea` (524 placements in 66 scenes; its `Translate`, `Rotate` and `Scale`
   are the volume [I]) with `Dynamic.FogParams` naming `System/GameGraphics/VolumeFogAreaParam/<x>.game__gfx__VolumeFogAreaParam.bgyml`
   (a name, not a path; 523 of 523 found: the 524th has no `Dynamic`). A file (13 have a `$parent`): `Fog1Params` (187) and `Fog2Params` (109):
   `MieScatterRate`, `EmissionRate`, `AbsorptionRate` (colours), `MieScatterAnisotropy`, `RayleighScatterRate`, `NearDensity`, `FarDensity`,
   `NearFadeStart`, `NearFadeEnd`, `FarFadeStart`, `FarFadeEnd`, `HeightFalloff`, `HeightYOffset`, `EnableHeightDecreasingDensity`,
   `UseHeightMap`, `NoiseStrength`; `EnableFog1` (75), `EnableFog2` (114), `ShapeType` (hashed, 66), `ShapeGradientWidth` (0 to 1, 150),
   `IsBlendTypeMix` (31), `MainLightScale` (0 to 1, 16), `OverwriteNoiseParam` (64) and `NoiseParams` (`Noise1Cutoff`, `Noise1Scale`,
   `Noise1Strength`, `Noise1Velocity`, `Noise2*`, `WindScale`: 47). Other areas placed the same way: `EnvPaletteTimeTableChangeArea` (14),
   `FixedEnvPaletteChangeArea` (10), `AreaOverwriteEnvParam` (8): not read.
6. `Env/*.genvb.zs`: a SARC of one `.bgenv` (magic `AAMP`) and two `res/*.skybin`. Not read.

### The baked light list

`Bake/Light/<Scene>.bklight.zs`, one per scene (a frame made with `zs.zsdic`): `BKLT`, a version (u32, 1), three counts (u32), then that many
records of 28, 52 and 60 bytes, all little-endian f32. The sizes are the only ones that fit all 80 files exactly (the reader requires the
file to be 20 + the three counts' bytes and refuses any other). Over all scenes 7,119, 20,720 and 38,284 records (66,123); **the 80 files are
49 different lists**: 22 groups of scenes have one list between them (the two ages of a location, a dungeon and its boss stages, the two
`Kakariko` versions), so the distinct records are 32,265 (3,594, 10,618 and 18,053). 5 scenes have no point records, 4 no spot records, none
without a rectangle.

Positions: of the 66,123 records 66,118 are inside the scene's `WorldAabbMin`/`WorldAabbMax` grown by 1 m: floats 0-2 are a **position in
the game's world space** [F].

| Record | Floats | Reading | Sure |
|---|---|---|---|
| 28 bytes (point) | 0-2 position | where a lamp, candle or torch stands: 11.7% of the records are within 0.5 m of a placed object (control: the same positions moved 8 to 20 m sideways: 0.1%), and those objects are lamps, candle sticks, wall torches, lamp plants | high |
| | 3-5 colour times intensity | RGB, linear, 0 to 5.7e6; the blue is below 0 in 187 records and nothing else is: what a colour-temperature curve does to a very warm colour [I]; 163 records are black | high for "colour with an intensity folded in", unit unknown |
| | 6 radius | 0.01 to 4; round values (0.1 in 3,109, 0.3, 0.15, 0.2) like the authored `SourceRadius` (0.1 to 2.5) | medium |
| 52 bytes (spot) | 0-2 position | 0.8% within 0.5 m of a placed object, 10.8% within 2 m (control 4.6%): where a light on an object hangs, not the object's own place; they are not the placed lights of `LocationalLightScenePlacement` (none of 267 matches), and 9% of the objects with a rig have one within 2 m (not enough to call them the rigs) | high for the position, low for "which light" |
| | 3-5 axis | a unit vector, all 20,720 within 1e-3 of length 1; its y is below -0.5 in 13,940 records and below -0.99 in 3,284 | high (a direction the cone points to; mostly down) |
| | 6-8 colour times intensity | as above (0 to 1.7e7; blue below 0 in 311) | high |
| | 9, 10 two angles, degrees | 10 has round values (20, 30, 60, 40, 35, 50 most) up to 180: the cone's outer angle; 9 is 0.0057 to 180, below 1 in 8,942 (0.01 most: a floor) and above 10 in 3,811 records (an inner angle would be below the outer one) | angles high; 9 inner and 10 outer: medium |
| | 11 | always 1.0 (all 20,720) | none (a flag or a scale) |
| | 12 | 0 to 2; round values (0.3 in 9,786, 0.1, 0.2, 0.15): a source radius | medium |
| 60 bytes (rectangle) | 0-2 position | 1.7% within 0.5 m of a placed object, 14.0% within 2 m; the objects at 0.5 m: stained glass panes (73 records on the panes of one temple), the eye sockets of a skull, candle sticks, lamps: **emissive parts** [I] | high for the position |
| | 3-5, 6-8 two unit vectors | each within 1e-3 of length 1 and at a right angle to each other (all 38,284: the dot product is at most 1.1e-7): the axes of a rectangle, `u` and `v`; the normal is `u x v` (that it faces the way it emits is not known) | high for "orthonormal axes", the normal's sign not known |
| | 9-11 colour times intensity | 0 to 6.1e4 (the blue below 0 in 2,445) | high |
| | 12, 13 two lengths | 0.07 to 350 and 0.07 to 332, not round, (correlation 0.51): the rectangle's size along `u` and `v` (half sizes or whole: not known) | medium |
| | 14 | 0.01 to 1; 1.0 in 11,858 records, otherwise round (0.2, 0.4, 0.3, 0.5, 0.6, 0.8): not known (a weight, a falloff or a coverage) | none |

The reader's `sl_baked_reading` applies exactly this reading and `SlBaked.raw` keeps the floats in order. The lights of
`LocationalLightScenePlacement` are not in it; the list is another set, by its name the lights the bake used [I].
`System/GameGraphics/BakeLightResourceRendererParam` (`IntensityScale`, `MinSourceRadius`, `MaxSourceRadius`) and
`GameBancParam.IsEnableBakeLightResource` belong to it by name. Beside it: `Bake/Scene/<Scene>_G_#_#.bkres.zs` (a
SARC of one big-endian `bkdat.byaml` in the 12 looked at; `Game/BakeSceneLayerConfig/<Scene>` has a grid: `Grid[]` of
`X`, `Z`, `LoadDistance`) and `Bake/Probe/Scene/<Scene>/` (`X#_Y#_Z#_#.bkprb.zs`, `meta.bkprmb.zs`,
`resident.bkprcb.zs`). Not read.

## 6. What identifies a map at run time

- **The game's own name.** The game data string `Sequence_CurrentBanc` holds the map's name
  (`KakarikoVillage_Adult`), with `Sequence_IsLoadingBanc` and `Sequence_IsChildhood`; the host reads them on the
  game's thread every 250 ms (`oot_map_refresh` in `host/hos_main.c`, `STATE_MAP` in `host/oot_state_tap.c`) for the
  control bridge's `map` ([control](control.md)) and the Discord status. That it is always the stem of a
  `GameBancParam` file is not verified in a run; 48 of the 65 names in `host/oot_area_names.c` are scene names as
  they stand and 62 are one without its age.
- **The files it opens.** Every open goes through `OpenFile` in `host/nn_fs.c` with the game's path
  (`HOS_FS_TRACE=1` logs each). Whether the game opens the two lists at each map change, and on which thread, is not
  verified.
- **Where a per-map load belongs.** In the host, at the change of `Sequence_CurrentBanc`: the host has the romfs
  folder and the mods' index, and `host/oot_heart_containers.c` already reads `<Scene>_Static.bcett.byml.zs` there
  (zstd with `bcett.byml.zsdic` through `third_party/zstd`, SARC and BYML with bounds; `tests/test_heart_containers.py`
  checks it with files made in the test). `host/oot_banc.c` (`HOS_MAP_EDITOR=1`) does this for the whole scene: both
  lists, the settings and each actor's model, on that change (`hos_oot_banc_refresh`, called from `oot_map_refresh`); read
  over all 80 scenes it found the 120,834 entries (32,971 static, 87,863 dynamic), 7,457 distinct actors and 6,589 models,
  with no entry or pack it could not read. [F] `host/oot_scene_light.c` reads a scene's shipped lighting
  ([5](#5-lighting-the-games-artists-authored)) on top of that table, in the same thread, after `banc_load`. The renderer gets the map only as the display text of `perf_info`
  (`MkwVkHost`, `gpu/vk/vk_api.h`); handing it the scene's name or a table of placements is a new member there and a
  new `MKWVK_API_VERSION`.

## 7. What a shared per-map file may key on

- **Same version, any install: the same bytes.** Two game folders on this PC, unpacked separately from one dump,
  are byte-identical in `Banc`, `Bake/Light`, `System`, `Game`, `WorldMgr`, `gsys`, `agl`, `Env`, `Scene`, `RSDB` and
  `GameData` (1,484 files). [F] Longshot supports one dump only ([CONTRIBUTING](../CONTRIBUTING.md#development-setup)),
  so the scene's name, a placement's `Hash`, an actor's name, a model's `FmdbName`, a material's name and a bone's
  name are the same for every player of that version.
- **Keys, from most to least specific:** scene name and placement `Hash` (one object in one map; the same hash in
  the age variants of a location is the same entry there); actor name (every instance, as the game's own light rigs
  do with `Actor`); model name with material name or bone name (an emissive surface, a light on a bone). `Name` is
  not unique and `SRTHash` is not understood: neither is a key.
- **Mods** replace files: a mod's list or model changes what a key means. A per-map file should record what it was
  made against (the size or a hash of the two lists) and say so when they differ.
- **Languages.** No file of the map data has a language in its name; text is in `Mals/` (16 archives, one per
  language) and the game folder's `language.txt` chooses. [F] Some keys and names in the parameter files are
  Japanese (UTF-8): a reader keeps names as bytes.
- **Versions.** Not verified: one version is on this PC. Resource versions appear in some file names
  (`...Product.<n>...`: 100, 110, 111) and in `GameData/*.revision.txt`; none of the map files has one.

## 8. The map editor's own file (format 2)

The editor (`HOS_MAP_EDITOR`, [development](development.md)) keeps what the user makes in one file a scene,
`<scene>.json` in the maps folder (`LONGSHOT_MAPS_DIR`, else `maps` beside the NFC folder). It holds only our format, the scene's
name, identifiers (hashes, actor, material, bone and light names) and the user's own values: nothing of the game's files. The
reader (`gpu/vk/map_editor_file.h`) is strict about what it understands (types, the identifiers' forms, a key twice) and tolerant of
what it does not (unknown fields at any level are ignored); a `format` above 2 is refused, saying so, and the file is left as it is
on disk; a format 1 file (tags only) is read as a format 2 file with nothing else and the next save is format 2. The writer is
deterministic: the same content, the same bytes, entries ordered by their identity (a light's id by number, so `u2` before `u10`);
reading a file and writing it again gives it again. A target the scene does not have (an object, a light, a material) is kept and
reported, never dropped.

| Section | Holds |
|---|---|
| `tags` | As format 1: a placed object (its `Hash`) or a world point, with a kind and a label |
| `lights` | Lights the user made: an `id` of ours, a `kind` (point, spot, rectangle), where it is `fixed` (the world, or a placed object by hash with an optional bone name), `position` and `direction` in that frame, `color`, `intensity`, `range`, `radius` (the source's), the cone's `inner` and `outer` angles, a rectangle's `extent` and `roll`, `enabled`, a `label` and a `condition` (free text, for later) |
| `overrides` | Changes to a light the game ships, keyed by its identity: a placed light by its group and key (`source: placed`); a light rigged to objects by its key, bone and slot (`rig`; key `actor:<name>` or `instance:<hash>`, slot 0 point, 1 spot, 2 amplifier); a baked light by its kind and index and a checksum of its position (`baked`: a changed list is noticed: an override whose checksum differs is not applied, and is reported). Only the fields the user changed are in `set`, and `disabled` |
| `emissive` | A material made emissive by the user: for one placed object (`object`, a hash) or for every object of an actor (`actor`), the `material`'s name, `enabled`, a `strength`, an optional `color` and which `texture` gives the pattern ("" the material's own emission map). **The `strength` is the light the surface casts into the scene in a later ray tracing or path tracing step, not a material parameter**: it never changes how bright the surface itself looks, in the normal renderer or in a custom one, and no code may route it into a material parameter |
| `ambient` | The scene's ambient: `mode` (`palette`: the game's own, `fixed`: a colour, `sky_average`), `top` and `bottom` (the hemisphere's two colours) and `intensity`; a single `color` still reads, as both |

By itself none of it changes how the game is lit: the editor shows it, and with `HOS_MAP_LIGHTS=1` the host serves the game lighting files made from it (below). The merged list (the game's lights
with the overrides applied, then the user's, each with its world position resolved: the placed object's transform, the bone's rest
pose, the offset) is `gpu/vk/vk_editor_light_logic.h`'s. An example, with invented values:

```json
{
  "format": 2,
  "scene": "ExampleScene_Child",
  "made_against": {
    "hash_sum": "0123456789abcdef",
    "objects": "12",
    "static": "5"
  },
  "tags": [
    {
      "hash": "1122334455667788",
      "actor": "Example_Lamp_A",
      "kind": "light",
      "label": "the lamp over the door"
    }
  ],
  "lights": [
    {
      "id": "u1",
      "kind": "spot",
      "label": "warm spot",
      "enabled": true,
      "fixed": {"to": "object", "hash": "1122334455667788", "bone": "Head"},
      "position": [0, 0.25, 0],
      "direction": [0, -1, 0],
      "color": [1, 0.8, 0.5],
      "intensity": 20,
      "range": 8,
      "radius": 0.1,
      "inner": 15,
      "outer": 35,
      "extent": [1, 1],
      "roll": 0,
      "condition": "night"
    }
  ],
  "overrides": [
    {
      "source": "baked",
      "kind": "rectangle",
      "index": 4,
      "checksum": "9abc1234",
      "disabled": false,
      "set": {
        "extent": [1.5, 0.75]
      }
    },
    {
      "source": "placed",
      "group": "Example_Group",
      "key": "Lamp_01",
      "disabled": false,
      "set": {
        "intensity": 5.5
      }
    },
    {
      "source": "rig",
      "key": "actor:Example_Torch_A",
      "bone": "flame",
      "slot": 0,
      "disabled": true,
      "set": {}
    }
  ],
  "emissive": [
    {
      "object": "1122334455667788",
      "material": "Example_Glass",
      "enabled": true,
      "strength": 3,
      "color": [1, 0.9, 0.6],
      "texture": "",
      "blur": 0.25,
      "spread": 30,
      "direction": {"mode": "tilted", "tilt": [15, 5]},
      "reach": 6
    }
  ],
  "ambient": {
    "mode": "fixed",
    "top": [0.25, 0.3, 0.4],
    "bottom": [0.2, 0.15, 0.1],
    "intensity": 1.5
  }
}
```

### A mark expands to per-piece emitters (`gpu/vk/vk_editor_emitters.h`)

An `emissive` entry is ONE entry in the file whatever it covers, at one of four scopes: one piece (`piece`, with the object), one shape (`shape`), a material on one object (`object` and `material`), or a material on
every object of an actor (`actor`, the kind). What it MEANS is one emitting surface for each connected piece it covers, on each object it covers: each with its own area-weighted centre, normal and area. A mark is
never a union over several pieces, shapes or objects (one emitter at the middle of a bounding box was the fault this replaces). `expand(marks, pieces)` is the one function that does it, and it is what the ray tracing
step consumes: the emitters, not the marks.

For one piece the MOST SPECIFIC mark wins: the piece's own over its shape's over the material's on the object over the kind's (of two at one scope, the later entry). A more specific mark with `enabled` false is
"does not cast light": it cuts that piece out of a wider mark (the editor's "Exclude this piece" writes one). Pieces below 0.0025 square metres are counted but not drawn in the editor. The same rule decides what the
card of a selected surface says ("Casts light: yes, through the mark for ...").

### Values for ray tracing and path tracing (`rt`, and an emissive mark's beam)

These values are authored data for the later ray tracing and path tracing renderers. **Nothing in the game's renderer reads them, and no code may
route one into a material parameter or into the game's own light fields**: an emissive mark's `strength` is the light the surface casts into the
scene, never how bright the surface itself looks, in the normal renderer or in a custom one. A file without them reads with the defaults; the writer
leaves out every field that is at its default and the whole `rt` block when all of it is, so a file that never set them is written as before.
Numbers outside their range are clamped and the reader reports a note (not an error); an enum that is not one of its words is an error naming the
field; unknown fields are tolerated. The scatter is the same idea on every kind, with the unit that fits it: `size` (a source's size) for a point or
a spot, `spread` (how wide it opens) for a rectangle and an emissive mark.

An `rt` object on a user light (beside its other fields) and on an override of a shipped light (beside `set`; an override whose `rt` is all defaults
has none). It is separate from the light's own `radius`, which the normal renderer uses.

| Field | Unit, range | Default | Meaning |
|---|---|---|---|
| `size` | metres, 0 or more | 0 | Point: the radius of the source's sphere. Spot: the radius of its disc. 0 is a sharp point, larger is softer and more area-like |
| `strength` | a factor, 0 or more | 1 | A factor on the light's intensity, for ray tracing only |
| `shadows` | true or false | true | Whether the light casts shadows |
| `spread` | degrees, 0 to 90 | 90 | Rectangle: 0 is a straight beam along the direction, 90 is every direction of the half space |
| `direction` | `mode`: `normal`, `tilted` or `sun`; `tilt`: two angles in degrees, each -90 to 90 | normal, [0, 0] | Rectangle: the beam's direction. `tilted`: the angles toward the face's first axis and toward its second axis, against its normal (azimuth and elevation: `n cos a cos b + u sin a cos b + v sin b`). `sun`: the scene's sun direction at the time |
| `side` | `front`, `back` or `both` | front | Rectangle: which face of the surface emits (`back` reverses the normal) |
| `reach` | metres, 0 or more | 0 | Rectangle: how far the beam is drawn and counted; 0 is the physical falloff |

**The scope of an emissive entry** (the surface it covers): `object` or `actor` (one placed object, or every object of that kind in the map), `material`, and two optional narrowings: `shape` (the name of one shape of the object's model: a sub-object's part in one material) and `piece` (the stable name of one connected piece of that shape's mesh: `"x,y,z:n"`, the area-weighted centre in millimetres in the model's space and the triangle count; `host/oot_model_mesh.h`, `model_piece_name`). Without them the entry covers the material on the object (or kind). The four levels (piece, surface, material on the object, kind) are four different entries and may coexist. A `shape` or `piece` the scene no longer has is kept and reported as missing, never dropped. A file without them is written as before. An emissive mark's `strength` is still only the light the surface casts for ray tracing, never a material parameter.

An emissive entry carries the same `spread`, `direction`, `side` and `reach` (flat, beside its `strength`, `color` and `texture`), and:

| Field | Unit, range | Default | Meaning |
|---|---|---|---|
| `blur` | 0 to 1 | 1 | 0: the texture's pattern is projected into the world as it is; 1: one averaged colour |
| `condition` | free text | "" | The state this mark is on in, for later, as on lights |

The editor draws these as helper lines for the selected light or the selected emissive mark only: the source's sphere or disc, a rectangle's
beam, or, for an emissive mark, a bundle of lines from the material's largest shape-box face along the direction (the tilt applied), opening by the
spread, as long as the reach (5 m when it is 0). The emitting face is a guess: of the shape boxes that use the material, the one with the largest
face; the face is the one spanned by the box's two largest half sizes, and its normal the box's own positive axis along the smallest one. A flat
pane or a sign has one clear face; a thin box that is nearly square, or a round bulb in a box (three alike sides), has none, and the panel says so;
`side` is how the author says which. The sun is the first directional light of the scene's environment; with none the normal is drawn and the panel
says so.

## What the feed writes

`HOS_MAP_LIGHTS=1` (`host/map_lights.c`; `docs/development.md`, "Feeding the editor's lights to the game") makes the files below from the scene files of the maps folder and the game's
own files and serves them in place of the game's (or as new files) when the game opens them. Everything is in memory until a file is opened, then in the game folder's `cache/map-lights`;
the maps folder is only read. Made **at the start** (the game reads them then): the rig files, the palette pack, the world parameters, the scenes' settings files, the size table. Made **at every
open** (the game reads them at each load of a map): the placement file and the slot settings, from the scene's file as it is then. **[S]** was proven in a run of the study; **[U]** has not been run.

| File (as the game opens it) | What is added or changed | Status |
|---|---|---|
| `System/GameGraphics/LocationalLightScenePlacement/<Scene>_ML...` (new, at every open) | the scene's placement file as the game gives it (its `$parent` chain merged, no `$parent` left), with the group `LongshotMapLights` added: a light for each of the user's lights fixed to the world or to a static object (`Position` the resolved world place, `RandomHash` = MurmurHash3 of the name, `SearchHash` = the name `ML_<Scene>_<id>`, `SpotLightSetting` with `LightType` Spot, `Latitude` and `Longitude`, or only `PointLightSetting`), the 16 spare spots and 16 spare points (`ML_<Scene>_SpareSpot<nn>`, `...SparePoint<nn>`, at `(0, -10000, 0)`, naming the shared spare settings), and a changed shipped light's setting reference, `Position`, `Latitude`, `Longitude` | a placed light, `SearchHash`, a changed file at a map reload **[S]**; a placement file named by a scene's own settings file, the spares at that place **[U]** |
| `System/GameGraphics/LocationalLight{Spot,Point}Setting/ML_<Scene>_<nn>...` (new, at every open) | a setting file in slot nn (0 to 47 the user's lights, 48 to 63 the changes to the game's placed lights): `Name`, `Color` (`R`, `G`, `B`, `A`), `IsUseColorTemperature` false, `Intensity`, `SourceRadius`, `IsEnableExposure` true, `IsEnableFlickering` false, `IsValidVolumeFog` false and for a spot `InnerAngle`, `OuterAngle`, `SourceAttenuationDistance`. A change to a shipped light: its values with `$parent` merged in and the change applied, `Intensity` 0 for a disabled one | settings under new names, plain RGB **[S]** |
| `System/GameGraphics/LocationalLight{Spot,Point}Setting/ML_SpareSpot...`, `ML_SparePoint...` | the shared spare settings: Intensity 0 | **[U]** |
| `Banc/GameBancParam/<Scene>` (every scene) | the scene's own keys (its `$parent` kept) with `LocationalLightScenePlacement` naming the scene's own placement file, and `WorldMgrName` naming its own world parameters when its ambient is fed; for a scene that has an edited scene as a parent and takes `WorldMgrName` from it, the key with the value it had | **[U]** |
| `System/GameGraphics/LocationalLightRigGroupSetting/<first group of the Main list>` | for each spot or point fixed to an object of the dynamic list, an entry at the end of `LightRigSettingList`: `BonePrefix` (the light's bone, `Root` when it names none), `InstanceID` (the placement's `Hash`, u64), `IsEnableExclusiveBind` true, `IsExactMatchBoneName` true, `LightType`, `RefineType` (the hash of `InstanceID`), `SpotLightRigSetting` or `PointLightRigSetting` with `...RigHash` (MurmurHash3 of the reference string, as written). For a change to a shipped light: the entry of an instance has its setting reference and hash replaced, and an entry for each placement of an actor in the scene is added | a spot and a point rig light **[S]**; the change forms, several lights on one object **[U]** |
| `System/GameGraphics/LocationalLightRig{Spot,Point}Setting/ML_<8 hex>...` (new, at the start) | a setting file with the keys above and `PositionOffset`, `Latitude`, `Longitude`, `IsEnable`; the 8 hex digits are the MurmurHash3 of the file's bytes: equal values are one file. A change to a shipped light: its values with `$parent` merged in and the change applied | **[S]** |
| `WorldMgr/WorldParam/<Scene>_ML...` (new, at the start) | the scene's world parameters (`$parent` merged) with `BasePalette_Bluesky`, `BasePalette_Cloudy`, `DefaultEnvPalette`, `IndoorFixedEnvPalette` and each `ConditionEnvTimePalette` entry's two tables naming our copies | **[U]** |
| `Pack/EnvPalette.pack.zs` | new files, each a copy of one the scene reaches with the suffix `_ML<8 hex>` (a hash of the ambient's two colours and intensity: equal ambients share copies): a time table (`TimeTableArray[].EnvPalette` naming our palettes, `$parent` merged), a palette (`HemiLightColorTop` the ambient's top colour, `HemiLightColorBottom` its bottom colour, `HemiLightIntensity` the palette's own times the ambient's intensity, `$parent` merged), a fixed palette that overwrites the intensity (`IsOverwriteHemiLightIntensity` true: its `HemiLightIntensity` times the ambient's; one that does not is left alone). Every file the pack had is in it as it was; the archive is written in the order of the name hashes, each new file on 8 bytes | the keys **[S]** (edited in place); a palette under a new name **[U]** |
| `System/Resource/ResourceSizeTable.Product.<n>.Nin_Ounce_NVN2.rsizetable.zs` | an entry for each file made at the start, and a reserve for each scene: the placement file at its largest and 64 slots of each kind (1,024 bytes each) | raised, a new entry **[S]** |

A file served for a scene's settings is read when the scene is first entered; the rig lists, their settings, the palette pack and the size table at the game's start; the placement file and
the settings it names at every load of the map. What the feed does not make: any model file or material (the `emissive` entries of the editor's file are data for a later ray-tracing step: the
feed counts them and ignores them), the baked list (no route: with every point and spot recoloured the picture showed neither), rectangle lights (the light manager has no dynamic kind),
`sky_average` (no parameter), an amplifier's values, `AmbientIntensity` (changes nothing in the light block). Unknown: what an entry with `IsEnableExclusiveBind` does to the actor's own light on
that instance, two lights on one rig object, whether the game keeps a placed light 10 km below the map (the spares) as an object, the meaning of a group's `Hash`, and how the game merges arrays in a
`$parent` (the files the feed writes have no `$parent`, so none is needed).

## Conventions the editor uses

A study over every scene's files (placements, baked light lists, rig entries, placed lights, models) cross-checked them against each
other to settle what the format does not say. Only the conclusions are kept here, each with how sure it is; the counts and the
names of the game's objects behind them are not part of this file. **High**: an effect with no overlap against its controls.
**Medium**: one independent statistic, or several weak ones that agree. **Open**: the data do not decide.

- **Rotation of a placed object (high for the axis and the sign, medium for the order).** `Rotate` is Euler angles in radians, x, y, z;
  the orientation is `R = Rz(z) * Ry(y) * Rx(x)` (column vectors: x turns first), each a right-handed rotation about +X, +Y, +Z of the Y-up
  world, the angle as stored (not negated). The world position of a model-space point `p` is `Translate + R * (Scale * p)`. The y angle
  always lies in -pi/2 to pi/2, which leaves the orders XYZ and ZYX; only the share of objects that stand upright separates them
  (ZYX clearly more). The editor's Calibration tab keeps the candidates as switches (`kDefaultRotOrder`, `kDefaultRotNegate` in
  `gpu/vk/vk_editor_geom.h`).
- **Scale (low to medium).** About a third of the placements are scaled, some not uniformly; the baked lights sit almost only on unscaled
  ones. Scale before the rotation and after it give the same results where tested; the editor scales first.
- **The rig light's frame (medium-low).** The offset is in the object's frame, turned by `R`; whether it is scaled and whether the bone's
  rest pose applies is not decidable (almost every entry is on the root bone, whose rest pose is the identity). A spot's direction at
  latitude 0 is down along the object's local -Y; `(0, -cos(lat), sin(lat))` at longitude 0 fits the few pairs that can be checked
  (low confidence; the longitude is open).
- **Which lights have twins.** Almost none: rig lights, placed lights and baked lights are three different sets, and a merged list does not
  show a lamp twice except for a handful of switches and candle sticks. A baked spot is a rig light's twin when its axis line passes within
  5 cm of the rig light's place and the place is within 1 m of the spot; position alone is not enough. The editor does not
  de-duplicate.
- **The baked rectangles (open).** Whether the extents are half or whole sizes and the sign of the normal `u x v` cannot be decided from
  the files: the editor draws them as the file gives them (the Calibration tab switches both). Most rectangles lie inside the box of a
  wall, a cliff or a black fade, not of an emissive pane.
- **Baked spot fields.** The angles are degrees; field 10 is the outer angle and 9 the inner, but the inner is above the outer in about a
  fifth of the records, so the editor does not rely on inner below outer. Field 11 of a spot is a constant and field 14 of a rectangle
  is a weight that depends on the scene and the surface: both open, both unused.
- **Light on windows.** The glass of doors and windows shines by its material: no light entry of any kind sits on it. Most actor types
  with an emission material have no light entry near any placement.

**What the editor's defaults are.** Rotation as above. Rig light: the offset turned by `R` (and scaled, which the files do not test), on
the bone `Root` without a pose; a spot's axis `(0, -cos(lat), sin(lat))` in the object's frame. Baked rectangle: the extents as the
file gives them, the normal `u x v`, both faces. Baked spot: field 10 the outer, 9 the inner angle. Merged list: not de-duplicated.

**What would close the open points.** The order and the scale on objects turned about x or z: one run with a tilted object under a known
light, or the model matrix the replay sees. The rectangles' half or whole size and the normal: a model with a single emissive pane and one
rectangle on it, or the bake's consumer in the lifted code. The two unexplained baked fields: the bake's reader in the lifted code.

## What is not known

| Question | What would settle it |
|---|---|
| The axis order of `Rotate` (ZYX is the default, medium) | One run: an entry's `Translate`/`Rotate`/`Scale` composed in each order against the model matrix the replay sees for that object |
| What `Static` and `Dynamic` mean when the game loads | The file opens and actor creation in a run (`HOS_FS_TRACE=1`); or the game's loader in the lifted code |
| Whether `Sequence_CurrentBanc` is always a `GameBancParam` stem, and when the lists are opened | The same run, over a few map changes |
| The function behind `SRTHash` | Trying the transform's bytes against the stored value; not needed for a key |
| What the baked light list's fields 11 and 14 are, which of 9 and 10 is the inner angle, whether 12 and 13 are half sizes, and whether the game draws from it | Drawing the records over a scene in the editor; the bake's consumers in the lifted code |
| The units of a light's `Intensity` and the conversion of `ColorTemperature`; how `Latitude` and `Longitude` make a direction | One run: a placed spot's light against its pixels; the light manager in the lifted code |
| How the game picks a time table, its weather and a condition's replacement, and when a fixed palette's `IsOverwrite*` flags apply | `ResEnvPaletteTimeTable` and the world's conditions against the game's clock and game data in a run |
| Palettes and time tables no world names; the weather files; `EnvObjSetMgrParam`; the rooms' `EnvParamFile` | Following who names them (game data, actors) |
| Which of `_em`, `_e` and the shader's static options make a material emit | Reading the options from the model, and the shader archive `Shader/*.bfsha.zs` |
| What the values of `ns_emission_select` pick as the source of the emission, and whether the materials with an emission map and no `ns_enable_emission` emit | The shader archive `Shader/*.bfsha.zs`, or a run that draws one |
| Whether a draw uploads the whole matrix palette or each shape's skin list, and how a vertex's own bone index reads | The game's skinning code, or a draw's matrix buffer in a run |
| What a shape's sphere covers, and the space of a smooth-skinned shape's bounds | The vertex positions of a few models against their stored bounds |
| Actor types whose model info gives no model, texture names without a file | Following `$parent` outside the pack; listing the names against `Tex/` |
| `Bake/Scene`, `Bake/Probe`, `Env/*.genvb`, `.bfres.mc`, the collision files | A reader for each; none is needed for the first step |
| What differs in another game version or region | A second dump; Longshot supports one |

## Reading it without the game in the tests

`tests/test_scene_light.py` does it for the lighting (`host/oot_scene_light.c`): placed and rig lights, environment, fog volumes and the baked
list, with `$parent` chains, a mod's file and the palette pack, in both byte orders, every input cut at every length.

The model file's reader, `host/oot_model.c` (`oot_model.h`), is checked the same way by `tests/test_model_reader.py`: a made-up
version 10 file with every structure it reads, names inline and as ids, cut at every length and with each word of it damaged.
The readers are small and testable with made-up files, as `tests/test_heart_containers.py` does: the test builds a
SARC, a BYML with an `Actors` array and a zstd frame itself, with invented names and ids, cuts each at every length,
and compiles the host's reader against them. Nothing from a dump is needed, and nothing made from one may be added.
