# The Vulkan back end (longshot_vk.dll)

> This is the back end's development log from mkw-recomp, kept for its reasons and not updated since. Names and
> defaults have moved: the DLL is `longshot_vk.dll` (`longshot_vk.so` on Linux) and the only renderer (the WebGPU
> renderer in `gpu/render` and `RX_BACKEND`, which picked it, are gone: without Vulkan nothing is drawn); the image and upload code of `vk_image.cpp` and `vk_upload.cpp` is in
> `vk_texture.cpp`; a draw whose pipeline is not ready waits with `RX_VK_PIPE_SKIP=0` (there is no `RX_VK_PIPE_WAIT`);
> `RX_VK_DUMP` takes a present number and writes PNGs; `RX_VK_FRAMEGEN` only turns frame generation off (the Insert
> menu turns it on); the texture budget `RX_VK_VRAM_MB` defaults to a size by the card (2.2 GB on 4 GB to 11 GB on 16: `texture_budget.h`),
> `RX_VK_TEX_MAX_MB` to 1536 and `RX_VK_MIRROR_MB` to a share of the card; and `eden/` carries Longshot's changes.
> The current switches are in [docs/development.md](../../docs/development.md#switches-for-testing-and-debugging).

The game renders through `longshot_vk.dll` (`RX_BACKEND` unset or `vulkan`) instead of the WebGPU renderer in the executable
(`gpu/render`). `host/rx_backend.c` owns the `rx_*` names the host calls. It loads the DLL, passes it the host
functions (`vk_api.h` `MkwVkHost`) and routes the calls to the table the DLL returns (`MkwVkRenderer`). If the DLL
or Vulkan is missing, the WebGPU renderer stays in place.

Why a DLL of its own: it carries Eden's shader recompiler (`gpu/vk/eden`, copied unmodified from Eglantine, with its
SPIR-V back end and NVN2 task/mesh support) and sirit (`gpu/vk/sirit`, v1.0.5 plus Eden's mesh shader ops patch).
Their C++ namespaces (`Shader::`, `Common::`) are those of the WebGPU renderer's suyu copy, so the two cannot be
linked into one binary.

Why Vulkan, after WebGPU:

- **Mesh shaders.** MKW draws high-detail geometry with NVN2 task/mesh programs, about 60 draws a frame. WebGPU has
  no mesh stage (the WebGPU renderer drops them: pop-in, low LODs). `VK_EXT_mesh_shader` runs them as they are.
- **Guest memory in place.** `VK_EXT_external_memory_host` imports the game's pools as buffers. GPU writes land in
  guest memory and CPU writes are seen by the GPU, with no mirrored buffer cache, write-back syncs or upload
  streams (the WebGPU renderer's biggest costs). Hot read-only ranges can later be mirrored to device memory, as
  totk-pc-recomp does.
- **SPIR-V straight from the IR.** No WGSL, no naga, and none of the WebGPU workarounds the WGSL back end carries
  (texture swizzle and border emulation, d16 quantization, storage format casts, vertex pulling).
- **No validation or usage tracking on every call**, and bindless descriptors like NVN's own pools.

Reference: totk-pc-recomp (MIT, `work/ext/totk-pc-recomp`, local clone, read only). It has an NVN-on-Vulkan back end
for TOTK: pools imported as host memory, a recorder thread, graphics pipeline libraries, and a uniform snapshot.

## Status

- Milestone 1 (done, 4649fa5): the device (Vulkan 1.3; the RTX 4060 Ti reports mesh shaders, host memory import and
  graphics pipeline libraries), the window's swapchain, and presents (a clear colour). The replay is a stub that
  completes submissions.
- Milestone 2 (in progress): the replay draws.
  1. Guest memory (done): each NVN pool imported as host memory with a buffer over it (`vk_memory.cpp`). MKW has
     ~2,400 pools at the title, under NVIDIA's ~4,096 allocation limit; merging adjacent pools into one import is
     the fix if that grows. GPU address -> (VkBuffer, offset, device address).
  2. NVN state (done): the record parser and state of `gpu/render/rx_nvn.cpp` carried over (`vk_replay.cpp`);
     submits recorded into command buffers from a ring and signalled on a timeline semaphore (the NVN fences);
     render targets as images by storage address (VMA, GENERAL layout, full barriers); colour / depth-stencil
     clears; the stream's memory writes on the GPU timeline; presents blit the window texture's image to the
     swapchain. Fixed on the way: the present waited on a timeline value another thread had counted but not yet
     submitted, which blocks a single queue for good.
     Open: with draws and dispatches not made, the game stops at the title after ~80 frames (its job system waits;
     no fence wait is outstanding): most likely a compute result it reads back. Draws and dispatches come next.
  3. Shaders: an `Environment` for Eden's recompiler like the WebGPU renderer's `NvnEnvironment`
     (`gpu/render/rx_shader.cpp`: NVN2 control section, code at +0x50, cbuf reads, texture types from the NVN
     texture pool), then the SPIR-V back end; bindings in Eden's layout (`backend/bindings.h`, as its
     renderer_vulkan does).
  4. Textures: block linear and ASTC decode on the CPU (suyu's `video_core/textures` decoders, copied into the
     DLL), BC formats uploaded as they are; render targets as GPU images found by address.
  5. Pipelines: dynamic rendering, NVN state -> VkPipeline, push descriptors.
  6. Present: the window texture's image blitted to the swapchain.
  Note: with guest memory shared, the stream's memory writes (UPDATE_UB, COPY_B2B, SIGNAL_EVENT, REPORT_COUNTER)
  must happen on the GPU timeline (vkCmdUpdateBuffer, vkCmdCopyBuffer, timestamp queries), not on the CPU at replay
  time as the WebGPU renderer does (its buffers are copies). RENDER_COND maps to VK_EXT_conditional_rendering.
- Milestone 3: compute, indirect draws/dispatches, mesh/task draws, copies and clears, counters and queries.
- Milestone 4: performance: device-local mirrors of hot ranges, pipeline libraries and a pipeline cache, a recorder
  thread. Then Vulkan becomes the default.

## Status (Nov 2026): it renders

The replay draws, dispatches, clears, copies and presents. A frame dumped with `RX_VK_DUMP=<present>` is the game's
map screen, right way up and in colour, with its textures crisp.

What it took, in the order it blocked a picture:

- **Pools were imported eagerly** on the first submit (~2,100 NVN pools, tens of seconds). They are imported on
  first use now (vk_memory.cpp).
- **`NVN_FORMAT_RGBA8` (37) was missing** from the table, so the 4K window texture had no `VkImage` at all. The
  RGBA8/RGB8/sRGB family is in vk_formats.cpp now.
- **The window texture is written through a view in another view format** (RGBA8 while the texture says RGBA8), so
  the present path keyed past the image the game actually rendered into: `rendered_at()` finds it by storage, and
  `present()` blits that (vk_image.cpp, vk_replay.cpp).
- **Transfers were not replayed.** `COPY_T2T/T2B/B2T` and `CLEAR_TEX` now use totk-pc-recomp's implementations
  (`sub_resolve`, `buffer_side`, `copy_buffer_image`, `copy_t2t`, `clear_tex`) in vk_xfer.cpp.
- **Textures were decoded into garbage.** The RTX 4060 Ti does not sample ASTC (`textureCompressionASTC_LDR` is
  NVIDIA's gap), and MKW's map, terrain and character art are ASTC, so every one is decoded on upload. The first
  version hand-rolled the block-linear unswizzle and used totk-pc-recomp's decoder: the result had the right colours
  in the right places but every detail shredded into block-sized noise (text unreadable, a dither lattice over flat
  areas). Dumping a decoded texture (a switch of the time, since removed) showed the corruption was already there, before
  any draw. The fix is to stop guessing: `gpu/vk/vk_upload.cpp` now calls suyu's own `Tegra::Texture::UnswizzleTexture`
  and `Tegra::Texture::ASTC::DecompressSerial` (`gpu/third_party/suyu/video_core/textures/`), the exact pair the
  working WebGPU back end decodes with in rx_texture.cpp. Those two files are built into `mkw_vk.dll` now
  (nx2/build.py `vk_sources()`, with suyu's root on the include path). The dumped map texture is pixel-crisp
  afterwards, "WORLD MAP" and the course names legible.
- **Backface culling threw away every triangle.** The viewport is flipped with a negative height to turn NVN's
  +y-up NDC into Vulkan's y-down, which already reverses the screen-space winding, so NVN's front face maps
  straight across; telling Vulkan the opposite (as the code did, "the flipped viewport mirrors the winding") culled
  the scene and left a black frame. `RX_VK_NOCULL` was what proved it: 199,300 distinct colours instead of 1.
- **Image cache is budgeted**: least-recently-used images are retired past `RX_VK_VRAM_MB` (2048 default) and
  destroyed a few frames later, when recorded work cannot still read them (vk_image.cpp `sweep_images`). Texture
  churn had taken the cache to 583 images and climbing.

## The crash at `mkw_vk.dll+0xeb45e`, solved

Not a race. The DLL's include path had suyu's root (`gpu/third_party/suyu`, added for its texture decoders) before
`gpu/vk/eden`, so `#include "shader_recompiler/shader_info.h"` found suyu's copy, whose `Shader::Info` lacks Eden's
`nvn_mesh_stage` and `uses_quad_shuffles`. Objects compiled before that change (Eden's recompiler) and after it
(`vk_draw.cpp`) disagreed on the layout of `Info`, and the descriptor walk read a garbage vector at `this+0x238`. The
object cache leaves `-I` folders out of its keys, which is why nothing rebuilt to show it. nx2/build.py now puts
Eden first and carries `-DMKWVK_INCLUDES=2` so the keys change with the order. (The "descriptor list is not host
memory" guards added while chasing it refused every draw and are gone.)

## The renderer after the rewrite (Nov 1 evening)

Designed after totk-pc-recomp's runtime/vk_*.c (MIT) and Eden's renderer_vulkan, both read in full for it:

- **Textures** (`vk_texture.cpp`): one `VkImage` per texture storage with every level and layer, keyed by storage
  address, size, levels, layout and format class (bytes per block for colour, the family for BC / ASTC, the format
  for depth): a texture rendered as RGBA8 and sampled as RGBA8_SRGB is one image (`MUTABLE_FORMAT`). Views per use:
  sampled (the shader's type: 1D/2D/3D/cube/arrays, NVN swizzles, X formats' alpha one), attachments (one level and
  layer; 3D slices through `2D_ARRAY_COMPATIBLE`), storage. Uploaded at first use and again when the CPU wrote the
  storage (page write generations, `vk_memory.cpp`, from the host's soft write watch); not once the GPU wrote the
  image, unless the texture was finalized since. ASTC is decoded on the GPU by Eden's `astc_decoder.comp`
  (`host_shaders/`, with the Switch 2 tiling), straight from the block-linear storage; other formats are unswizzled
  on the CPU into the staging memory. Huge textures leave out top levels (`RX_VK_TEX_MAX_DIM` 2048,
  `RX_VK_TEX_MAX_MB` 512: the terrain arrays are 8192 x 8192 x 68 ASTC, 24 GB as RGBA8). New images are cleared.
  An LRU budget (`RX_VK_VRAM_MB`, 4096, less when `VK_EXT_memory_budget` says the process is near its share). On a
  Mac's unified memory that share is not the driver's (Metal's recommended working set, 53 GB of a 64 GB Mac) but the
  least of it, RAM less the process's CPU memory less a quarter for the rest of the Mac, and what the GPU holds plus what
  the system has available less an eighth of RAM kept available (`unified_budget.h`; `RX_VK_UNIFIED_BUDGET=0`: the
  driver's); past 90% of it the spare capture buffers and idle staging are not kept, and a `vk: unified memory` line
  says what holds the GPU's memory, the renderer's blocks or Metal's own, as it moves.
  Images are VRAM only (`requiredFlags`): VMA's fallback to system memory is what ate the user's RAM once.
- **Uploads never end a pass**: each recording has a second command buffer, submitted right before it, for uploads,
  new images' layout changes and mirror syncs.
- **Passes** stay open while the targets stay; clears run inside them (`vkCmdClearAttachments`, cut by the scissor,
  a full-screen triangle for channel masks); a target the fragment shader does not write keeps its texels (write
  mask 0); duplicate attachments are left unattached; draws without targets get the viewport's area.
- **Count draws** (an indirect draw with a count buffer) go to `vkCmdDraw(Indexed)IndirectCount` where the device has
  `drawIndirectCount`, which MoltenVK built from `main` at 5189f8de or later has (MoltenVK PR #2775): it draws them
  itself. On macOS where it has not (MoltenVK 1.4.2, whose two functions are empty: the draws were dropped), their records
  are rewritten first (`count_draws.h`, `shaders/count_draws.comp`): outside the pass, between two full barriers, a
  dispatch copies the records under the count the GPU reads into the recording's arena and zeroes the rest up to
  maxDrawCount, which a plain `vkCmdDraw(Indexed)Indirect` then draws, each record with its own draw index. A pass break a
  count draw; a `vk: count draws` line with the frame statistics counts them (`RX_VK_COUNT_REWRITE=1`: the rewrite on a
  device with the feature too, to compare). Windows and Linux call the driver's count draw on every device, as before.
  The mesh fallback's count draws (no dispatch takes a count) use the same shader
  (`count_draws::mesh()`: a record's count word copied, then `{count, 1, 1}`, `{0, 0, 0}` past the count) on every device
  the fallback draws on: then, in one pass break, each record runs its task and mesh dispatches as a single draw does, with
  draw index `i` pushed (`MESH_DRAW_ID_PUSH_OFFSET`: a GLCompute stage has no `DrawIndex`) and its own record as the task's
  first, the allocator kept so its draw command covers only its records, and one `vkCmdDrawIndirect` of maxDrawCount
  commands draws them in record order (`fallback_record_count`). On a device without `provokingVertexLast` (MoltenVK) a
  fallback triangle program that depends on the provoking vertex draws its commands, a single draw's header or a count
  draw's maxDrawCount, as `vkCmdDrawIndexedIndirect` records (20 bytes, first instance 0) through a static list that puts
  each triangle's last corner first (`provoking.h`). The list covers what the draw's records area holds, growing with the
  area within the renderer's allowance; where it is held back, the header's area word is what the list covers, so the
  corners past it are cut and the census counts them (`provoking_fallback`; the `vk: provoking vertex` line counts the cut
  draws).
- **Mesh fallback batches** (MoltenVK only; `mesh_batch.h`, `RX_VK_MESH_BATCH`): each fallback draw ends the pass for its
  argument conversion and dispatches, which on Apple's tile GPUs stores and loads every attachment. Instead, the first
  fallback draw of a pass opens it in a secondary command buffer; a later fallback draw on the same targets joins it when
  no draw of the pass may write memory, its program may not either, and it samples no attachment the pass wrote: its
  conversion and dispatches go into the primary, before the pass (whose rendering is begun only when it ends), into a
  records set of its own (sized as the set it would use, so the same area and rotation), and its draw into a new segment
  (secondary command buffer). When the pass ends, the primary begins the rendering
  (`VK_RENDERING_CONTENTS_SECONDARY_COMMAND_BUFFERS_BIT`), executes the segments and ends it. Each segment begins as the
  pass would begin without batching (its written and sampled targets from nothing), so the hazard rule decides alike, and a
  draw sampling an attachment written in an earlier segment makes its segment a pass of its own, after a full barrier: every
  read sees what it sees without batching. What a draw keeps bound is carried into each new command buffer
  (`desc_carry`). A `vk: mesh batch` line with the frame statistics counts the batches, the pass ends saved and the refusals.
- **Quads** have no Vulkan topology: each becomes two triangles, `{v0, v1, v2, v0, v2, v3}` (`quad_draws.h`), drawn as a
  triangle list. A direct quad draw's indices are made in the recording's stream. Pipelines provoke the last vertex where
  the device has `VK_EXT_provoking_vertex` (NVN's convention); on Apple without it (MoltenVK 1.4.2 offers it only with
  Metal's private API) each triangle is rotated, its winding kept, to `{v2, v0, v1, v3, v0, v2}`, so the first vertex
  provokes the same corner. An **indirect** quad draw (with or without a count, every driver) has its records rewritten
  first (`shaders/quad_draws.comp`), outside the pass between full barriers, into indexed triangle-list records that one
  `vkCmdDrawIndexedIndirect` of maxDrawCount records draws, each record with its own draw index: a non-indexed record over
  a device-wide pattern of quads (sized from the streams' vertices, grown on demand), an indexed one over triangles a
  dispatch makes from its indices into a device-wide buffer of one slot a phase of firstIndex used (at most 4, each
  6 ceil(K / 4) indices for the draw's K-index extent), only for the quads the records use. Records past the count are
  zero and never read. Primitive restart is not applied to quads, on either path. A `vk: quad draws` line with the frame
  statistics counts them, those whose fragment program reads a flat input or the primitive id, the pass breaks, those
  left out, and records the pattern or the index extent could not hold (counted on the GPU).
- **Descriptors**: one set in Eden's order, pushed (`VK_KHR_push_descriptor`) when it fits (on MoltenVK not a set with a
  storage buffer table, a stage with more than 8 storage images and storage texel buffers, or a stage with more buffers,
  textures or samplers than the Metal function's own tables leave it, `vk_vendor.h` `set_for_tables`: Metal takes 8
  read_write textures a function outside an argument buffer, buffer, texture and sampler indexes up to 30, 127 and 15, and
  MoltenVK keeps the top buffers for its own; its sets there are update-after-bind layouts, so Vulkan's per-stage limits
  for them are its argument buffers'; nor a program whose SPIR-V reads a storage buffer's length, `set_for_lengths`:
  MoltenVK leaves a pushed buffer's length 0); storage images, texel buffers, custom border colours, min/max samplers.
  Handles resolve once a recording (`handle_hits`).
- **Pipelines**: whatever Vulkan 1.3 and `VK_EXT_extended_dynamic_state3` take as dynamic is dynamic; graphics
  programs are translated and pipelines built on worker threads (`vk_jobs.cpp`). A draw whose program or pipeline
  is not ready is left out when its targets hold an earlier frame's picture and waits otherwise (TOTK's
  `TOTK_PIPE_SKIP` rule; `RX_VK_PIPE_WAIT=1` always waits). The pipeline cache persists (`cache/longshot_vk_pipelines.bin` in
  the game folder); on MoltenVK, which locks a pipeline cache across each compile, every preparation worker compiles with a
  cache of its own, merged into it after (`worker_caches.h`), and the cache's files are neither read nor written (`vk_vendor.h`
  `pcache_no_load`: a saved MoltenVK cache is compiled again one library at a time as it is read; `RX_VK_PCACHE_LOAD=1`).
  On MoltenVK the translation also bounds how deep SPIRV-Cross can nest one expression (`Profile::bound_forwarded_depth`,
  `eden/.../backend/spirv/msl_depth.h`): it prints a value used once inside its user's expression, Metal's compiler refuses
  more than 256 nested brackets (4 variants of a compute program were not made in a Mac start), and its own limit of 64
  dependencies does not hold through a call; a value that would nest deeper than 32 instructions is stored to a Function
  variable and loaded back (`tests/test_msl_depth.py`). Only reads SPIRV-Cross certainly makes count toward a temporary:
  a vector's scalar extracts merged into one swizzle or never used read it once, and the first model, which counted every
  user, missed such chains. `tools/msl-shape.py` prints a failing program's nesting without its code. A Mac start still failed
  with both (`program_source:2591:1025`): column 1025 is 1024 spaces in, a brace 256 scopes deep, and Metal counts braces apart
  from brackets. SPIRV-Cross prints every selection, switch and loop construct, and the rest of a block after a conditional break
  or continue (`else`), as a scope 4 spaces deeper, so on MoltenVK the translation also bounds how deep a function's control
  flow nests (`Profile::bound_scope_nesting`, `eden/.../backend/spirv/msl_scope.h`): a construct past half of 128 levels in a
  function deeper than that is moved into a function of its own, its values passed in, the values it makes for the rest stored
  through Function variables, and a code saying which way it left (`tests/test_msl_scope.py`;
  `reports/2026-11-14-compile-gaps.md`).
- **Uniform updates** (`UPDATE_UB`) go to guest memory at the end of their recording; draws after one bind a copy
  of the range with it applied (`ub_overlay`).
- **Buffer updates** (the stream's GPU-timeline writes: events, uniform updates, `gpu_write`) are recorded through
  `cmd_update_buffer`. On MoltenVK the bytes go into the recording's stream and are copied from there: MoltenVK 1.4.2
  stages a `vkCmdUpdateBuffer`'s bytes in its command pool's temporary buffers, and every direct draw whose pipeline
  reads the draw index zeroes the first word of the temporary buffer its own draw index lies in (`MVKCmdDraw.mm:212`),
  so an update staged there lost its first word before the GPU copied it (`reports/2026-11-14-copy-race.md`, CR-01).
  MoltenVK fixed it after 1.4.2 (bc0d5bf733, in `main` at 5189f8de); the copy stays on every MoltenVK, keyed on the
  driver, not its version. Elsewhere `vkCmdUpdateBuffer` as before.
- **Direct draws that read the draw index** (a program whose `Shader::Info` loads `DrawID`, which the SPIR-V back end
  declares as `DrawIndex`): on MoltenVK `draw()` records them as a one-record `vkCmdDraw(Indexed)Indirect` from the
  recording's stream, the record holding the direct draw's own parameters (`drawid_direct.h`). MoltenVK 1.4.2 writes a
  direct draw's draw index into the first word of its temporary buffer, not its own (`MVKCmdDraw.mm:212`, `:495`), so the
  draw read a stale index; its indirect draws write theirs (`reports/2026-11-14-drawid-direct.md`, DI-01: 0 stale of
  3,744). Tessellated draws (direct: DI-01 read 0; indirect: about 135 MB of GPU memory a draw), fans (MoltenVK writes
  their index) and a first instance without `drawIndirectFirstInstance` stay direct, counted; a `vk: direct draws reading
  the draw index` line with the frame statistics counts them. Every other driver records the direct draw as before.
- **Fans on MoltenVK** (`fan_key.h`): a graphics pipeline is keyed by its topology's class and built with the topology of
  the draw that first asked for it; the topology is set per draw. MoltenVK 1.4.2 converts a fan by the pipeline's static
  topology instead (`MVKCmdDraw.mm:183`, `:456`, `:731`, `:1052`) and draws a dynamic `TRIANGLE_FAN` as a triangle list
  (`mvk_datatypes.mm:507`), so a fan drawn with a pipeline a list or strip made is drawn as a list, and a list or strip
  drawn with one a fan made is converted as a fan (NVN's `POLYGON` is drawn as a fan). So on MoltenVK a fan has a key of
  its own (`pipeline_class`: the pipeline key, the last-two cache and the vertex input library's key), and its pipeline is
  built as a fan; the pipeline notes kept before are not used there (`program_cache_stamp`'s word "fank"). MoltenVK's
  other static-topology decisions follow the class (the Metal pipeline's topology class, point sizes, line widths, cull
  state), which the key already holds. Every other driver keys as before. A census registers every whole pipeline by its
  handle and static topology and compares each triangle draw with the pipeline it binds: a `vk: fans on MoltenVK` line
  with the frame statistics and at close counts the fans (polygons among them), those drawn wrong either way (0 with the
  key), the pipelines drawn both ways and the pipelines built as fans. Other drivers print nothing.
- **Indirect fans of more than one record on MoltenVK** (`fan_indirect.h`): MoltenVK 1.4.2 converts all of an indirect
  fan draw's records into one temporary index buffer, each record's 3(n−2) triangle indices from its own first index
  (first vertex for a plain draw), a thread a record (`MVKCmdDraw.mm:731`, `:1052`, `:1122-1211`), so records closer
  than that write over each other's indices and are drawn from them. So on MoltenVK such a draw is recorded as one
  `vkCmdDraw(Indexed)Indirect` a record, record i read from its own address (a count draw's records rewritten first,
  `count_draws.h`, also where the device has `drawIndirectCount`); each MoltenVK command has its own temporary, so each
  record is drawn as MoltenVK draws it alone. A program that reads the draw index keeps its one call (a call a record
  would give every record draw index 0), logged at error level. Each record then costs what one MoltenVK fan call costs
  (a compute dispatch that restarts the Metal render pass, two for a plain draw, and a 128 Ki-index temporary). A
  `vk: indirect fans on MoltenVK` line with the frame statistics counts them. Other drivers record and print as before.
- **The VRAM mirror** (`vk_memory.cpp`, TOTK's): pools bound as buffers get a device-local copy at the next
  submission; CPU-written pages are copied in at each submission's first use, GPU writes go back to guest memory at
  its end. `RX_VK_MIRROR=0` turns it off, `RX_VK_MIRROR_MB` (3072) is its budget.
- **Mesh shading**: `NOP_DRAW_MESH` records NVN2's DrawMeshTasks*; programs whose code writes the internal stage
  buffer are the task / mesh stages (marked in their headers as Eden's GraphicsEnvironment does). Unverified.
  The host prints the first three calls of each NVN mesh call and every 20,000th of each (`nvn: DrawMeshTasks…`), and a
  `vk: mesh draws` line with the frame statistics counts the game's mesh draws by kind (direct, indirect, with a count),
  those drawn by path (native, the compute fallback), the batches, and the fallback's draws left out by reason. On the
  fallback each program has a census row (`emit_spirv.h` `MESH_FALLBACK_CENSUS_WORD`, an address in the records' header)
  where its stages count what they cut: mesh workgroups past `task_cap`, slots past `MESH_FALLBACK_CAPACITY`, records past
  the area; `vk: mesh fallback cuts` sums them and names the programs that cut something.
- **Frame interpolation** (`vk_framegen.cpp`, `RX_VK_FRAMEGEN=1`): the WebGPU renderer's, ported to GLSL
  (`shaders/`, compiled with glslang): made frames between the game's, shown evenly by a display thread.
- **Headless**: without a window presents render offscreen; `RX_VK_SHOTS=<dir>` writes every `RX_VK_SHOT_EVERY`-th
  as a PNG. `work/run-vk.ps1` runs it (refuses while Siege runs, stops past `-MaxGB` of working set);
  `work/vksum.py <run>` summarises the log.
