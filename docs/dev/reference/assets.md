# Mods' assets: textures, models and animations

How a mod's images, models and animations become files the game reads (the author's guide is
[assets/modding/docs/assets.md](../../../assets/modding/docs/assets.md)). Everything is made on the player's PC from the mod's files and the
player's own game, kept in `modcache/`, and never leaves the PC. Read on a PC with the game (2026-11-20); nothing here
quotes game data beyond names, field offsets, format codes and counts. **C** confirmed from the game's files, **I**
inferred, **G** to confirm in a game run.

## Where it happens

| Step | What | Code |
|---|---|---|
| Content stage (start, before the game's first file) | declarations checked; a skin's images copied into the stage's folder (`skins/`); a model's PNG textures made BNTX files (`romfs/Tex/`); animation files served as zstd frames (`romfs/Model/<word>_<id>_A<n>.anim.bfres.zs`); the pack spec's `skin-model`, `skin`, `model` and `anim` lines and the ModelInfo and Animation component patches | `host/mod_content.c`, `host/modapi/content.c` |
| Merged-file step (after the layers, before the size table) | a new actor's pack, then: its model of the mod's checked (before the pack is served); its skin made (the copied model renamed, the images as BNTX); its animation files checked against its model | `host/romfs_merge.c` with the makers `host/mod_assets.c` (hooks the content stage sets: `romfs_merge_assets`) |
| Size table | the made files sized by `restbl_estimate` (bfres ×10.7, bntx ×3.65, + 8 KiB) | `host/restbl.c`, `host/mods.c` |
| The author's PC | `longshot-mod anim` (glTF → animation file), `skeleton --game`, `check` | `assets/modding/packages/mod-tools/lib/assets.js` |

Made files are keyed by what they are made of (the spec, the copied model's bytes, each image's, each game texture's;
the animation files' and the model's bytes in the pack's key), so a start with the same files makes nothing. A model's
check and the animations' check are kept in the pack's record and said again at each start.

## Textures: BNTX 4.1.1 of the Switch 2 (`host/bntx_write.c`)

| Finding | Conf. |
|---|---|
| One texture a file: header `BNTX`, version 4.1.1, BOM, alignment shift 12, platform `Ounc`, the info pointer array at 0x198 after a 0x140-byte memory-pool area, `_STR` at 0x1a0 (a count, an empty string in its padding, the name), a one-key `_DIC` (root: ref -1, left 1; the key's node: its first set bit, left 0, right 1), the BRTI (0xa0 bytes, then 0x100 of texture and 0x100 of view runtime area, then the level pointers), `BRTD` at 0xff0, the data at 0x1000, the relocation table at the next 4 KiB: two sections (structures; pointers into the data) | C: `bntx_write_tiled` re-made 373 of 373 sampled game textures byte for byte from their data |
| BRTI fields: flags 0x09, 2D, levels, format (channels << 8 \| type: 1 unorm, 6 sRGB), access 0x21, size, block height log2 at +0x34 (the game's own pick 0 to 4: not always NVN's rule), +0x38 = 0x000100c9, image size, alignment 0x200, channel sources, view 1 | C |
| Block-linear in the Switch 2's GOB (the Tegra X1's with offset bits 5 and 6 swapped); levels one after another in whole blocks, each level's block height lowered to its rows (NVN's `adj_tile`) | C (level offsets match the files; the renderer's decoder reads them) |
| Written: R8G8B8A8 and BC7 (bc7enc), unorm or sRGB; mips by a 2x2 box (sRGB in linear light); block height by NVN's rule (rows × 1.5) | C (game-free tests) / G (the game samples them as written) |
| A skin's format: the game texture's colour space and channel sources kept (`Tex/<name>.bntx.zs` as the layers serve it) | I |

## Models: BFRES 10.4 (`host/bfres_edit.c`)

| Finding | Conf. |
|---|---|
| Header `FRES    `, 10.4.0; the file's name pointer at 0x20 (its chars' offset at 0x10); models at 0x28, the count at 0xdc; the string pool's empty string at 0xd0, its size (from `_STR`) at 0xd8 | C (200 of 200 sampled models) |
| FMDL: name +0x08 (= the FmdbName), skeleton +0x18, materials +0x38, their count +0x6c; FMAT 0xb0 bytes, its texture names an array of string pointers at +0x20, the count at +0xa2; FSKL: bones +0x10, count +0x38; a bone 0x58 bytes: name +0, index +0x20, parent +0x22, flags +0x2c (bit 12: Euler XYZ rotation), scale +0x30, rotation +0x3c (4 floats), translation +0x4c | C |
| Every texture name pointer is relocated in section 0 (the structures), and names a string of the model's own pool | C (200 of 200) |
| The pool ends where section 0 ends; the GPU buffers start at the next 4 KiB (room after the pool in 93%, none in 7%). The "unknown blocks" EDKA, XETP, HJVZ are not blocks: byte patterns in the vertex data | C |
| A rename adds strings in the room after the pool (the pool's size, count and section grown) or, with no room, after everything before the relocation table (which moves; the header, the `_STR` block and the zero-size sections after it follow) | C (every other byte and pointer unchanged, 200 of 200) / G (the game takes the moved form) |
| A skin keeps FmdbName and changes ModelProjectName (the file `Model/<word>_<id>.<fmdb>.bfres.zs`, the model inside still named fmdb) | G (that nothing else is found by the project name: ModelVariationAnims' colour frames, sub-models) |

## Animations: FSKA in BFRES 10.4 (`lib/assets.js` writes, `host/mod_assets.c` checks)

| Finding | Conf. |
|---|---|
| An animation file: `FRES` with no model, skeletal animations at 0x58, their dictionary at 0x60, their count at 0xe2; dictionaries in a BFRES have no magic (a BNTX's say `_DIC`) | C |
| The dictionary is nn::util::ResDic's radix tree: `resDic` gives the same nodes as all 252 dictionaries of 60 animation files and 200 models | C |
| FSKA 0x50 bytes: flags (bit 2 looping; 0x100 / 0x200 scale mode; 0x1000 Euler, 0x2000 quaternion rotations), name, path, bind skeleton, bind index array (0xffff in every file: bound by name), bone animations, user data, frame count +0x40, curve count +0x44, baked size +0x48, bone count +0x4c | C (flags, layout) / G (baked size: the game's rule not found; written as an upper bound) |
| A bone animation 0x38 bytes: name, curves +0x08, base values +0x10, flags +0x28 (base 0x08 scale, 0x10 rotation, 0x20 translation; curve bits 6-8 scale, 9-12 rotation, 13-15 translation; 24-27 scale one, volume one, rotation zero, translation zero), +0x2c the rotation's and translation's first curve slots (3, then 6 for Euler or 4 for a quaternion), the curve count, the base translation's index; +0x30 its first curve's index in the animation | C |
| A curve 0x30 bytes: frames, keys, flags (frame type bits 0-1: float, 1/32 16-bit, 8-bit; key type bits 2-3; 0x80 a quaternion key of 4 floats; 0x4000 always; 0x0400 / 0x0800 with quantised keys), key count, its value's offset (scale 0x04, translation 0x10, rotation 0x20), start and end frames, then scale and offset for quantised keys. A key of a scalar curve is a value and its slope (Hermite), not 4 cubic coefficients | C |
| Written: quaternion rotations (flags 0x2200), 16-bit frames and float keys (0x4001; 0x4081 for the quaternion), a key every frame (slopes from the neighbours), base values only for the parts the glTF animates | C (the game has these kinds) / G (that a part left out of the base values is the skeleton's) |
| Which of several AnimationResources a clip's name is taken from | G |

## What a game run has to confirm

In this order (the plan's phase-0 spikes first; each one game run with the user's yes; a run of
`tests/game-features/assets` covers the first three in one go):

1. **A copied model under a new name** (spike S-A): an actor whose ModelInfo names `Model/<word>_<id>.<fmdb>.bfres.zs`, a
   copy of the game's model made on the PC: it loads (a plain zstd frame without the dictionary, the size table's
   estimate for a new `.bfres`), the actor shows, its colour frames (ModelVariationAnims) still apply.
2. **A renamed texture** (spike S-B): that copy's material naming `Tex/<word>_<id>_0.bntx.zs`, a copy of the game's own
   texture under that name: the texture is found by name and the renamed string is used; both rename forms (room after
   the pool, and the table moved).
3. **A BNTX we write** (spike S-C): RGBA8, then BC7, sRGB and unorm, under that name: shown right side up, not
   scrambled (the Switch 2 tiling), mips sampled, colour space right.
4. A skin end to end (`assets/modding/examples/red-cucco`): the red body on the copy only; the original cucco unchanged; the time
   of the first start's encode (in the log: "skin made ... ms").
5. A model of the mod's (`content.model`): shown, lit and shadowed, culled right, its LODs; the bone report matches what
   the components need.
6. Animations (`assets/modding/examples/puffed-cucco`): the mod's `Wait` played in place of the game's (with `order: "first"`, or
   else `"last"`); a bone part the clip leaves out keeps its rest pose; looping; root motion and events of the game's
   clips unchanged. The Euler XYZ order `skeleton --game` assumes (R = Rz Ry Rx) gives the rest pose the game shows.

## Next: new states in the animation state machine (phase 3b)

Not built: it needs an ASB 0x41B reader and writer that is byte-exact over every one of the game's 919 ASB files before
any is changed (as host/mod_ainb.c is for AINB), and no such check has been made yet. What is known: `AS/<name>.root.asb.zs`,
named by the ActorParam's `ASRef`; version 0x41B, the layout the EPD wiki documents for 0x41B (dt-12345's `asb` library and
TKVSC-Team's fork read TotK's 0x417; their licences not checked); it names clips by string and exposes commands
(`cmd_Wait`...) the behaviour trees call; 334 distinct ASBs, shared by actor families. The plan: a copy of the copied
actor's ASB (made on the player's PC) with a node that plays a new clip name and a command for it, `ASRef` set to the
copy, and `content.actor({ asb: { add: [{ command, clip, loop, blend }] } })`, its tests a made-up ASB round trip with
the untouched sections byte-equal. With 3a, a mod can already replace clips the state machine plays.

## glTF to BFRES (design)

Not built. A converter on the player's PC, template-based, as the skins are: `model({ id, gltf: "models/lamp.glb",
template: "Obj_Lamp" })`; the mod ships its glb (mesh, UVs, weights by bone name, images, clips), and the start makes a
BFRES 10.4 from the template actor's own model (its skeleton, materials' shader assigns, options and parameters, its
vertex attribute layout) with the author's geometry put in.

- **Pieces**: a vertex buffer writer in the template material's attribute layout (`_p0 _n0 _t0 _u0 _i0 _w0`: positions,
  normals, tangents (mikktspace), UVs, bone indices remapped to the template's FSKL by name, weights); index buffers;
  bounding boxes and spheres per shape and LOD; LODs (meshoptimizer); materials cloned from the template's; textures by
  the skins' BNTX writer; FSKA from the glTF's clips by `lib/assets.js`'s writer. Libraries: cgltf (MIT), meshoptimizer
  (MIT), mikktspace (zlib), all to vendor under third_party with their provenance.
- **Open questions** (each a reversing pass over the game's FSHP and FVTX of 10.4, and a game run):
  - Whether a shape carries precomputed meshlet / cluster data for the NVN2 task and mesh programs the game draws with
    (the game's shader archive has mesh programs), and its layout; meshoptimizer builds meshlets, but the format must be
    known first. The three "unknown blocks" of the earlier notes are not blocks (above), so the data, if any, is inside
    the shapes' own structures.
  - FVTX's buffer layouts and formats in 10.4 (attribute formats, strides, the memory pool's offsets), FSHP's LOD and
    sub-mesh tables, the bounding and culling data the renderer reads.
  - Materials whose parameters expect textures the glTF lacks (a neutral flat normal, white AO).
  - The size table's estimate for a large model (×10.7 of its size) against the game's model heaps.
- **Size**: some 4-6k lines and a reversing pass; small only if shapes carry no mesh-program data.
