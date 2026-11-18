# Ray tracing

Longshot can ray trace four effects over the game's own frame: ambient occlusion, sun shadows, global illumination (one
diffuse bounce) and reflections. The game's renderer is left as it is. The scene's geometry is kept as Vulkan
acceleration structures, and each effect enters the frame where the game computes the same thing: AO and sun shadows in
the game's screen-space light mask, the bounce light and the reflections inside the game's own lighting programs.
Everything is off by default.

The code is in `gpu/vk`: `vk_rt.h` (the interface), `vk_rt_scene.cpp` (the acceleration structures), `vk_rt_mask.cpp`
(AO and sun shadows), `vk_rt_gi.cpp` with `rt_gi_spirv.h`, `vk_rt_refl.cpp` with `rt_refl_spirv.h`, `vk_rt_lamps.cpp` with `rt_lamp_spirv.h`, and the shaders
`gpu/vk/shaders/rt_*`. The head of each `.cpp` file describes its pass and its switches.

## Turning it on

The Graphics tab has a **Ray tracing (Experimental)** section with six rows: Ray-traced ambient occlusion, Ray-traced sun shadows,
Ray-traced global illumination, Ray-traced reflections, Ray-traced lamp shadows and Ray-traced lantern lights (ours: [Lantern lights in the picture](#lantern-lights-in-the-picture); in its deferred way, the default, it needs only a GPU with ray tracing; injected, it needs global illumination on). Whether each is on is read once, at the
start, so turning one on or off applies after a restart. The AO's row has quality steps in place of On: Low, Medium, High
and Ultra, which apply at once ([The AO in the game's SSAO image](#the-ao-in-the-games-ssao-image)); the others are Off or
On. A further row, **Reflections: max roughness** (Low, Medium, High, Max), sets how rough a surface may be and still
reflect the scene; it applies at once ([Reflections](#reflections)).

A last row, **Ray tracing: show** (Off, On), and the <kbd>F8</kbd> key flip between the ray-traced picture and the game's own
while the game runs, for comparing them by eye ([Showing the game's own picture](#showing-the-games-own-picture)). For developers,
**Ray tracing: view** and <kbd>F7</kbd> step through each part's own picture alone ([Viewing one part](#viewing-one-part)). **Ray tracing: look settings**
opens a sub menu of the look settings (the strength, reach and warmth of our lights, the sun shadows' softness and smoothing, the occlusion and the bounce light), and <kbd>F4</kbd>,
<kbd>F5</kbd> (down) and <kbd>F6</kbd> (up) choose and step them while the game runs: [Look settings](#look-settings).

`RX_VK_RT=<bits>` sets them for one run and replaces the rows: 1 AO, 2 sun shadows, 4 GI, 8 reflections (15: all
four), 16 lamp shadows, 32 the lantern lights (ours; in the injected way, `RX_VK_RT_DI_WAY=inject`, it needs bit 4: 32 alone is dropped and the log says so; the deferred way, the default, takes the [guide buffers](#guide-buffers) and needs no other bit; 63: all); `0`: all off, whatever the rows say.

The game draws its plants with mesh shaders, whose output can only be read back through the compute fallback: the
plants are put in the structure by running that fallback for capture alone, in both mesh modes (see
[Mesh-shader foliage](#mesh-shader-foliage)). Their sun shadows are traced in both modes. `RX_VK_MESH_SHADERS=compute` draws them through the
fallback too; it costs about 1.3 ms of GPU a frame at 4K on its own, and changes the program cache's stamp, so its first
run translates the programs again.

The first start with GI or reflections on also compiles the lit programs' pipelines again, since their fragment modules
are changed. With every pipeline prepared before the title (`RX_VK_LOAD=start`) that is a long "Preparing shaders"
window (about 3 minutes for GI alone was measured); with `RX_VK_LOAD=create` pipelines are compiled when first drawn,
which shows as missing objects for the first seconds in each new place. The results stay in the pipeline cache.

### Showing the game's own picture

**Ray tracing: show** (Graphics tab, after the other Ray tracing rows) and <kbd>F8</kbd> (any time the game has the focus; the
key cannot be bound to a game button) switch the effects that are on between the traced picture and the game's own, at once.
On at every start: the row is not saved. With no Ray tracing row on (and no `RX_VK_RT`) the row and the key do nothing and
cost nothing. Off, as the same part with its row off: AO and sun shadows write nothing into the light mask (the game's
own SSAO and shadow values stay; the pass does not run, so after more than two frames hidden its history starts again, as after a loading screen, and the
sun gate takes the return as a camera cut), global illumination makes no light (the lit programs sample the black texel, as
`RX_VK_RT_GI_CTL`'s `off`), lamp shadows trace nothing (the answer is 1: the game's lamp light, as `RX_VK_RT_LAMPS_CTL`'s `off`), reflections trace nothing (every lookup is the game's, as `RX_VK_RT_REFL_CTL`'s `off`; the kept
picture is made again on the first frame back, whose hits are lit flat). The acceleration structures keep being built, so
showing the rays again takes one frame. The game's own work is never skipped when a row is on, so nothing has to be put back.
`vk: rt: shown on|off` is logged at each change; there is no on-screen notice (the row shows it in the menu).

### Viewing one part

For a developer who wants to check one part alone: **Ray tracing: view** (Graphics tab, after Ray tracing: show) and
<kbd>F7</kbd> (any time the game has the focus; the key cannot be bound to a game button) step, while the game runs, through
Off (the normal picture), AO, Sun shadows, Lamps, GI, Reflections and, ours, the [guide buffers](#guide-buffers)' Normal, Roughness, Albedo, F0 and Guide coverage. Each shows one picture of that part alone in place of the
traced picture. Off at every start (the row is not saved),
applied at once, and `vk: rt: view now <name>` is logged at each change. A part that is off (its `RX_VK_RT` bit not set) is
skipped by the key, and the menu moves on over it. With Ray tracing: show Off no view is shown, and with no part on the row
and the key do nothing.

| View | Picture | Switched while the game runs |
|---|---|---|
| AO, Sun shadows | the traced term alone, as grey, written over the scene's colour by a pass of our own (below) | yes; nothing is made at the start, nothing recorded unless shown |
| Lamps | the direct light of the game's lamps on a white surface, each with its traced shadow (below) | yes; needs the lamp list read: `RX_VK_RT_LIGHTS=1` at the start (or bit 32, which reads it) |
| GI | `gi`, the light the lit programs get, as `RX_VK_RT_GI_CTL`'s `view=gi` | yes; its pass and pictures exist whenever GI is on |
| Reflections | `refl`, as `RX_VK_RT_REFL_CTL`'s `view=refl` | only with `RX_VK_RT_VIEWS=1` at the start |
| Normal, Roughness, Albedo, F0, Guide coverage (ours) | one of the [guide buffers](#guide-buffers) the lit programs store, or what each pixel has of them, written over the scene's colour by a pass of ours | yes; they need the guides on (the lantern lights' deferred way, or `RX_VK_RT_GUIDES=1`) |

**AO, Sun shadows and Lamps are pictures of their own** (`gpu/vk/vk_rt_show.cpp`, `shaders/rt_show_term.comp` and
`rt_show_lamps.comp`). The mask part's `RX_VK_RT_DEBUG=ao|shadow` pictures are not: they are written into the red, green and
blue of the game's light mask, which the game's lit programs then light the scene with, so the characters' and the glowing
materials' own terms (emission, character lighting) still show on top, and what is in shadow is not shown cleanly. Ours is a
compute pass that writes the picture over the scene's colour, at the point of the frame where the scene part's debug picture
(`RX_VK_RT_DEBUG=tlas`) is written: right after the fog's composite of the world (`1a7482c0ec9991ea`), with the opaque scene
whole, so that the game's exposure, tone map and upscale run over it. The mask is left as the game's own while one of them
shows (the mask part's debug stays off). The pass records nothing, and nothing is made, unless one of the three is shown and Ray
tracing: show says the traced picture. A white pixel is 1.0 in the scene's linear colour times `RX_VK_RT_DEBUG_GAIN` (the
switch of the scene part's debug picture, 1 unset); the game's exposure follows the picture, as it does for that one.
- **AO**: the light mask's red, after the mask part wrote the traced AO into it (history and filter done; strength, power and
  deep occlusion applied, as the lighting takes it; the game's combine has taken it from the game's SSAO image, half the scene's
  size, and upsampled it). White 1 open, black 0 occluded; the sky white. Not the AO's own images: the AO is traced into half-size
  images that exist for the pass, and the last filter step of the pass after the combine writes into the mask alone.
- **Sun shadows**: the mask's green times blue times alpha, the product the sun's light is multiplied with. White 1 lit, black
  0 in shadow; the sky white. With the traced shadow in all three channels (the mask part's default with a top level and the
  foliage traced) it is the traced visibility alone, after the sun gate (where the gate keeps the game's own shadow, that is in it);
  where a channel is still the game's (`RX_VK_RT_SUN_KEEP`, the depth march alone), the game's cascades' and characters' shadows are in it too.
- **Lamps** (direct light, DI): for each pixel, its place in the world and its normal from the scene's depth, made as the mask
  part's trace pass makes them (`rt_ao_trace.comp`: the frame's inverse view-projection, the normal from the depth of the neighbours
  nearer in depth, turned to the camera). For every lamp of the game's list (`RX_VK_RT_LIGHTS=1`; [Local lights](#local-lights))
  that the lamp shadows would trace, `rt_light_radiance` (colour, attenuation, the cosine, 1 / pi: a white diffuse surface, the
  game's lamp terms, no light mask, a sphere without its horizon term) times one ray from the pixel to the lamp against the top
  level, with the lamp shadows' own rules (`RX_VK_RT_LAMPS_BIAS...`, `STOP...`, `LENGTH`, `MASK` and `CUTS`, read from
  `vk_rt_lamps.cpp`; the first hit blocks, and the cut classes are left out of the rays where the device has no opacity
  micromaps, unless `RX_VK_RT_LAMPS_CUTS=1`, as for the lamp shadows). The types traced are points, spots and spheres, and
  the fairy (type 100) only with `RX_VK_RT_LAMPS_FAIRY=1`; the volume lights above 100 are not traced by the lamp shadows and are not shown, nor is the fairy otherwise. The sum is shown times pi times the gain: a
  pixel of 1.0 is a lamp's colour at full attenuation straight on to the surface (the 1 / pi of the Lambert term is undone,
  so that a 1 is meaningful); the sky is black. It works whether or not the lamp shadows' bit (16) is on, as long as the list is read; with the
  list not read (`RX_VK_RT_LIGHTS` off) the selector skips Lamps and says why once. On a device with no opacity micromaps and
  `RX_VK_RT_ALPHA=1` the rays test the cut-outs' baked bits in their loop, as the other passes' rays do (three builds of the
  lamps' shader, `rt_show_build.sh`, picked as the AO's rays' are).
  Our [emitter lights](#emitter-lights) are shown with the game's lamps, each with its ray, which stops short of the light by
  its radius plus 0.1 m (it sits inside its own housing; the game's lamps keep the lamp shadows' 0.15 m);
  `RX_VK_RT_SHOW_LAMPS=<all|game|emitters>` (read once; `all` by default) shows both, the game's lamps alone, or our
  lights alone, so that a developer can see them apart.

The reflections' pictures need the build of their lookup that stores them (under early fragment tests, much slower),
which is linked into the game's lit programs at the start: `RX_VK_RT_VIEWS=1` links it without showing anything, so that the
selector can reach Reflections; never time a run with it. Without it (and without a `RX_VK_RT_DEBUG=refl...`, which links it as
before) the selector skips Reflections and says why once in the log. Lamps need the game's lamp list read (`RX_VK_RT_LIGHTS=1`, with
a part on); without it the selector skips them and says why once. `RX_VK_RT_DEBUG=<view>` still works as it did and is the
view shown at the start; when it names `ao`, `shadow`, `gi` or `refl` (and the part is on) the row starts there, and for `ao` and
`shadow` it is the mask part's own debug picture, as it always was (the pass of our own draws nothing) until the row or key is moved; else the
selector leaves the part's own setting alone (also `RX_VK_RT_TUNE`'s `DEBUG` and the control files' `view=`) until the row or key is used, from
when it sets every part's picture. Another view of `RX_VK_RT_DEBUG`, the scene's `tlas...`, is not the selector's and Off does not clear it.
`RX_VK_RT_VIEW=<view>` (`ao`, `sun` or `shadow`, `lamps`, `gi`, `refl`, and ours `normal`, `roughness`, `albedo`, `f0`, `guides`) moves the row to that view once at the start, as the key would, so that a
run with no keyboard (a test) shows one of the selector's own pictures.
A further view of a part's own is a line of the table in `gpu/vk/rt_views.h` and its part's one hook line; one of ours, a line
there and a case in `vk_rt_show.cpp`.

## Requirements

| Needed | What for |
|---|---|
| `VK_KHR_acceleration_structure`, `VK_KHR_ray_query`, `VK_KHR_deferred_host_operations`, buffer device addresses | every ray-traced part |
| a driver that takes acceleration structure build inputs in imported host memory | the bottom levels are built from the game's vertex and index buffers where they are |
| push descriptors | AO and sun shadows, GI, reflections |
| null descriptors | reflections |
| `VK_EXT_opacity_micromap` (optional; `RX_VK_RT_OMM=0` turns it off) | alpha-tested models, foliage cards and the ground's holes cut by their alpha in the structure; without it they are whole triangles |
| `VK_KHR_ray_tracing_position_fetch` (optional; `RX_VK_RT_FETCH=0`) | the geometric normal of a hit, for GI's and the reflections' off-screen hits |

The extensions are asked for only when a bit is set. The log says what was found: `vk: rt: RX_VK_RT=<n>, but this
device has no <extension>: no ray tracing`, or `vk: rt: RX_VK_RT=<n> ...: the scene is kept as acceleration structures`
(or `no ray tracing on this device`), then whether opacity micromaps are on. `RX_VK_RT=<n>` in these lines is the mode
in use, also when it came from the menu.

Without ray tracing on the device the rows are not all inert. Reflections do nothing (no module is changed). AO and sun
shadows run against the depth buffer instead (`vk: rt mask: ... marched against the depth buffer (no top level)`): a
screen-space AO in place of the game's SSAO, and a 0.6 m contact shadow towards the sun kept as the darker of it and the
game's static shadow. GI still changes the lighting programs and traces against the depth buffer alone.

## How it fits into the frame

OoT is a forward renderer with no G-buffer. A frame (Kokiri Forest) is a depth pre-pass into the scene's D32F target,
the game's SSAO as compute dispatches at half size, the sun's three cascades (D16, 1600 x 1600), an RGBA8 light mask at
the scene's size that the characters' shadow maps and then a full-screen combine write, and the forward lighting draws,
which sample that mask. The translucents (the water too) come after the fog's composite (`1a7482c0ec9991ea`).

Every draw is shown to the parts before it is recorded (`scene_note_draw`, `mask_note_draw`, `gi_note_draw`), and
after (`*_after_draw`). `rt::view()` is the frame's camera (view, projection, jitter, the frame before's
view-projection), depth target and sun, taken from the first draw into the scene's colour and depth targets, the
pre-pass. The sun is minus the depth row of cascade 0's matrix in the scene block, turned to the world.
`rt::scene_tlas(cmd)` builds the frame's top level on its first call and returns the same one after; AO and sun shadows
call it at the light mask's combine, GI and reflections before the first lit draw into the scene's colour.

With `RX_VK_RT` unset (or 0) the hooks are not called, no module is changed and no extension is asked for.

### Parallel replay is off with ray tracing

With any bit on, `RX_VK_PARALLEL` is ignored (`par_threads()` in `vk_replay.cpp`) and the log says `vk: parallel replay
off (RX_VK_PARALLEL=<n>): ray tracing records in the stream's order`. The parts depend on the order of the command
stream: mesh draws are captured right after the pre-pass draw that made them, the top level is built at one point of the
frame and read by later draws' descriptor sets, and the lit colour is kept at the fog's composite for the next frame's
rays. Segments recorded out of order would break that. Parallel replay is off by default anyway.

## The scene

`vk_rt_scene.cpp` keeps what the other parts trace against.

- **Static models**: indexed triangle draws of the depth pre-pass (draws that write depth into the frame's largest
  B10G11R11 + D32F target whose vertex uniform buffer 3 is a camera of that size). A bottom level a geometry, built once
  from the game's buffers in place and again only when the game wrote those pages. Its instance carries the draw's
  object-to-world matrix (the first 48 bytes of vertex uniform buffer 4, plus an origin at 0x40).
- **Skinned characters**: skinned into a buffer of ours each frame by `rt_scene_skin.comp` from the game's vertex stream
  and a copy of the bone palette, over the number of influences the draw's block says. Rebuilt each frame. An object is
  known by the mean of its bones' positions (within 4 m), not by the order of the draws, and one drawn again by another
  pass within 25 cm is placed once. An object drawn on 8 frames or more stays in the top level in its last pose while
  the camera does not draw it (the lanterns, signs and people behind the camera stay in the reflections); it is let go
  when its place is in view within 40 m and the game has not drawn it for 3 frames, when another object of its geometry
  drawn this frame stands within 0.5 m, on a loading gap or a 30 m camera jump. `RX_VK_RT_REMEMBER_SKINNED=0` turns
  that off.
- **The height-field ground**: evaluated by `rt_scene_terrain.comp` (grid, height texture, level-of-detail morph) and
  cut by the game's hole map, so a cave's mouth or the floor over an interior is open.
- **The sun's cascades** (depth-only D16): what casts into the picture from outside the camera's view is only drawn
  there. The same geometry at the same place is in the top level once, also within 2 cm (the rotation rounded to
  1/256, 2 cm cells and their neighbours), so a cascade's copy and the camera's do not both stand when their rounding
  falls apart. An instance not drawn this frame (the static shadow map's, a remembered model) is also left out where
  the frame has placed its geometry within 2 cm and a rotation within 0.05, so a card the wind turns is not in twice, as
  captured while the area loaded and as drawn now (`RX_VK_RT_NEAR_DEDUPE=0`: the exact place alone).
- **Late draws**: what writes the scene's depth after the top level was built and was not in the pre-pass, carried into
  the next frame's.
- **Remembered models**: a static model the pre-pass has drawn at one place for eight frames stays in the top level as a
  caster (`0x80`; a cutout stays a cutout) on the frames it is not drawn. Indoors no cascade draws the walls and roof, so
  the Temple of Time's vault left the structure whenever the camera looked level and the sun's rays reached the floor
  (40 % of the picture open to the sun; 0.2 % with this). It is let go when its memory is rewritten, its bottom level is
  freed, a frame passes with no scene (a loading screen) or the camera jumps 30 m, so the last area's models (which stand
  at the same coordinates) are not kept. A roof the camera has not drawn since arriving is still missing. A model is
  remembered also when a cascade placed it at that place first (the cascades draw before the camera's pass).
  `RX_VK_RT_REMEMBER=0` turns it off.
- **The static shadow map's casters**: the game draws its 12288 x 12288 static shadow map (D16) once, while an area
  loads (some 2000 to 3600 depth-only draws in a frame or two, with no scene yet). Its draws are noted as the cascades'
  are and kept in a set of the area's own, placed every frame as `0x40` / `0x80` like a cascade's draw, a caster once by
  its geometry and place, so what the camera never shows and no cascade reaches still shades (the mound by Link's house,
  the cliff across Kakariko's terraces). Its mesh-shader draws (trunks, rocks; 24 to 56 a batch) run through the
  fallback's stages once, and `rt_scene_mesh.comp` writes their triangles into a pool that lasts the area (192 MB,
  `RX_VK_RT_STATIC_MESH_MB`; `rt_scene_omm.comp` a card's opacity states); their bottom levels are built once the counts
  are read back (`0x80`, cards `0x88`). The set is let go when the map is drawn again after a loading screen (another area); a map drawn again
in part without one (the Market, Kakariko redraw a few to a few dozen draws now and then) adds its casters to the set,
the same caster once, and its mesh draws are not taken again (the Market kept 37 casters of 1572 before, now 1572 to 1600).
Past 25000 casters the set starts again. A scene that draws no static map of its own (the drawbridge) keeps none: 30 frames
after a loading screen that let casters go with no new batch, the area before's last ones are let go too.
  A caster (or a carried draw) whose vertex or index stream the game wrote since it was noted is never built from it
  unchecked: noted before the last loading screen it is let go; otherwise its indices are read first and it is let go when
  one reaches past its vertices (another area's data there made a GPU fault after a teleport).
  `RX_VK_RT_STATIC_MAP=0` / `RX_VK_RT_STATIC_MESH=0` leave them out. Kakariko: 1966 draws, 1830 kept; Kokiri: 3629, 3560,
  56 mesh draws with 231665 triangles.

Not taken: blended draws (the water's surface), the camera's instanced quads (sprites), terrain patches with another
placement rule, characters in the cascades (they would be in twice). A small environment probe the game renders some frames with
cameras of its own is not a scene: nothing under 320 x 180 is, and mesh draws must have the scene's camera block.

Builds are limited a frame (`RX_VK_RT_BUILD_TRIS`, 400000 triangles), so a new area fills over a few frames. Bottom
levels unused for 900 frames, or past a budget, are let go: an eighth of the card's video memory, 768 MB for a card of 8 GB or
less, at most 4096 MB (`RX_VK_RT_BLAS_MB` sets it; 2048 MB on 16 GB, where the market of Castle Town wants about 1200). Every 600 presents the log has a status line
(`vk: rt scene: ... bottom levels ...`); the static shadow map's batch has one of its own. A logged frame
(`RX_VK_RT_SCENE_LOG`, or the word `log` in the debug file) lists every placed instance, the remembered models and the
skinned objects.

### Instance masks

An instance's mask says what it is (`vk_rt.h`), so each ray takes what it should:

| Mask | What |
|---|---|
| `0x01` kOpaque | the solid world in view: static models, the ground, and in compute mode the solid mesh draws (trunks, a rock arch, vines) |
| `0x02` kCutout | drawn with an alpha test (the fragment stage discards and samples a 2D texture, or alpha to coverage): fences, plant cards, mushroom rims. Cut by their alpha |
| `0x04` kSkinned | skinned characters |
| `0x10` kFoliage | compute mode: the scene's mesh-shader cards (grass, flowers, ferns, leaves) the camera's culling left. Cut, two-sided |
| `0x88` kCascade + kCaster | compute mode: the cascades' foliage cards, leaves as the sun sees them whatever the camera shows. Another level of detail than `0x10`'s |
| `0x80` kCaster | the world out of the camera's view: a model only a cascade drew this frame that the pre-pass has drawn before, the cascades' solid mesh draws, the static shadow map's casters, and draws captured by transform feedback (falling leaves) |
| `0x40` kBlocker | a model only the cascades ever drew: the game's shadow-only blockers (a sheet over Hyrule Field's forest tunnel), and a caster not yet seen by the camera. For the sun alone |
| `0x20` kLate | static draws carried from the frame before (flat sheets over Kokiri's paths). No part's rays take it |

The masks in use: AO `0x17`, sun `0xdf`, GI `0x97` (its hit's own sun ray `0xdf`; `0x05` on a device without
micromaps or position fetch), reflections `0x97` (`0x85` without micromaps; their hit's sun ray `0x9f`). Keep `0x40` out of everything but the
sun: a shadow blocker is an invisible wall.

Nothing is culled, and `rayQueryGetIntersectionFrontFaceEXT` is the rasterizer's front face (draws whose NVN front face is
clockwise are flagged counter-clockwise, since the game's clip space is OpenGL's).

### Opacity micromaps

Alpha-tested models (`rt_scene_cut.comp`, 256 micro-triangles a triangle by default, `RX_VK_RT_CUT_LEVEL`), mesh-shader
cards (`rt_scene_omm.comp`, 64, `RX_VK_RT_OMM_LEVEL`) and the ground's holes are cut by two-state opacity micromaps made
from the game's own alpha textures, so a ray passes where the game discards with no texture lookup. Everything is
`FORCE_OPAQUE`: a ray query is one `rayQueryProceedEXT` with nothing to confirm. **A shader only gets the cuts when it
declares them**: `#extension GL_EXT_opacity_micromap : require` and `gl_RayFlagsForceOpacityMicromap2StateEXT` among the
ray's flags. Without that the driver took every cut triangle whole (measured). A module declaring that extension, or
`GL_EXT_ray_tracing_position_fetch`, must not be made on a device where `rt::scene_cuts()` or
`rt::scene_position_fetch()` is false: GI and the reflections build their shaders both ways.

### Mesh-shader foliage

A native task/mesh draw has no vertex buffer, and Vulkan cannot capture a mesh stage's output, so with native mesh
shaders the grass, flowers, ferns, the trees' leaves and some trunks and rocks are not in the structure (a third of
Kokiri Forest's pixels). With `RX_VK_MESH_SHADERS=compute` the renderer's fallback writes each primitive corner to a
records buffer; right after such a pre-pass draw `rt_scene_mesh.comp` turns the records into world-space triangles and a
bottom level is built from them. Each mesh draw is captured every 4th frame, in turn (`RX_VK_RT_MESH_EVERY`), so a blade
of grass in the structure is up to 3 frames behind the wind. The cascades' own mesh draws are captured the same way.

With native mesh shaders (the default) the same capture runs for the ray tracing alone: after a native task/mesh draw of
the pre-pass or of a sun cascade whose bottom level is due, `draw()` runs once more with the program's compute fallback
variant (`mesh_fallback_forced`), its task and mesh stages writing the records and nothing drawn, and the cards are cut by
micromaps as in compute mode. In Kokiri Forest that is 23 mesh draws a frame, about a quarter of them run through the
fallback each frame. `RX_VK_RT_NATIVE_MESH=0` turns it off. The first native run in an area translates and compiles the
fallback variants (a slow first minute).

### Draws placed by their own vertex stage

Some cascade draws place their triangles by a rule the scene cannot read: the Lost Woods' falling leaves take each
particle's place, spin and age from storage buffers. Such a draw (its vertex stage has the particles' camera block,
uniform buffer 13) is recorded once more right after itself with its own vertex stage, the rasterizer off, and its clip
positions captured by `VK_EXT_transform_feedback` (`rt_xfb_capture` in `vk_draw.cpp`; the vertex module is a patched
copy made on a thread). `rt_scene_mesh.comp` turns the positions into world triangles, one bottom level a draw, rebuilt
every `RX_VK_RT_MESH_EVERY` frames like the mesh draws. Its instances are `0x80`: the sun and the reflections take them,
AO does not. On by default (`RX_VK_RT_XFB=0` turns it off): it was off for a day after the device was lost in the Market on a run's
first capture of two particle draws. Found since: with threaded rendering the capture's three calls reached the command
buffer at once from the replay thread, ahead of the queued pass and pipeline they belong to; they now wait for the
recorder thread first (`boundary(B_DIRECT)`, as the structure builds do), and a capture asked for belongs to the thread
that asked. A core-validation run with it on (Kokiri -> Market) then showed none of the lost run's messages and lost
nothing, as did a stress run Kokiri -> Market -> drawbridge -> Hyrule Field with the falling leaves' capture. The extension is asked for only with the switch on (or the falling leaves wanted, below) and when the
device lists it. In the
Lost Woods the status line's count of cascade draws left out went from 5.5 a frame to none. The same leaf seen by two
cascades is in twice, at the same place. The capturing vertex stage is made from the program's SPIR-V: a program translated in this run
hands it over at `program_cache_save` (the vertex stages of the programs that would be captured, at most 512 kept), and a
program loaded from the cache file is read by a background scan, so the particles are in on an area's first visit too. A
capture that does not run is counted among the left-out draws as "not captured", with the reason logged, and retried
every 180 frames.

Kokiri's falling leaves (program `5bea5f63bbd3d665`, an instanced quad the vertex stage places from the game's particle buffers) are drawn over the lit scene, depth tested and not written, and in none of the cascades, so the game gives them no shadow at all. Their scene draws are captured the same way every frame (`leaf_note`), on by default and apart from `RX_VK_RT_XFB` (`RX_VK_RT_LEAF_PROGS=<keys>` names the programs, `=none` none). They are drawn after the frame's top level is built, so their triangles go into an arena of their own (`RX_VK_RT_LEAF_MB`, 32) and are placed in the next frame's. Their instances are `0x40` (kBlocker): only the sun's rays take them (the mask pass, and GI's own ray toward the sun), not reflections, AO or GI's bounces. Each leaf quad gets one opacity micromap, cut by its texture's alpha (`rt_scene_cut.comp`, level 5, `RX_VK_RT_LEAF_CUT_LEVEL`; `RX_VK_RT_LEAF_CUT=0` takes whole quads), and every captured triangle points at its quad's triangle through a 16-bit index stream (0, 1, 0, 1 ...). Measured at the Kokiri spawn: about one leaf draw a frame, about +0.2 ms GPU (9.6-9.8 ms before, 9.8-10.0 after), the top level's CPU time unchanged (4.7-4.8 ms); nothing at the Market.

Over 17 areas in the native mode (Kokiri Forest, the Lost Woods, Hyrule Field, Lake Hylia, inside the Deku Tree,
Kakariko, the Graveyard, the Market, Hyrule Castle, the Sacred Forest Meadow, Death Mountain Trail and Crater, Goron City,
Zora's River, Domain and Fountain, Gerudo Valley) no sun cascade draw is left out, and the structure
agrees with the game's depth on 88 % (the Graveyard's foliage edges) to 99.9 % of the screen.

Measured against the game's depth (share of the pixels the game drew where a camera ray stops on the same surface,
`RX_VK_RT_DEBUG=tlas`): Kokiri Forest 65 % with native mesh shaders, 90 % in compute mode; in compute mode 87 % (the
Graveyard, foliage) to 99.7 % (Goron City, Dodongo's Cavern) over 15 areas. What is left is leaf edges and wind.

### Materials and hit normals

`rt::scene_materials()` is 4096 `vec4` records, an instance's custom index its record: the mean of its albedo texture
(the first 2D texture a lit draw of the geometry samples through an sRGB view, linear; 0.5 grey until known) and its mean
alpha. The ground's colour is read from the ground's own lit shader rule, one colour a patch. A second block of 4096
records follows (`scene_materials` is 131072 bytes): record 4096 + the slot is the material's emission, rgb linear in
the albedo's scale, its alpha 1 when the material is known to glow, zero until written (see `vk_rt.h`). The game has no
emissive texture: the glow of the lanterns' program family (constant buffer 5 indexed at run time) is a light inside the
object added last to the output, `E = c5[106] * M * G * C`, the colour `C` from a table in constant buffer 5, `G` the
light's power over its radius squared times a falloff (the mean over the geometry's vertices of
`min(1, (radius / d)^2)`, N.L a half), `M` the red channel of a material texture the program names (none where that is
a screen buffer). `rt_scene_emission.comp` writes the mask's mean times the colour, again when it changes by a tenth (the
lanterns flicker), every 8 frames at most; a glowing geometry has its own slot. At the door lanterns of Link's house
both glow in `RX_VK_RT_DEBUG=tlase`. `RX_VK_RT_EMISSION=0` writes none, `RX_VK_RT_EMISSION_GAIN` scales it (1).
A program whose glow words are all the defaults (intensity, power, radius and colour exactly 1: Link's tunic) writes none;
the lanterns' radius is 0.09 to 0.12 (`RX_VK_RT_EMISSION_DEFAULTS=1` takes them as before).
A few programs colour a pale texture by a tint: the rupees' (`a5ab9e9efb5f0553`) take their albedo as the texture times
`c5[32..34]` (green 0 0.29 0, blue 0.014 0.05 1), so their record, the texture's mean alone, was grey-white in reflections
and GI. For the programs in `RX_VK_RT_TINT_PROGS` (the rupees' by default; `RX_VK_RT_TINT=0` none) the record is the mean
times that tint, one record a geometry and object block, so a green and a blue rupee of the same geometry keep their own.
Their program also adds `c5[106]` x 30 x a sphere map's colour (looked up by the view-space normal) to its lit sum, so a
rupee is drawn far brighter than its albedo lit flat. Its emission record is `c5[106]` x 30 x that texture's mean (the
program's second sRGB material texture; `RX_VK_RT_TINT_SHEEN=<c2 offset, hex>` names another, 0 none), so a reflection
finds an off-screen rupee about as bright as an on-screen one.
The same words mean other things in other programs (integers, or 0 0 0), so the tint is not read for every program. With position fetch a hit's
triangle normal is `normalize(cross(...))` of its fetched corners (see the comment on `scene_position_fetch` in
`vk_rt.h`): flat, no vertex normals.

Open: textured hits (a UV a hit and an array of the albedo textures; only the cutout family's UV stream is known),
alpha-tested parts of skinned characters (whole triangles) and the wind's sway.

### Big geometry (`RX_VK_RT_SCENE_BIG`)

A shadow the game's own shadow maps do not have can come from geometry of the top level that the sun should not stop on: a flat sheet of mist or cloud, a plane the game draws with depth for an
effect, a blocker of a kind nobody looked at. Where the village is dark by night and the instances of the opaque class are many, nothing says which one. These switches name them in one run, with no
camera aimed at them, and leave them out to prove the cause. They read the game's memory on the CPU and make no Vulkan call; nothing here runs unless one is set.

- **`RX_VK_RT_SCENE_BIG=<n>`** (off; up to 64): every 600 frames, after the scene's status lines, `vk: rt scene big:` tells the frame's top level (its instances, how many have a box, the camera's place, how
  many the leave list took out since the last line), then **the n largest instances by extent** (the diagonal of the box in the world) and **the n largest above the camera** (their lowest point
  higher than the eye; y is up). Each is one line: `#<rank> geo <key> prog <program> mask 0x<m> (<names>) tris <n> [mesh-shader] [terrain] [skinned] x<copies>, extent <e>, box x a..b y c..d z e..f`, then how the
  scene placed it (from a cascade note, carried late, shown by the camera, kept: not drawn this frame), and what the geometry's draws were: `passes <pre-pass|late|lit|cascade|static map joined by +>, <n> draws;`
  then up to six distinct draws as `[<pass> prog <program> blend <0|1> dw <depth write> dt <depth test>]`. The passes are: **pre-pass** a draw into the scene's colour and depth that writes depth before the
  frame's top level was built (the camera's pre-pass; the lit draws that write depth again are the same geometry and place); **late** one that writes depth after it; **lit** a draw into the scene's colour that is
  not either (blended, or no depth write, or another target of the scene's size: the lit programs' draws); **cascade** a draw of one of the sun's three cascades; **static map** one of the static shadow map's.
  `geo` is the key of the geometry (the `geo` of the logged frame's placed lines, `RX_VK_RT_SCENE_LOG`); of a mesh-shader draw the key of its draw (`prog` is its program, whose draws' passes are told, as a mesh
  draw's geometry is not known before the GPU captures it). `mask` is the class the scene gave the instance (see [Instance masks](#instance-masks)); two draws of one key at two places are two instances
  (`x<copies>` is how many).
- The box is read once for each geometry key, from up to 192 of the indices of its draw and the vertices they name (the same sampling as `emit::bounds_of`, the matrix of the instance applied to the box of the
  geometry). Terrain patches, skinned draws and mesh-shader draws have none (their vertices are made on the GPU): they are told by their triangle counts and the line says `box not read`; they are not ranked by extent; a third list tells the n of them with the most triangles.
- **`RX_VK_RT_SCENE_LEAVE=<key>[,<key>...]`** (a test) leaves those geometries out of the top level; a key is hex (`0x` allowed), `prog:<key>` leaves every geometry whose draws include that program (a depth draw's
  or a lit one's). By kind, to bisect when no key is known: **`mesh`** every mesh-shader instance, **`nobox`** every instance whose box is not read (terrain, skinned and mesh-shader draws, and any that do not read),
  **`class:<mask>`** every instance whose class has any bit of the mask (`0x` for hex: `class:0x40` the blockers, `class:0x80` the casters, `class:0x01` the opaque class; the class is the one the report prints). **`RX_VK_RT_SCENE_CTL=<file>`** does the same while the game runs, read every 30 presents: `leave=<key>,...` replaces the list, `leave=` clears it (the other words in the file are not ours,
  and the scene's picture file `RX_VK_RT_DEBUG_FILE` is not touched). A change is logged: `vk: rt scene big: the control file now leaves <n> geometries and <m> programs out of the top level`. What was left
  out is counted in the next `vk: rt scene big:` line. To prove a cause: take the keys of the sheets from the lines above the camera, put `leave=<key>,<key>` in the file, and look at the village.
- **Sun probes: `RX_VK_RT_SCENE_WHO=x,y;x,y;...`** (up to eight points of the picture, 0 to 1, x to the right and y down; the control file's `who=<points>`, `who=` clears) ask, for each point, what the mask part's
  sun ray meets, and name it. Every 120 frames, in the mask part's pass, right after its rays, a pass of ours (`shaders/rt_scene_who.comp`, `vk_rt_scene_who.cpp`) takes the parameters block of that very
  pass and does for each point what its sun ray does: the surface the camera sees there from the scene's depth, its normal from the neighbours' depths, the start offset (`bias`, the shadow's bias scale, the normal
  offset, the lift), the length (`SHADOW_DIST`), the sun's direction and the sun instance mask (`SHADOW_MASK`), with the same two queries: the solid world (the mask without kCutout, kCascade and kFoliage; a
  back face within the back-face distance of the start is passed) and the cards, foliage and cascades (from the start they have). Two differences: the ray goes to the centre of the sun's disc, and
  **every candidate is taken as solid**: the cut-outs' bits are not looked at, because the question is about opaque geometry; the sun mask is the mask part's, so a receiver within R of the camera does not meet the blockers here either. The answer is read back a few frames later and told, one line a point: `vk: rt scene who: point 0.40,0.30 at <x y z> (view depth <z> m): lit`, or `... shadowed after <d> m by
  instance <n> triangle <t> (solid-world query, front face): geo <key> prog <program> mask ... passes ...` (the line of the report, for that instance in that frame's top level, with its box where it has one), and a
  second line when the other query hits too. `the sky`: no surface there. The probes need `RX_VK_RT_SCENE_BIG`, `RX_VK_RT_SCENE_LEAVE` or `RX_VK_RT_SCENE_CTL` or this switch to keep the frame's instance list, and a
  traced mask part (RX_VK_RT bit 2 with a top level).
- **How they were used.** Where the traced sun shadow darkened a village the game's own maps lit, ranking by extent named nothing, but a probe at a dark point named the geometry in one run (the line said
  `shadowed after ... by instance N ... terrain` with the terrain patches' `geo` key), and `leave=<that key>` lit the village again: the probe's line names the geometry, the leave list proves it.

## AO and sun shadows

`vk_rt_mask.cpp` rewrites the game's light mask right after the draw that completes it.

### The light mask

Read from the lighting programs and then measured by forcing each channel (`RX_VK_RT_FORCE`). Blend MIN everywhere, a
write mask per draw:

| Channel | Written by | What it is |
|---|---|---|
| R | the combine | the game's SSAO (compute, half size), upsampled: the ambient occlusion |
| G | the characters' maps (`1e26755d8cb22dc8`, `99e9ef57bd48daa9`, `3427a1dbefd5e02c`), then the combine | the three cascades (2 x 2 PCF), faded out between 80 and 160 m of view depth |
| B | the characters' maps only | the characters' contact shadow |
| A | the combine | a 12288 x 12288 static shadow map for the near 20-25 m, a far map past that: the static world, no characters |

The sun's light is multiplied by G, A and B; R is the ambient occlusion alone; the baked ambient is multiplied by A and B
too. Kokiri Forest's moving dappled light is not in the mask: it is a projected canopy texture inside the lighting
programs.

### The combine, found by what it does

The combine is another program in each kind of place: `d8180bd8c6ecc77b` (Kokiri Forest, Kakariko: R, G and A),
`590952439f58fc96` (Hyrule Field, Lake Hylia: R and G, no static map), `02ae25f1d5797f30` (inside the Deku Tree: R alone,
no sun shadow at all). So `mask_after_draw` takes the draw into an RGBA8 target of the scene's size that writes R with
blend MIN, and logs the program when it changes (`vk: rt mask: the mask's combine is program ...`). Whether it writes G
says whether the game shadows the sun here (`View::sun_shadows`): inside, the scene block's sun is still the last area's,
so no sun shadow is traced there.

### The pass

Three compute shaders at the scene's size: `rt_ao_trace.comp` (position and normal from the depth; 2 cosine-weighted AO
rays of 0.8 m for one texel of each 2 x 2 block a frame, a hit weighed `(1 - d/r)^0.5`; one sun ray inside a 0.5 degree
disc, up to 300 m; an AO ray the top level lets through is also marched against the depth buffer, for what only the
screen shows, its hit weighed 0.3), `rt_ao_temporal.comp` (reprojected history of up to 12 frames, rejected by depth,
bounded by the frame's neighbourhood) and `rt_ao_apply.comp` (two edge-aware a-trous steps, then the write). The AO's rays
leave the foliage out (grass doubled the darkness the game's SSAO gives it), and the written AO deepens deep occlusion as
`o + 1.5 o^2` (`RX_VK_RT_AO_CONTACT`): creases, corners and the floor under a table come out as dark as the game's SSAO has
them, or darker, while open walls and lightly covered ground stay as they were (a Kakariko house, where the SSAO is under
0.5: 0.27 against the SSAO's 0.34, 0.49 before).

The sun's rays ask the solid classes with a back-face rule (a back face within 0.25 m of the start is passed, since the
ray may start under the structure's ground) and the cards and foliage in a second query without it: a leaf over a leaf
shows the ray its back.

What is written by default: R the traced AO in place of the SSAO (through the game's own SSAO image: below); A the traced sun shadow in place of the static map
(the two agree to the texel on walls and roofs; the traced one has no blur and no 25 m range); G the game's cascades with
native mesh shaders, the traced shadow too in compute mode (where the structure has the leaves); B the game's.
`RX_VK_RT_CHANNELS` overrides it, a digit a channel.

### Replacing the game's sun shadow

The traced sun shadow takes the place of the game's in every channel the sun goes through: the cascades', the static
shadow map's and the characters' (Link and the people are in the structure, skinned), so no caster is shadowed twice.
The plants are traced in both mesh modes (`foliage_traced()`: the scene's native capture, or
`RX_VK_MESH_SHADERS=compute`). The traced shadow takes the game's place at every distance; past the game's own shadow
(which ends near 120 m) the rays shadow far cliffs the game shows lit, which the fog hides in the picture.
`RX_VK_RT_SUN_FADE=<m>` hands it back to the game's value from that depth to twice it. `RX_VK_RT_SUN_KEEP=1` is a debug switch that adds
the traced shadow to the game's instead (the darker of the two), which shows what the rays miss.

The traced shadow is written into two of the mask's channels, the static map's (a) and the cascades' (g), and the characters' (b) is
one. With a alone, as it was at first, a character some 30 m from the camera cast nothing on the ground while a planter beside her
did (the Market, an RX 9070 XT, 2026-11-16; `RX_VK_RT_CHANNELS=1353` brought her shadow back): the lit programs stop taking a past
the static map's range, where their far map holds the static world only, and take g at every distance. Where both are taken a
penumbra is squared.

The sun gate is a safety net for a broken structure, not a match for the game: every frame the sunlight of the
picture's texels nearer than 80 m (`RX_VK_RT_SUN_GATE_FAR`) is summed with the game's shadow and with the traced one,
and the game's own shadow comes back only if the traced one keeps under 25 % of the game's sunlight (it returns over
40 %), or over 125 % (back under 115 %). A switch needs eight frames in a row, is blended over ten, is not read across a
camera cut. When under 5 % of the game's picture is sunlit it is read only one way: the traced shadow lighting over a
twentieth of the picture more than the game's counts as 150 %, so the game's shadow stays. Inside the Temple of Time
the game keeps the sun out wholly and, before the remembered models, the structure had no roof over the hall: the rays lit 40 % of the
picture and the floor burnt white. A Kakariko house, Link's house and the Bombchu Bowling Alley look as with the rays
off either way. The log names its sums: `vk: rt mask: the traced
sun keeps N % of the game's sunlight here (eye ...): written` or `not written`.

Measured with the native mesh mode, one frame per view at 4K, share of the picture against the game's shadow (lost
shadow: the game shadows, the rays do not / the rays shadow where the game does not / the gate live):

| View | Lost shadow | Shadow the game lacks | Gate |
|---|---|---|---|
| Kokiri Forest spawn | 4.3 % (15.0 % before the native foliage capture) | 4.9 % | 99-100 %, written |
| Hyrule Field, the tunnel | 0.1 % | 1.0 % | no reading, written |
| Hyrule Field, the gorge exit | 0.9 % | 1.7 % | 92-93 %, written |
| Lost Woods | 2.4 % | 15.6 % (canopy and blade-on-blade shadow the cascades lack, Link's back away from the sun) | 63 %, written |
| Lake Hylia | 5.4 % | 1.4 % | 118 %, written |

The gate fired in none of the five. What is left is not a missing caster: at the Kokiri spawn it is scattered (the plants'
own leaf surfaces, where the cascades draw another level of detail; thin edge bands; parts of Link), at Lake Hylia a band
along one side of every shadow edge, where the game's blurred static map reaches further than the traced edge.

Open: the night (the moon's direction) and held items not checked; AO from the depth-derived normal is noisy on thin blades;
dynamic resolution and DLSS upscaling below the output size were not run. Without `VK_EXT_opacity_micromap` (or with
`RX_VK_RT_OMM=0`) the plain ray-query build of `rt_ao_trace.comp` runs: checked with `RX_VK_RT_OMM=0`, the cards then
whole triangles (Kokiri Forest's sun 92 % of the game's); a GPU without the extension was not tried.

### The AO in the game's SSAO image

The approach is from PR 815 by JayDeGoodz. The traced AO does not run beside the game's SSAO but in its place: the
game's SSAO (a generate and four blurs, compute: `171c34b219c9c1a5`, `de8569e5db7cab73`, `bf75a6300919b337` in Kokiri
Forest) is found by what it does, a compute dispatch writing one R8 storage image half the scene's size each way before
the frame's combine, and from the frame after the traced AO first went into its image its dispatches are left out
(`mask_ssao_stand_in`). Before the combine's draw (`mask_before_draw`) the AO alone runs its own trace, temporal and
a-trous chain, and `rt_ao_ssao.comp` averages it down into that image (each texel the mean of the 2 x 2 scene texels
that are not sky, deepened by `o + 1.5 o^2` as the mask's write does), so the combine's own upsample and blend take it as
the game's. The sun's part stays after the combine. `RX_VK_RT_AO_INTO_SSAO=0` brings back the write over the mask's R,
with the game's SSAO running too.

The AO row's steps, with `AO_RAYS` as tuned (2):

| Step | Rays a texel | The AO's pass |
|---|---|---|
| Ultra | 2 | the scene's size |
| High | 1 | the scene's size |
| Medium | 2 | half the scene's size each way, the size of the game's SSAO image itself (with `AO_INTO_SSAO=0`, which writes the mask at its size: High's) |
| Low | 1 | half the scene's size each way |
| Off | none | the game's own SSAO runs |

The step is read every frame; `RX_VK_RT_AO_QUALITY=<0-4>` holds one for a run, and Ultra is the step when `RX_VK_RT`
turns the AO on with the row at Off. The row was Off / On before the steps, and its On traced every pixel with all its rays: an options file
from before (options_version below 7) loads its On as Ultra, once, so it keeps its look.

## Global illumination

### Where the game's ambient comes from

Every lit program (`1a8719e2daaab273` world, `b41334d638259d9e` characters, `a5f1042f8fc75223`, `43ec86f35fd937b9`, and
the mesh-shader programs `68642bb810ee3e7c`, `3b8c07f2eb4bb7d9`, `89ca750f9852b7ca`, `d8e59341cf4f629c`) ends its
diffuse ambient as `ambient = SH * occlusion + hemisphere(normal.y)`, then times the albedo. `SH` is baked: one
spherical-harmonics probe an object, filled by the game's CPU and read by object index. In play the hemisphere colours
(light block words 292..298) are about 1e-10: the ambient is the baked probe.

### The way in

`rt_gi_spirv.h` patches the fragment module's SPIR-V when its module is made, from the program cache or after a
translation in play (`vk_progcache.cpp`), at the sum it finds by its shape: `ambient = max(ambient * scale + added, 0)`,
two textures in descriptor set 1. Draws into the scene get the frame's results, any other target a white and a black
texel. The translator and its stamp are not touched, and the material's own albedo multiplies the result. Rejected:
adding over the lit colour (no albedo exists; kept as `RX_VK_RT_GI_WAY=composite`), an IR pass in the translator (every
cache prepared again), and overwriting the per-object probes (no per-pixel light).

### The pass

At half the scene's size, before the first lit draw: `rt_gi_trace.comp` (1 cosine-weighted ray a pixel, each a ray query
and a 16-step depth march, the nearer hit counting; a hit's light is the frame before's lit colour where it was on
screen, else a world-space cache of what that place shone with when last seen, a hashed grid of half-metre cells by
facing, 16 MB, forgotten over 30 s; back faces and misses bring nothing; rays reach 8 m; a hit within 15 cm of the ray's start, fading in by 30 cm, counts for neither light nor cover, so a clump such as hair cards or a fern's fronds does not light itself with its own sunlit colour: `RX_VK_RT_GI_SELF`), `rt_gi_temporal.comp` (32
frames; a pixel with under 3 frames of history, a character's hair above all, takes the mean of this frame's rays round it on the same surface, so a lone ray that escapes the hair's clump is not a bright speck), `rt_gi_atrous.comp` (4 steps of 3 x 3 taps; `RX_VK_RT_GI_KERNEL=5` for 5 x 5), region means by blits, and `rt_gi_upsample.comp` to the scene's size (each of the four texels by its plane's nearness plus a floor of 0.02, so a pixel none of them fits, hair again, blends them rather than taking one at random). The lit
colour is kept before the fog's composite by `rt_gi_capture.comp`, so light bounces again over the frames. A hit's own
sun ray is traced only where neither the screen nor the cache knows the hit.

### Energy

The probe already holds the bounce the bake saw, so adding the rays' light counts it twice. Measured first: the light
added whole (+3 to +4 % outdoors), the covered share taken off the ambient (inside the Deku Tree -32 %: its probes are
baked with lights the rays cannot see), the light added less its regional mean (right in energy, and not visible). The
default chosen is a visible bounce that never darkens:

```
scale = clamp(1 + RX_VK_RT_GI_STRENGTH * (B / L - a), 1, 2.5)     B: the rays' light, a: the covered share,
added = RX_VK_RT_GI_ADD * (B - RX_VK_RT_GI_REPLACE * mean_region(B))   L: the same over the region round the pixel
```

with `STRENGTH` 1, `ADD` 2 and `REPLACE` 0. It counts part of the bounce twice by choice. `RX_VK_RT_GI_ADD=0` keeps the
game's level (the scale alone).

`ADD` and the ray length also follow the kind of place, told by the light mask's combine (`area_by_mask`): Kokiri Forest
and Kakariko 2 / 8 m, Hyrule Field and Lake Hylia 2 / 12 m (not tuned), interiors 1.5 / 8 m. `RX_VK_RT_GI_AREA=<map>`
forces a row.

Measured (linear scene colour before the fog, red, off to on): Kokiri Forest +10.6 %, Kakariko's gate +5.1 %, Hyrule
Field's forest exit +7.9 %, Lake Hylia +0.2 % (open water), inside the Deku Tree +17 to +30 %, Dodongo's Cavern +27 %.
Nothing is darker; no leak under walls was seen. Screenshots cannot measure it: the auto exposure pulls a brighter
picture down.

Open: Link's house and the open Hyrule Field were not checked; a lamp raises its region's mean; dynamic resolution
remakes the images and loses the history; GI and AO were not tuned together (`RX_VK_RT_GI_STRENGTH` below 1 if
both darken a crease too much).

### The bounce light's hit: the game's colour and our lights (`RX_VK_RT_GI_HIT`)

A ray of the bounce light that ends on the top level brings back the frame before's picture at the hit where it showed the place, else the camera's memory of what that place shone with, else a guess: the picture's
blurred colour times the instance's **mean albedo**, weighed by whether the sun reaches it. Only the guess is touched here, and only for a hit whose instance the top level has (a ray the depth march
ends has no instance): with `RX_VK_RT_GI_HIT=1` (off by default; it needs `RX_VK_RT_HIT=1`, which makes the instances' records, and the bindless table) the guess takes
- **the hit's own base colour** in place of the mean albedo, from the instance's record (`rt_refl_buf_hit.glsl`, the reflection buffer's include, the same file: the program's recipe run over the
  triangle's attributes, or the one texture at the coordinate, a mesh card, the ground), the texture's level chosen for a wide cone (a diffuse bounce: half a metre of footprint a metre of ray); and
- **the lights of our world light grid at the hit** (`rt_lights.glsl`, as `rt_di_def.comp` walks them): for each light of the cell that reaches it (N.L > 0), the heaviest get a shadow ray, the diffuse term
  `albedo * incident * (N.L / pi) * visibility` in the picture's units (`rt_di::kInjectScale`) is added to the hit's light after the sun's weight, so a lantern's light bounces. **One shadow ray a hit** is the
  default (`RX_VK_RT_GI_HITRAYS`, 0 to 4): GI traces one ray a pixel at half size and filters, and a leak through a wall is worse than a light missing. The lights are not looked at for a hit
  the picture or the memory shows: their light is in that colour already.

How it sits: `rt_gi_trace.comp` has the blocks under `#ifdef GIHIT` (marked ours); the builds of `rt_gi_hit_build.sh` are headers of ours (`rt_gi_trace_hit_*_comp_spv.h`), one for each build the scene needs
(the plain top level, micromaps with position fetch, ALPHA, ALPHA with position fetch, the exact test, the exact test with position fetch, and that without the recipe); #727's headers are never made
again (`tests/test_rt_gi_hit.py` builds both and compares the words). `vk_rt_gi_hit.cpp` picks the build, holds the block, the counters and the control words; `vk_rt_gi.cpp` has the hook lines. The pass
is used when everything it binds exists; otherwise the pass is as it was and the log says once what is missing (`vk: rt gi hit: ... is missing`), and again when it changes. The pass binds six buffers
after the build's own (the records, the residuals, the block, the lights' list, the grid, the counters); a lights' list or grid the frame has none of is a zeroed buffer of ours, never null.

| Switch | What |
|---|---|
| `RX_VK_RT_GI_HIT=0\|1\|2\|lite` | off (default); on; on without the one-texture guess; on without the recipe (the exact-test build with position fetch only) |
| `RX_VK_RT_GI_HITLIGHTS=0\|1`, `RX_VK_RT_GI_HITRAYS=<0..4>`, `RX_VK_RT_GI_HITOPS=<n>`, `RX_VK_RT_GI_HITLOD=<x>` | the lights at the hit (1), the shadow rays a hit (1), the most ops of a residual (128), the texture's level bias (0) |
| `RX_VK_RT_GI_CTL`: `hit=0\|1\|2`, `hitlights=0\|1`, `hitrays=<n>`, `hitops=<n>`, `hitlod=<x>` | the same, live (the pipeline stays: the block says what the shader does); each change is logged |

`vk: rt gi hit:` says every 600 frames of its use, over the frames that counted (one in 16): the hits shaded here (a frame's mean) by where their colour came from (no record, an exact recipe, an approximate one,
the one texture, a card, the ground, a record that could not be used, the colour off), the hits with a light of the grid near and the shadow rays cast. **The cost** is the open question a measurement answers:
the reflection pass measured about 2.5 ms more at 457,000 rays with its hit variant, suspected to be its large local arrays (the recipe's 128 registers and 24 samples, which the shared include keeps as it is).
GI traces fewer rays and runs the hit part for a few of them; the arrays of rt_gi_hit.glsl are 4 floats and 4 uints; `lite` leaves the recipe out of the code altogether to tell whether it is the recipe. With
`RX_VK_RT_HIT=1` the instance store is off (the records hold addresses of the recording, `docs/ray-tracing.md`, Persistent instances): the top level's CPU time is the old one.

## Reflections

### The specular environment lookup

Every lit program, the water's too, ends with two lookups of one environment cube the game renders each frame (sky and
far terrain only): a diffuse one at a fixed blurry level, and the specular one
`textureLod(cube, r, roughness * L[388])`, where `r` is the world reflection vector of the pixel's own shading normal
(normal map included) and `L[388]` the cube's blurriest level. The result is weighed after by the game's analytic
environment BRDF, `F0` (the constant 0.04 in the world, character and mesh-shader programs; a material value in the
water's and the armour's), the mask's occlusion and the area's scale. There is no screen-space or planar reflection.

### The way in

The water is drawn after the fog and is not in the depth pre-pass, so nothing before the lighting knows its surface.
The ray is therefore traced inside the lit programs: `rt_refl_spirv.h` links `rt_refl_lookup.frag` into each fragment
module with that lookup and calls it with the lookup's result, direction and roughness; what it returns stands in the
cube's place, and the game weighs it as before. Of 44,709 fragment modules in a program cache, 21,319 get it (about 24
KB larger each); 71 checked with `spirv-val`, none invalid. The descriptor set is 1, or 2 after GI's.

A hit is lit from the structure alone: its instance's mean albedo lit by the sun (one shadow ray) and the ambient, by its
own face's normal where the device has position fetch, plus its material's own light where the scene's emission block
has one (the lanterns: `RX_VK_RT_REFL_GLOW` scales it, 1); a miss keeps the game's cube. A hit within 0.1 m (and 0.004 m a
metre of the pixel's distance) of the ray's start fades to the game's lookup, so a grazing ray does not draw a floor's own
rims and seams (`RX_VK_RT_REFL_NEAR`, `RX_VK_RT_REFL_NEAR_FAR`). A hit lit flat is no brighter than 1.5 times the kept picture's light
around its place (a coarse level of it; `RX_VK_RT_REFL_BOUND`, 0 no bound): lit by the whole picture's mean, a sun-facing
pebble at the shaded edge of the Kokiri stream came out white under the bright canopy. The bound is on the light a hit
takes; its own glow (a lantern's) is added after it. A hit on a material that lights itself (a glow record, or a tinted
program such as a rupee's, marked in the emissions' block) takes its colour from the kept picture where its place was
drawn at its depth, as a screen-space hit would, so a lantern or a rupee reflects as bright as the game draws it
(`RX_VK_RT_REFL_OWN=0`: lit flat as the others); off the picture it is lit flat. There are no screen-space hits, so
nothing that exists only on screen (Navi's glow, particles, a lamp's halo) shows in a reflection, and a hit does not
change as it leaves the screen. The frame before's picture (kept after the fog's composite by `rt_refl_capture.comp`)
only sets the light level of a hit. `RX_VK_RT_REFL_SCREEN=1` brings back the screen-space hits for comparison: a hit's
colour from that picture where it was on screen, and a 16-step march against the kept depth for rays the top level
misses.

A gem has no environment lookup to replace: the rupees' program (`a5ab9e9efb5f0553`) adds `c5[106]` x 30 x a sphere map
(a grey texture with a white, colour-fringed highlight, looked up where the view-space normal points) to its lit sum.
The linker finds that lookup by its red, green and blue each multiplied by the float 30 (2 of 1,545 programs in a cache:
the rupees' and `e2bb45349c57c184`) and calls `rt_refl_sheen` after it: one mirror ray off the facet (its normal from the
neighbouring pixels' places), its light brought to the map's scale so that the scene's middle light (the kept picture's
level times 0.3) comes out as the map's mean (its last level, sampled beside the texel). A miss keeps the game's texel.
Measured over a close rupee, the average brightness of the gem stays within 3 % (0.590 against 0.574, 0.509 against 0.508)
and the frame within the timing's noise (17.90 ms against 17.84). `RX_VK_RT_REFL_SHEEN` is the gain (1; 0 the game's map),
`RX_VK_RT_REFL_SHEEN_TINT` how much the map's own colour tints the traced light (1), `RX_VK_RT_REFL_SHEEN_SHARE` the traced
share against the texel (1); ctl `sheen=`, `sheentint=`, `sheenshare=`.

Programs are told apart by how they weigh the lookup: a fixed `F0` of 0.04 traces under roughness 0.35 (fading from
0.21), one ray; an `F0` from the material (water, armour, but also cloth) traces under 0.65 (these are the
Medium step of the Graphics tab's **Reflections: max roughness** row: Low 0.2 and 0.2, High 0.5 and 0.65, Max 1 and 1;
it applies at once). The guards' plates take the ground at 0.65, hardly at 0.5 and not at 0.35, so Medium keeps 0.65
for the class although it also traces banners, bunting and tunics with 2 rays for nothing visible: 1.5 ms of the
reflections' 3.3 at the Market's gate (6.28 ms a frame for the pass against 4.78 at 0.35); Low drops the class to 0.2.
It traces with 2 rays over the cone
from roughness 0.2. The dither is fixed to the pixel, so nothing changes frame to frame by itself. Neighbours share their
rays through quad subgroup swaps (`RX_VK_RT_REFL_SHARE`, 2 by default): for the material-`F0` class each pixel traces 2
rays and the 2 x 2 quad averages them, which smooths rough armour without a temporal filter (as steady frame to frame as
the game's own on Kakariko's guard), and a single-ray pixel takes the quad leader's answer when they are on the same
surface and its vector is within two pixels' angle of the leader's (more on a rough surface, by half its blur lobe), so
rippled water traces every pixel instead of drawing 2 x 2 tiles (`RX_VK_RT_REFL_SHARE=3`: the old 18-degree test). A device without quad operations in fragment shaders gets no reflections (the log says so). Without opacity
micromaps the rays leave the cut classes out (mask `0x85` in place of `0x97`), as GI does.

Shown: ten water surfaces (Lake Hylia, Zora's River, Zora's Fountain, Zora's Domain's pool, the Market's fountain,
Kokiri Forest's pond and stream, Gerudo Valley's stream, the Castle moat, Hyrule Field's river), Kakariko's guard's plate
armour (2 rays a pixel: 1 blotched the plate), and the Market's shop windows, which take the street and the shop fronts
(faint head-on, as glass is). On rough ground nothing changes measurably.

Open: textured hits off the picture (one tone an instance); a single leaf's or fence's outline in rippled water; the
material-`F0` class also takes cloth; the Temple of Time not reached yet. A debug
picture (`RX_VK_RT_DEBUG=refl...`) links a build that stores from every lit pixel and is much slower: never time a run
started with one.

## Reflection buffer

`RX_VK_RT_REFL_WAY=buffer` (read once at the start; unset or `inline`: #727's lookup, a ray query in every lit fragment) moves the reflections' rays out of the lit programs. Design:
`work/rt/research/design-reflection-buffer.md`. The code is ours, not #727's: `gpu/vk/vk_rt_refl_buf.cpp` (`vk_rt_refl_buf.h`), the rules without Vulkan `rt_refl_buf_policy.h`, the shaders
`shaders/rt_refl_buf_lookup.frag`, `rt_refl_buf_trace.comp` and `rt_refl_buf_count.comp` (`shaders/rt_refl_buf_build.sh`, headers of its own: #727's are never made again), `tests/test_rt_refl_buf.py`. In #727's
`vk_rt_refl.cpp` there are four hooks (`refl_patch_fragment`, `refl_set_layout`, `refl_bind_set`, the end of `refl_before_draw`), each marked `ours, not #727's`; nothing else of #727's knows it.

- **The lookup** is linked into the lit programs by #727's own linker (`rt_refl_spirv.h`, unchanged) in place of `rt_refl_lookup.frag`, at the same place (right after the game's specular
  environment lookup) with the same five globals. It has no ray, no quad operation and no march: after the same first steps as the inline lookup (the pixel's place from `gl_FragCoord`, the surface's
  normal from its neighbours, the vector kept above it, the origin's offset, the roughness gate: past the limit nothing is stored and the game's lookup stays) it **stores a request** into two
  storage images of the scene's size: `req0` RGBA32UI, the ray's origin (three float words) and the vector (octahedral, `packSnorm2x16`); `req1` RGBA8, the roughness, the flags byte (material F0,
  blended draw, water program, draw writes depth, normal stored, valid) and the geometric normal. Each request carries its own fragment depth (the origin comes from `gl_FragCoord.z`), so the
  water, which is not in the depth pre-pass, has all it needs. A pixel no lit fragment wrote is zero: no request. The module is given early fragment tests (as the guides' patch does), so only a
  fragment that passes its draw's depth test stores.
- **A blended draw stores too**, unlike the guides: the water is blended, drawn after the fog, and its request must replace the ground's below it. Draws into any other target bind the "off" set and
  the lookup returns before the store, as #727's does (the frame block's slot 0 is zero).
- **The set** is #727's reflection set slot (the number follows `after_gi` as before), our layout: #727's frame block (bound as it is: the limits, strength, decode and camera are the same words),
  a block of ours (a class of draw a frame), the two request images, the buffer and the outcome image.
- **The pass** (`shaders/rt_refl_buf_trace.comp`, four builds as the inline lookup has: micromaps and position fetch, plain, cut-outs by their bits with and without position fetch) runs at the first
  lit draw into the scene of a frame, right after #727's `prepare()` (the frame's block, this frame's top level and the kept picture of the frame before are there): **the requests of the frame before**
  are traced against **this** frame's top level, so a moving thing in a reflection is one frame fresher than at the end of the frame before. Its functions (`rt_refl_noise`, `rt_refl_screen`,
  `rt_refl_level`, `rt_refl_march`, `rt_refl_trace`) are `rt_refl_lookup.frag`'s, line for line (the test compares them): the same kinds (nothing, the top level's hit lit flat by the instance's mean
  albedo with the sun's shadow ray and the ambient, the march's, the kept picture where the hit was on it), the same near and far fades and bound, so that inline against buffer is a like-for-like
  comparison of cost and picture. With the hit's colour on (below) the flat tone of a hit is replaced and the grid's lights are added. The quad sharing is the inline rule done in shared memory (a workgroup of 8 x 8 is sixteen 2 x 2 quads: the first
  pixel traces, the others on the same surface take its answer when their vector is within two pixels' angle, or half the lobe; the material-F0 class's cone: each its own rays, the quad's answers
  averaged), because a rippled water traced in 2 x 2 tiles was seen with the inline lookup. `RX_VK_RT_REFL_SIZE=half`: a thread a 2 x 2 block, that block's first pixel's request, no sharing, the buffer at half size.
  It writes `buf` RGBA16F (the radiance times its share, the share) and `buf2` RGBA16F (the hit's distance, the reflecting surface's view depth in the camera the requests were stored in, the
  vector): the hit distance is what DLSS Ray Reconstruction and FSR Ray Regeneration will want. Then the request images are cleared for this frame's stores.
- **The hit's colour and the lights** (`-DHIT` builds of the pass, four as the others; `shaders/rt_refl_buf_hit.glsl`, `rt_lights.glsl`): needs **`RX_VK_RT_HIT=1`** (the scene makes the instances' records only with it, and with it the persistent instance store switches itself off, the records still made per frame, which costs render-thread time until that is lifted; without it the log says
  so once and the pass keeps the flat tone). A top level's hit that is lit flat takes the game's own base colour where its instance has a record: `rt_refl_hit.glsl` of the branch `feat/rt-refl-hit` (the same reads as
  `rt_hit_debug.comp`: the program's base colour as a residual of the table of residuals run op by op, a mesh card's texture, the ground's, or the one colour texture the scene picked; the triangle's coordinates read from
  the game's vertex and index memory by device address; the textures through the bindless table, set 1; the level from the ray cone's width and the triangle's texel density), the instance's mean albedo where there is
  none. Here it lives in the one compute pass, so its size costs the lit pipelines nothing (the branch's cost, 5 to 10 ms at Max and 12 times the pipeline compile, was the code in every lit module). Then, still on the
  flat branch and after the bound (which is on the sun's and the ambient's light), **the lights of our world light grid at the hit's place** are added as `rt_di_def.comp` adds them to a pixel: for each light of the grid's cell
  that reaches the hit (N.L > 0), `albedo * incident * (N.L / pi) * visibility * kInjectScale`, in the picture's units. What a hit pays for them in a town (the Market door by night: 124 lights, 7 to 9 ms with the textures at Max, against 4.5 ms at the pond) is the walk over the cell's lights (each an attenuation, a spot's `pow`), the shadow rays and the grid's reads, so it is cut four ways: the lights only for a reflecting surface under `hitlightrough` (0.35: a mirror shows a lit wall, a rough surface barely does); at most `hitwalk` (12) of a cell's lights are looked at; a light whose contribution (`albedo * incident * N.L / pi * kInjectScale`, in luminance) is under `hitfloor` (0.05) of the hit's own sun and ambient light is passed over, as the lantern pass's floor does; and **only the heaviest `hitrays` (1) lights get a shadow ray** (the Lamps picture's: the same start, stop and mask; `hitrays=0` walks and adds the heaviest two unshadowed, to time the walk apart from the rays); the others of the cell are left out, because a light that leaks through a wall shows and a small light missing does not. A hit that ends on the kept picture takes no walk (the flat branch only). The sun and the ambient are as they were.
  Switches (all live through the control file where they act at once): `hit=0|1|2` (`RX_VK_RT_REFL_HIT`: the game's colour off, on, on without the one-texture guess), `hitlights=0|1` (`RX_VK_RT_REFL_HIT_LIGHTS`),
  `hitrays=<0..8>`, `hitwalk=<1..32>`, `hitfloor=<share>`, `hitlightrough=<0..1>` (and `RX_VK_RT_REFL_HIT_WALK`, `_HIT_LIGHT_FLOOR`, `_HIT_LIGHT_ROUGH`), `hitsteps=<ops>` (the longest residual run, 128), `hitlod=<levels>` (a bias to the texture level, -4..8). `hitpipe=1` (`RX_VK_RT_REFL_HIT_PIPE`) runs the hit pass's pipeline with the hit's colour and the lights both off, to time what the variant costs by itself (a pass with the residuals' registers has fewer waves in flight for every ray, hit or not). The status line adds the hits by where their colour came from (residual exact, approximate, the one
  texture, mesh card, ground, record unusable, no record, switched off) and the light walk's counts (hits that took it, lights looked at, those under the floor, shadow rays, hits with a light that reaches them).
- **The lookup reads the buffer** where the reflection's IMAGE was a frame ago. The surface's world place (from `gl_FragCoord` through #727's `inv_view_proj`) put through the view-projection of the
  camera the requests were stored in (as drawn, jitter included; its w is the view depth the requests hold) names a texel: it must hold a request (`buf2.y > 0`) of a surface at the depth this one has
  (5 % and 2 cm: global illumination's temporal test), and that request's hit distance is read. A reflection is view dependent, so reading the surface's own texel is exact for a pure turn of the
  camera and lags on a move (the surface slides on the screen by more than the far image behind it does): the texel read is the **virtual position's**, the eye along the view ray for the distance to
  the surface plus that hit's distance, seen from the requests' camera (exact for a flat mirror; for a camera that stands it is the same texel; `RX_VK_RT_REFL_BUF_VIRTUAL=0` reads the surface's own).
  A texel whose request's vector is not within `RX_VK_RT_REFL_BUF_VECTOR` degrees of this pixel's (weight 1 up to half of it, 0 at it) does not answer alone: **a rippled surface's vector changes
  from one frame to the next by more than that** (14 % of the pond's lookups failed a 10 degree test at a camera that stood), so the (2 n + 1) x (2 n + 1) texels round it
  (`RX_VK_RT_REFL_BUF_SEARCH`, n = 2) are looked at. Each (but the surface's own texel, which the depth test has already said holds this surface) must hold a request whose reflecting surface, put back in the world from its texel and depth (the three rows x, y, w of the requests' view-projection solved for the point: no point of the ray at a fixed depth, whose rebuild from two large world coordinates loses its digits), is on this pixel's tangent plane (0.03 of
  the distance and 5 cm, and 1.5 times the footprint a pixel has on that surface, `far * pixel angle / cos`: a slanted surface moves far along itself for a texel or the upscaler's jitter; the normal is the surface's own, from the depth's derivatives, never the normal map's), and the best vector wins; the vector's tolerance is `RX_VK_RT_REFL_BUF_VECTOR` for a smooth pixel and its lobe, `2 * roughness^2 * cone` (held at 60 degrees), for a rough one: a normal map's texel that the jitter picks anew each frame is no change within the lobe: a distant scene's reflection depends on the direction and hardly on where on the water it is seen from, so a neighbour whose vector matches gives
  the answer this pixel's own previous request could not. What it returns is what the inline lookup returned with that answer: `out = (own * (1 - w) + found.rgb * share) / s`, `w = share * found.a`, own
  the game's cube lookup decoded; where there is no valid answer (no buffer this frame, off the screen, no request, another depth, not on the plane, no vector near) the game's own result, untouched.
- **Counters** (`vk: rt refl buffer:` status line, a few frames after each sampled frame: the first, then every 600): the lit draws of a frame by kind (opaque, opaque with depth write, blended,
  of the water programs `51b56e5cab37da1f` and `77882e71868293d1`, into other targets), the requests of a sampled frame and how many are of each flag, what each lookup's fragment did (took the
  buffer's answer, gate, no buffer, off screen, no request, depth or vector disagreed), and the pass's ray queries, the requests that took a neighbour's answer and those whose ray found nothing.
  The lit programs cannot count (the linker has no atomics): on a sampled frame each fragment stores its outcome into an image and `rt_refl_buf_count.comp` counts it the frame after, with the requests.
  `RX_VK_PASS_TIMING=1` times the pass (`rt refl buffer: rays`). A second line, `vk: rt refl buffer: lookup fragments by program on the sampled frame:`, gives the five programs (their keys) whose lit draws had the most lookup fragments: on a sampled frame each
  program gets a slot, stored beside the outcome.
- **Switches and the control file**: see the [Switches](#switches) table. A word of #727's control file that acts on the frame block (`off`, `on`, `strength`, `rough`, `metal`, `length`, `mask`, `rays`,
  `metalrays`, `cone`, `share`, `dither`, `sun`, `ambient`, `bound`, `near`, `nearfar`, `glow`, `own`, `screen`, `steps`, `stride`, `thickness`, `marchall`) reaches the buffer way, the roughness
  limits (`rough`, `metal`, the Graphics tab's **Reflections: max roughness** row) at once, on the lookup's gate; the rest are read by the pass, the next frame. `view=` (the debug pictures) and
  `RX_VK_RT_DEBUG=refl...` do nothing in it: they need #727's slower lookup build. `sheen`, `sheentint`, `sheenshare`, `sheenbits` (the gems) do nothing either, below.
- **A gem's sphere map** (the rupees, `RX_VK_RT_REFL_SHEEN`) is #727's hook in the inline lookup (`rt_refl_sheen`, linked where the program has a sphere-map lookup with a factor 30); our lookup has no such
  function, so the linker leaves those lookups alone: a gem keeps the game's own texel in the buffer way.

## Local lights

The game keeps its local lights (lamps, torches, the fairy) in one list that every lit draw is given: the first storage block of the
vertex stage (the lit fragment programs read it as their storage block 1), 16 bytes of header, then records of 96 bytes. The block and
its first layout were found by JayDeGoodz (pull request #815); what the words mean was read from the game's lit fragment programs (from the
program cache, offline), where #815 guessed:

| Word | Meaning |
|---|---|
| 0 (integer) | the light's type: 5 a record to skip, 0 a point light, 1 a spot, 2 a sphere, 100 and up the fairy (100) and volume lights |
| 4 to 6 | colour, in the units of the sun's colour (nothing rescales it) |
| 7 | one over the range: the window is `clamp(1 - (d / range)^4)^2` |
| 8 to 10 | where it is |
| 11 | a spot: the inner cone's cosine; a sphere: one over its radius |
| 12 to 14 | a point light or a spot: the denominator `w12 + w13 d + w14 d^2` |
| 15 | a spot: the outer cone's cosine |
| 16 to 18 | a spot: the direction (light to scene) |
| 19 | a spot: the exponent of the penumbra (#815's "kind" 2 is an exponent of 2) |
| 21 | the near fade distance (a spot), factor `x^6 (7 - 6x)` with `x = d / w21`; for 100 and up the radius of its falloff |

A point light's attenuation is the window over the denominator; a spot's adds the near fade and its cone (1 inside the inner cone,
`((cos - outer) / (inner - outer))^exponent` between the cones, 0 outside); a sphere's is the window over `max(d / radius, 1)^2`; for 100 and
up the point-like `window / (1 + max(d - w21, 0.001)^2)`, which is only one of three models the game picks through a table of run-time
constants (which type picks which is not determined, and the two volume models are not carried). A sphere's horizon term and its light moved
to the sphere's closest point use the view vector and are not carried either, nor the game's light mask (screen-space shadows on lamps),
which does not belong at a ray's hit. The header and the 48 bytes after the records are not read by the lit programs, and the game caps the
lamps one pixel loops over at a run-time value that is not known.

`vk_rt_lights.cpp` reads the list once a frame, at the first draw into the scene's targets that has it, so no pass of its own runs over the
draws; `rt_lights_policy.h` decodes it (with no Vulkan in it, so `tests/test_rt_lights.py` runs it on invented blocks) and refuses a block that
is not the list, and a record that is not a light (type 5 or one the lit programs were not seen to handle, a word its type reads that is not
finite, no colour, a range of nothing). A pass takes the frame's list with `rt::lights(cmd)`: a storage buffer of 64 lamps at most (80
bytes each), uploaded when the list changed, laid out as `shaders/rt_lights.glsl` declares it, which also has `rt_light_attenuation`,
`rt_light_incident` (the lamp's colour times the attenuation, and the direction to it) and `rt_light_radiance` (the game's diffuse light at a
point: colour times attenuation times `max(N . L, 0) / pi`, to be multiplied with the albedo); `rt_lights_policy.h` has the same arithmetic in
C++, which the test checks on numbers. Nothing uses it yet: `RX_VK_RT_LIGHTS=1` reads it alone, so that it can be checked in the game first.

`RX_VK_RT_LIGHTS_LOG=<n>` logs every n-th frame that has a list, one line: `vk: rt: lights: frame <f>: <k> lamps : <type name> (<type>) at <x>
<y> <z> range <r> colour <r> <g> <b>; ...` for the first four, with `cone <inner> <outer> exp <e>` for a spot and `radius <r>` for a sphere.
`(glow)` (a range under half a unit: an effect's glow, not a lamp) marks a lamp. A block that is not the list is logged once (`... is not
the game's lamp list`).

## Emitter lights

Most of a town's lanterns have no lamp in the game's list (it holds a few spot lights; the warm light around the rest at night is the game's
ambient), and the lamp shadows and the passes that read the lamps see black there. An emitter light is a light of ours made of something the
game draws as glowing: for the lanterns, the bulb. They are in the light grid and the Lamps picture, and in the final picture with the
bit 32 ([Lantern lights in the picture](#lantern-lights-in-the-picture)) (`gpu/vk/vk_rt_emitters.cpp`, the rules with no Vulkan in `rt_emitters_policy.h`, `tests/test_rt_emitters.py`). Four kinds: the bulbs of the
lanterns, the panes (lit surfaces that glow by a draw word), the glass of a lantern, and the **windows** (a pane of a program whose colour depends on the view: [The windows](#the-windows)).

**The bulb** (read from the program cache's SPIR-V, `work/rt/research/emitters-notebook.md` has the readings and the numbers). The lanterns' bulb is a
small ball (80 triangles, radius 5 cm) drawn by an unlit program (program `38cdd9d8563b16eb` in the census; a sibling, `59ec5d3f2d533912`, by day).
Its fragment stage stores the four words `c3[12..15]` of the draw's constant block 3 as colour and alpha and nothing else (no texture, no storage
block, no varying); the blend is source alpha / one minus source alpha into the scene's `B10G11R11` colour, so the player sees `rgb * alpha` over the
scene, in a target that holds more than 1. Its vertex stage places the ball with the object block's matrix `c4[0..11]` alone and does **not** add
the block's words 16 to 18, the origin the lit programs' vertex stages add (the census' `pos` for it did, and was wrong where those words held other
numbers: the places 100 m and 101 m off, the z of 2539). The colour is the game's own strength of that lantern at this time of day: 6.7 at the Market's
gate by night, 0.16 by day (the same lanterns are drawn by day, 52 of them), its hue 1 : 0.477 : 0.153 like the game's lantern lamps (the Market's
wall lanterns have spot lamps of 16.5 with that hue; the bulbs next to them show 13.8 to 27), and it is the same value every frame, not a flicker.

- **Which draws.** A draw into the scene's colour and depth (`B10G11R11` and `D32F`, as the scene's own draws) that is blended, whose fragment program
  the emission analysis (`rt_emit_spirv.h`) finds unlit with a colour of draw words alone (no texture, vertex or pixel term: `exact`) and whose blend
  we know (source one: weight 1; source alpha with one or one minus source alpha: weight alpha); an indexed triangle list of at most 512 triangles
  with a position stream whose bounds have a radius of at most 0.5 m. The rule names no program. The prefilter (no textures, no storage blocks,
  no constant block 5 or 6) leaves a handful of programs, each read once.
- **Where it is.** The centre of the ball's vertices through the object block's matrix with no origin added; a place more than 500 m from the camera
  is no place. The first 20 new lights tell the block's words 16 to 18 too, so that a run settles the origin.
- **Its strength**, in the game's lamp units: **colour `C = rgb * weight`** (times the live gain when it is given to the passes) (a lamp record's colour is an irradiance, and the game's own lantern
  lamps have the size the bulbs show, with no factor: a factor of pi, which radiance to irradiance would give, makes them 3 times the game's),
  a **sphere of radius `R = 15 cm`** (`RX_VK_RT_BULB_RADIUS`; the game's gate lamps are 10 cm), larger where `C` would pass `colour_max` (100: the game's
  brightest lamp seen is 60): `R = 0.15 * sqrt(Cmax / 100)` and the colour scaled to 100, which keeps the far field `C R^2`. A bulb under 0.05 is a
  lantern that is out (Kakariko's far ones at 0.04) and gives no light. The chosen numbers, none the game's: the gain (`RX_VK_RT_EMITTER_GAIN`, 1),
  the radius, `colour_max` (`RX_VK_RT_EMITTER_MAX`), and the **range**: the distance where the sphere's irradiance `C R^2 / d^2` has fallen to
  `RX_VK_RT_EMITTER_CUTOFF` (0.02), at most `RX_VK_RT_EMITTER_RANGE` (30 m), at least two radii. A bulb of 13.8 reaches 3.9 m, one of 100 reaches 28 m.
- **One light a lantern.** Lights are by place (within 5 cm one), the latest values stand (the stronger of two draws of a frame). A bulb with a game
  lamp of its own within 0.6 m (the spot or sphere lamps of the Market's wall lanterns and the gate's) is left out of the passes' list, and counted,
  so that a lantern is lit once. The glow family of the earlier attempt (a lit material's `c5` glow parameters) is gone: it does not occur at all in
  Kakariko at night, the Market and the Temple of Time (census: no `pixel:...point` family there), and elsewhere it found nothing the bulbs miss.
- **How long.** A light is held for the area: the draws only come while a lantern is in view, and one behind the camera still lights the street. It
  goes when the scene's camera jumps more than 30 m between two frames, when 120 frames pass with no scene (a loading screen), or, with
  `RX_VK_RT_EMITTER_KEEP=<n>`, when it has not been drawn for n frames. 1024 lights at most (`RX_VK_RT_GRID_LIGHTS`; the rest are counted and refused). Needs
  `RX_VK_RT_REMEMBER` (on by default), whose block carries the camera hook.
- **Into the passes' lights.** The game's lamps are `rt::lights(cmd)`'s short global list (64 records at most, as before), which every pixel loops over. The lights we make are NOT in it and
  are not ranked for the camera: they are in the **light grid** ([Light grid](#light-grid)), where which lights reach a surface depends on where the surface is. A light with a game lamp of its
  own and a glass that a bulb stands for are not entered. The game's lamp shadows inside its lit programs read the game's own list in the game's own buffer and do not know ours. In the Lamps picture
  each has its ray, which stops short of the light by its radius plus 0.1 m (it sits inside its housing; the game's lamps keep the lamp shadows' 0.15 m).
- **The gain, live.** The lantern light is the first of the [look settings](#look-settings) (row **Lantern light**, <kbd>F5</kbd> and <kbd>F6</kbd> by default, `RX_VK_RT_EMITTER_GAIN` for a run, x0.328 at the start): a factor 1.25 a step, from x0.018 to x55.5, the middle step exactly x1. The held lights keep the colour they were made with (at gain 1, no `* t.gain` is left in the making); the light grid's lights have the colour times the gain (`apply_colour`, `rt_emitters_policy.h`; the lights' words only, never the grid), so a change needs no relight and no restart. The gain scales the colour and nothing else: a light's range, radius, place and kind, and which lights are made, are those at gain 1, so a lower gain makes every light dimmer by the same factor. It does not apply `colour_max` (the light's colour at its surface is 100 at gain 1; a stronger gain goes past it).
- **Switches.** `RX_VK_RT_EMITTERS=<0|1>` (on by default when `RX_VK_RT_LIGHTS` is on, and never without it), `RX_VK_RT_EMITTER_GAIN`,
  `RX_VK_RT_EMITTER_CUTOFF`, `RX_VK_RT_EMITTER_RANGE`, `RX_VK_RT_EMITTER_KEEP`, `RX_VK_RT_EMITTER_MAX`, `RX_VK_RT_BULB_RADIUS`, `RX_VK_RT_PANES=<0|1>` (1),
  `RX_VK_RT_PANE_SHARE` (0.5), `RX_VK_RT_GLOW` (below), `RX_VK_RT_ISLAND_GAP` (0.5), `RX_VK_RT_EMITTER_LIST=<n>`, `RX_VK_RT_SHOW_MARKS=<0|1>` (below), and `RX_VK_RT_SHOW_LAMPS=<all|game|emitters>`
  (the Lamps picture: both, the game's lamps alone, or ours alone).
- **The log.** The new lights of an area are told, up to 256 (`vk: rt emitters: new light <n> (a bulb of program <key>) at <x y z>: drawn colour ... alpha ... (blend src
  <n> dst <n>), light colour ..., radius ... m, range ... m; the block's words 16-18 (not added) ...`), a change of area (`another area ...: <n> lights let
  go`), and every 600 frames one line: `vk: rt emitters: frame <f>: <n> unlit draws looked at; bulb draws by program: <key> x<n> ...; <n> new lights, <n>
  merged; not made: <reason> <n> ...; <n> lights held (cap 256; ...), <n> of them have a game lamp; brightest colour ... at ... radius ... range ...`.

- **Looking at the lights** (the lantern lights' own switches; all read in `vk_rt_emitters.cpp`, `rt_emitters_report.h`, `tests/test_rt_emitters.py`):
  - `RX_VK_RT_EMITTER_LIST=<n>` (or `list=<n>` in the lamp shadows' control file `RX_VK_RT_LAMPS_CTL`, while the game runs; 0 never) tells the **full list** every n-th frame
    that the passes ask for the lights (the Lamps picture asks every frame): `vk: rt emitters: list frame <f>: <n> lights held, <g> in the grid, <a> with a game lamp, <m> merged`,
    then a line a held light by key: `vk: rt emitters: light <i> kind=<bulb|pane|window|glass> prog=<key> place=<x,y,z> radius= range= colour=<r,g,b> stop= src=<game|texture-share>
    gpu=<yes (in the grid)|no (a game lamp is there)|no (merged)> str=<peak colour x weight>` and `area= bound= normal= merged-into=` where they apply.
  - The status line (every 600 frames) is followed by a line for the **light grid** (below) and one line a
    program looked at, up to 48: `vk: rt emitters: program <key> (bulb|glow|window): <n> draws, <n> gave a light (<n> new, <n> merged with another draw of the frame); refused: <reason> <n> ...`.
  - `RX_VK_RT_SHOW_MARKS=1` (or `marks=<0|1>` in the control file) puts a **mark** at each light's place in the Lamps picture: a disc 5 pixels wide, over everything and
    through walls (the camera's ray through a pixel that passes within 5 pixels of the light), orange for a bulb, cyan for a pane, magenta for a glass, yellow for a window, white for a game lamp,
    4 times as bright as the picture's unit. A lantern with no mark has no light; a mark away from its lantern says where the light sits. The marks follow `RX_VK_RT_SHOW_LAMPS`.

**Islands.** A draw is split into islands before its lights are made: triangles that share a vertex place (to a millimetre) are one island, each island its own shape with its own
surface, bounds and light (`rt_emit_islands.h`). The door's four lattice lanterns are one batched draw of program `a1c74226a51fb7ce` (one instance under three lanterns of 80, 62 and 64
triangles): one draw, one light for each lantern. An island of 1024 triangles or fewer; a draw of 4096 or fewer; 64 islands. A draw's islands are kept by its geometry's key (its index
range, position stream, winding and object block), so a static draw's triangles are read once; the cache goes with the area.

**Groups.** The islands of one draw whose boxes lie within `RX_VK_RT_ISLAND_GAP` (0.5 by default; 0: no grouping) times the larger one's half-diagonal of each other are ONE shape: a lantern's
glass arrives as several flat islands (a side each, or a lattice field each), which together are one lantern. The group's surface is all its triangles' (area, area-weighted normal sum,
centroid), its bounds the box of all of them: a group whose normals cancel (`|sum| / area < 0.6`) is closed and becomes ONE glass (a sphere at the group's centre, the group's bounds as its
radius, the far field `L A / 4` of the whole group: the summed emission), a group that stays flat (a window of several fields in one plane) ONE pane over the group's extent. A bulb inside a
group's bounds still merges into it. The list line of a glass or a pane says `shown=<r,g,b>` (the folded colour of its draw, before the share), `area=`, `bound=` and `islands=<n>/<m>` (the
islands in this shape / the shapes of the draw), and the table's row for a program, the rule that refused its shapes with the first one's numbers: `refused: shape: area under the glass
minimum (0.02 m2) 40 ...; e.g. shape: area under the glass minimum (0.02 m2): area 0.0123 m2, bounds radius 0.080 m, 8 triangles, |sum|/area 0.12, 1 islands, at x y z`.

**What it costs.** For a draw seen before (the cache warm) one frame costs: the object block (19 floats, one read), the draw's mesh key (three index reads and the three vertices they name: 6 small
reads), a table look-up, and for each of the draw's shapes the arithmetic of `make_pane` and one list update; no vertex or index range is read and no island is split. A new draw costs its
triangles' reads and the split once (up to 4096 triangles; the status line's `islands:` line says how many were made and the time they took). The bulbs' bounds and the glow family's falloff
are kept by the mesh key as well (they read up to 384 vertices a draw a frame before); the census (`RX_VK_RT_EMIT_CENSUS`) and the probes still read the draws they look at, on the sampled frames
only.

**What lights the glass (the lantern glass `a1c74226a51fb7ce`, the door's panes `f76f461080f8dc36`)**, read from their SPIR-V (`work/rt/research/emitters3-notebook.md`): the colour they
store is `lit + emission`, `emission = c5[32..34] * c5[106] * c6[225] * (a rim factor of the normal and the view: (c5[73] + |N.V|^c5[72]) [* c5[74]], clamped to 1 in the glass) * (a
texture)`, where `c5[106]` is the draw's intensity and `c6[225]`, a word of the light block, the frame's scale of the emission. The analysis counted every word of the light block as a light's
source, 0 with the lights off, so it called both programs `none`; a lit program that is `none` is now read again with the product `c5[106] * c6[225]` kept (`rt_emit_spirv.h`; the
second reading stands only if it finds an emission, so no other program changes: 45 of the cache's 46,412 fragment stages go from `none` to `emits`). Their class is `pixel` with
dependence `view` (the rim), folded as an upper bound (`fold_bound`: a factor of the pixel is its largest, the rim `c5[73] + 1` clamped where the program clamps it, a texture 1 or, under a
negation (`1 - t.a`), 0). The light is the glass's: its strength is that emission, `RX_VK_RT_PANE_SHARE` standing for the texture's mean.

**The glass.** A closed glowing object (the normals of its triangles cancel; area from 0.02 m2, bounds within 1.5 m; the fairy's four programs are never one) is a
lantern's glass: **one sphere light at the centre of its bounds with the bounds' radius**, colour `C = L A / (4 R^2)` (the far field `L A / 4` of the sphere of its area, kept
whatever `R`, at most `pi L`), `L` the folded colour times `RX_VK_RT_PANE_SHARE`. A **bulb whose centre lies inside** the glass's bounds (5 cm slack) is the same lantern: its
light stands (its colour is the game's own, the glass's a guess), the glass is merged into it (`gpu=no (merged)`), and the bulb's shadow ray stops outside the glass. Two glasses of one
place (its two layers) are one, the stronger standing. A game lamp within 0.6 m of the glass's centre (or its bounds) leaves it out as it does a bulb. The **shadow ray of every
light of ours** ends `max(radius, stop) + 0.1 m` short of the light, `stop` the bounds' radius of the glass or pane it was made from (`RtLight.quad.y` of our records; a bulb's is its
own radius), so that the lantern's own opaque geometry does not shadow it, in the Lamps picture, the one place the lights are traced.

**Which lit programs make lights** (`RX_VK_RT_GLOW=<family|solid|view|residue|none>`, the family, `solid` and `view` by default). `family` is #727's own glow family
(`emission_note` in `vk_rt_scene.cpp`, the lanterns' glass, the doors' panes: a program whose constant block 5 is indexed at run time, used size 65536): its decision is
repeated from the same words, `c5[106]` (intensity), `c5[75]` (power), `c5[72]` (radius, 0.01 to 1), the colour table `c5[4j+32..34]` with `j = c5[78]`, the point `c5[56..58]`, and
the falloff over the draw's vertices (up to 384 of its index range, in the model's space), so a material slot that glows there gives a light here: colour
`intensity * power / radius^2 * falloff * 0.5 * c`, then the draw's surface and bounds as for any pane or glass; the mask texture's mean is not read back, `RX_VK_RT_PANE_SHARE`
stands for it (the light's line says `src=texture-share`). It is tried first; the analysis' classes follow for the other programs. `solid`: class `solid`, dependence `solid` (above: a tint, an intensity word
of the material block, a texture at the vertex stage's coordinates, taken as 1 and then scaled by `RX_VK_RT_PANE_SHARE`: the texture's mean is not read back). `view` adds class
`pixel` with dependence `view`: the same with a factor of the normal or the view vector (a rim), also taken as 1, so an upper bound; the light's line says `class pixel/view`.
`residue` is an experiment: it adds class `residue` with dependence `solid`, a lit program whose colour with the lights off is draw words and textures that no word of the material
block gates (it may be baked light as well as a glow); it reads every lit program once. `none` leaves the lit programs out. The programs the analysis refuses or
judges dark are the census' to name (`RX_VK_RT_EMIT_CENSUS`: the `near` lines).

**The panes (windows and other lit glowing surfaces)** (`pane_draw` in `vk_rt_emitters.cpp`; the numbers and the reading are in the notebook). Some lit
materials glow by a draw word: the Market street's `6632b6fd1c32da37`, `fdc8e3a0c08d599d`, `73a306738ebf18ba` (`solid:c1+gate`, 64 to 278 triangles, radius
0.3 to 0.55 m, three objects at `3.2 / 6.5 / 7.4, 102.3, 18.9`: one wall, 2.3 m up, 3.3 m apart, two layers each: windows). Read from the SPIR-V of
`6632b6fd1c32da37`: the output is the lit sum plus `texture * c5[106]` (and alpha `c5[107] * c4[24]`): the glow is a colour texture times the draw's intensity
word `c5[106]`, which the CPU sets (0 when the glow is off), with no per-pixel factor, so it is the same from every camera position.

- **Which draws.** A draw into the scene's colour whose lit program the emission analysis calls `emits`, class `solid`, dependence `solid` (`rt_emit_spirv.h`;
  at most 3 programs are read a frame, the others wait: `program not read yet` in the status line), folded with the draw's words, the texture taken as 1: a
  draw whose words give 0 (by day, if the CPU switches the window so) gives no light and drops the one it had.
- **The surface** is the draw's triangles through the object block's matrix with its origin (lit vertex stages add it), by the winding (`s.poly.front`, as the
  scene's instances take it: the front face the game draws, toward the street): its area `A`, its centroid and the area-weighted normal sum. Over 400 m2 or over 1024
  triangles it is no window. `|sum| / A >= 0.6`: a **pane**, one-sided, from 0.1 m2 (the fairy's parts are smaller); else a closed glowing object, from 0.02 m2 (a lantern's glass is
  0.1 and up; the fairy's four programs are named and left out).
- **The light.** Radiance `L = rgb * share * gain`, `share` = `RX_VK_RT_PANE_SHARE` (0.5: the texture's mean, which is not known; a choice). A pane is an
  **area record** (type 200, ours: `rt_lights_policy.h` `kTypeArea`, `rt_lights.glsl` `RT_LIGHT_AREA`): colour `L`, direction the outward normal, `quad.x` the
  area, and its irradiance at distance `d` on the side it faces is `L * A * cos(theta_e) / (d^2 + A)` times the lamp window (inverse-square beyond a few times its
  size, the near field bounded by `L`, nothing behind the pane or edge-on); range where that falls to the cutoff (a 1 m2 pane of `L` 0.5 reaches 4.9 m). A
  closed object whose bounds are larger than 1.5 m is a sphere of the same area at its centroid (`R = sqrt(A / 4 pi)`, colour `pi * L`, far field `L A / 4`); a smaller one is a
  glass (below).
- **Not the camera's.** Nothing of it depends on the view: the program is `solid`, the surface and the words are the draw's. It is held for the area like the
  bulbs (a window behind the camera or round a corner still lights the street): until the camera jumps 30 m, 120 frames pass with no scene, or its words give 0.
  Panes within 0.5 m are one window (the glass and its inner layer are two draws; the stronger by `L A` stands).
- **The Lamps picture** shows an area light with its shadow ray to the pane's centre, stopping short of it by the radius of the disc of its area plus 0.1 m: one
  sample; sampling the area for soft shadows is a later step.
- **Not made lights**: the unlit view-dependent programs the census listed at night, `edd50455bcaa915d` and `396ca2ff2f50755f` (Zora's) in Kakariko and the Market's `0d0e66bdcf5884a9`,
  `66e4128dab66d64a`, `9d8bf44efb1d4845`, `cb18946c308c5f72`, `80184a071ec0d1f5`, were thought to be windows with an interior. They are **not windows**: see [The windows](#the-windows).
  The `residue` programs at the gate (`6dd1...`, `268e...`, `ee2b...`, `b426...`) are the same by day and by night: not windows either.

#### The windows

A **window** is a flat pane (an area light, as above) whose program's colour depends on the view: the emission analysis calls its class `pixel` and its dependence `view`
(`RX_VK_RT_GLOW=view`, on by default), and its colour is `tint * intensity * (a rim of the normal and the view) * (a texture)`. The rim is `c5[73] + |N.V|^c5[72]`, in some programs
clamped by `* c5[74]`: bright looked at head-on, dark at a grazing angle, the game's fade of a window by the angle. Those are the programs `f76f461080f8dc36` (the Market's door),
`591ff526842d6e54`, `6aaa30c5e1ef7654` (the square's 36 panes), `7b79f7353d5c033d`, `1ab87149dd1694af` and the like (the glow rows of `emitters3-notebook.md`).

- **The light** is the window's **head-on** colour, the same from every camera position: the rim factor at `|N.V| = 1` (`rt_emit_eval.h fold_bound`: a factor of the pixel is taken at its
  largest, so `c5[73] + |N.V|^c5[72]` is `c5[73] + 1`, a clamp above it keeps it), the texture taken as 1 and then `RX_VK_RT_PANE_SHARE` (0.5) times it, times the pane's area, as an area
  light facing outward along the pane's **own** normal (its winding by `s.poly.front`), never along the direction to the camera: a camera behind the pane gives the same light. A window
  of a texture that is a cube map of an interior, or a parallax room, would be taken by that texture's mean in the same way; no program read has one.
- **A window whose program flips its normal for a back face** (Kakariko's lit lattice windows, `3be28542db4ee637`: a lit program, `pixel:vtx+m1+x2+gate`, emission `c5[32..34] * c5[106] * c6[225] * (1 - t.a) * (c5[73] +
  |N.V|^c5[72])`, the same make as the Market's `f76f461080f8dc36`, `591ff526842d6e54`, `6aaa30c5e1ef7654`) was not a light at first: the analysis calls its dependence `screen`, because it reads the front-facing flag
  (the normal is turned round for a back face; the rim takes the absolute value of `N.V`, so the flag changes no head-on value), and `RX_VK_RT_GLOW=view` takes class `pixel` with dependence `view` only. The rule that
  admits it (`rt_emit_policy.h front_only_screen`, used by `lit_of`): the ONLY screen leaf is the front-facing flag (no fragment position, derivative, wave operation or texture at a screen coordinate), the program has
  no point of its own (the lantern family's glow has its own path), and it is gated by **both** the draw's intensity `c5[106]` and the frame's emission scale `c6[225]` (the product the time of day moves). Of the cache's 46,412
  fragment stages, 31 programs have that gate: 29 were `view` or `solid` already and the rule adds this one (77 gated `pixel` stages have the flag as their only screen leaf: the other 75 are gated by `c5[227]`, `c5[60]`
  or `c5[106]` alone and stay refused, as a surface with no night switch of its own is not a window). Signs, sky cards, decals, particles and the interface are kept out by what they are not: lit programs gated by the
  scaled emission, flat or closed shapes of 0.04 to 400 m2 in world geometry, which the pane rules below count and refuse by reason (`window not made: ...` in the status line); particles are instanced and never reach the hook.
- **Where it lives.** A window light is held like every pane: a static draw's shapes are kept by the draw's geometry, the light exists once the game has drawn the window (not while it is on
  screen) and until the camera jumps 30 m, 120 frames pass with no scene (a loading screen), or its gate says 0. The gate is the program's own: the draw words that kill its emission
  (`c5[106]`, the draw's intensity; `c5[74]` for some; and the product `c5[106] * c6[225]` of the frame's emission scale) are folded every frame it is drawn, and a window whose colour is under
  `kPaneMin` (0.02) is `dim`: its light is dropped at once (`dropped (switched off)`) and comes back when the game draws it lit again: the game's switching of the windows with the time of day.
  A window the game is not drawing (round a corner, behind the camera) keeps the colour it was last drawn with.
- **What is told.** The list's line says `kind=window`, the program table's row `(window)`, the Lamps picture's mark is yellow, and the status line (every 600 frames) says `windows (view-dependent
  panes, lit head-on): <n> shapes made a light (<m> new), <k> held; windows not made: <reason> <n> ...`: the reasons are the table's (`dim`, `far`, `no place`, `shape: ...`).
- **What the instanced draws of `edd50455bcaa915d` and its kin are.** Read from their SPIR-V (`work/rt/research/windows-notebook.md`): the vertex stage takes a particle's state from a 256, 272 or
  288 byte record of a storage block picked by an instance table, reads a clock (a word every instance shares) and compares it with the record's start time and lifetime to cull the particle,
  orients and scales a sprite from the record and moves its texture coordinate with the particle's age; the fragment stage lights it in six directions from the probe and the light block, with
  a dissolve by a noise texture and the alpha of the sprite's texture. By what they do they are smoke, mist or dust: `0d0e66bdcf5884a9`, `66e4128dab66d64a`, `9d8bf44efb1d4845`, `cb18946c308c5f72`
  and `80184a071ec0d1f5` are the same system as `edd50455bcaa915d` (not seen in the game: read from the code). `0b5964d24dc14649` is the night sky's stars (a 32-byte record a star by the vertex number, a
  hashed jitter, a colour from a temperature curve, a ray against a sphere in the fragment stage). **None emits**: their colour is the world's light on a sprite (every term of it is scaled by the
  light block's words), and a particle has no pane and no normal to light from. The rule that keeps them out is the analysis': *a draw whose vertex stage reads per-instance records from storage
  blocks and a word that is the same for every instance (a clock) is a particle system's* (`rt_emit_records.h Map::particle()`), found from the stage's reads and never by a program's name; the
  census tells `particle=1` on its lines for them and counts them in the summary (`particles=`). They are drawn instanced, and an instanced draw never reaches the emitters' hook (`vk_rt_scene.cpp`
  returns for it before the material), so no light of ours can come of one.

Not determined: the choices above; whether the bulb's colour is the strength a lamp at that lantern would have (the log's `has a game lamp` count and the
Lamps picture next to the game's lamps tell); whether the Market's three objects glow by night only (no day census of the street: the gate's pair has none of their
programs), which way a pane's winding faces, and the panes' texture mean.

## Light grid

Which lights reach a surface must depend on where the SURFACE is, never on where the camera is, and no light within reach of a visible surface may be left out for want of a slot. Ranking
the lights we make for the camera (an earlier version: 51 slots of 201 held lights, the choice by strength over distance squared at the camera) made lights turn on and off as the camera moved.
The lights we make (bulbs, glass, panes: [Emitter lights](#emitter-lights)) are therefore in a **world grid** of cubic cells; the game's own lamps (few, some moving: the fairy) stay the short
global list of `rt::lights(cmd)` that every pixel loops over. `rt_light_grid.h` (the rules, no Vulkan), `shaders/rt_lights.glsl` (`rt_grid_*`, where `RT_GRID_BINDING` is defined),
`vk_rt_emitters.cpp` (`grid_frame`), `vk_rt_lights.cpp` (the upload), `tests/test_rt_light_grid.py`.

- **The cells.** Cubes of `RX_VK_RT_GRID_CELL` metres (8). A light is entered in every cell its range sphere (the range it is made with, times 1.25 of headroom) touches. A cell holds at most
  `RX_VK_RT_GRID_PER_CELL` (24) lights: when more reach it, the ones with the most irradiance at the cell's centre stay (`S / (d^2 + w)` times the lamp window, ties by the light's key): a
  choice of the cell and the lights alone, the same from every camera position and whatever the order the lights came in. The cells that overflowed and the entries dropped are counted.
- **The buffer** (one storage buffer of 32-bit words, `Lights::grid`; bound after the game's lamps in the Lamps picture, binding 4): a header of 8 words (table size, light count, index count, the
  cell size's bits, the table's first word, the index list's first word, the most probes a look-up takes), then the lights' region (`RX_VK_RT_GRID_LIGHTS` (1024) records of 20 words,
  `RtLight`'s layout, colour with the live gain and the fade in it), then the table (4 words a bucket: `cx & 0xffff | (cy & 0xffff) << 16`, `cz & 0xffff | 0x10000`, the first index, the
  count; a power of 2 of at least twice the cells, linear probing from `hash(cell) & (size - 1)`, `hash` = three primes xor, `h ^= h >> 16; h *= 0x7feb352d; h ^= h >> 15`, the same 32-bit
  wrapping arithmetic in the C++ and the shader), then the index list (a light's number a word). A cell's coordinates are `floor(p / cell)` in 16 bits each (a world of 524 km: further cells alias).
- **The interface.** In a shader: define `RT_GRID_BINDING` (and `RT_LIGHTS_SET`) before `#include "rt_lights.glsl"`, then `uvec2 c = rt_grid_cell(world_position);` gives the first index word and the
  count of the cell, `rt_grid_light(rt_grid[c.x + j])` the light (an `RtLight`: `rt_light_radiance(l, P, N)` is its term, as for the game's), `rt_grid_count()` all of them (the marks). In C++:
  `rt_grid::Book::update(lights, gain, dt)`, `build`, `find`; `emitters::grid_frame` gives `rt::lights` what changed since its versions.
- **When it is built.** On the CPU, when the SET of lights changed: a light added, a light let go, one moved by more than 1 cm, or one whose range grew past the range it was entered with (its
  range at the build times 1.25: the time of day moves the strength and the range slowly). The live gain, the fade and a smaller range change the lights' words only, which are written alone
  (the grid is not touched). The upload is `vkCmdUpdateBuffer`, 64 KB at a time. A thousand lights of 3 to 30 m build in the time the test tells (`build 1000 lights ...` in its output), well
  under a frame; the status line tells the rebuilds and their time. The build is a sort of (cell, light) pairs, not incremental: if a rebuild of a thousand lights ever costs more than a millisecond
  where it matters, entering new lights in place is the next step.
- **No pops.** The window of a light, `(1 - (d / range)^4)^2` (`rt_light_radiance`), is 0 at the range with a slope of 0: no step at the edge. A light that is new (first seen by the camera) fades in
  over `RX_VK_RT_LIGHT_FADE` seconds (0.5), one that goes (the time of day, an area unloaded, a glass a bulb now stands for) fades out the same way and is let go at 0 (the grid is rebuilt then).
- **Status line** (every 600 frames): `vk: rt emitters: the light grid: <n> lights held, <g> in the grid (<a> with a game lamp of their own and <m> merged are not; <f> fading, <o> over the capacity
  <c>), <u> cells of 8.0 m used, the most lights in one cell <x> (a cell holds 24), <v> cells overflowed and dropped <d> entries, table <t> buckets (load <l>, up to <p> probes), <i> indices, buffer
  <b> MB; <r> rebuilds since the last line, <ms> ms in all (the last <ms> ms)`.
- **Switches.** `RX_VK_RT_GRID_CELL` (8 m), `RX_VK_RT_GRID_PER_CELL` (24), `RX_VK_RT_GRID_LIGHTS` (1024: also the most lights held), `RX_VK_RT_LIGHT_FADE` (0.5 s; 0 none).
- **Users.** The grid is what the direct lighting of the final picture ([Lantern lights in the picture](#lantern-lights-in-the-picture)) reads, and a sampled choice among many lights will: a pixel's cell and its lights, whatever the camera does.

## Guide buffers

What a deferred pass needs of a surface, stored by the game's own lit draws beside their colour: the **shading normal** (world space, the normal map in it), the **roughness**, the **diffuse albedo** and **F0**, the specular
reflectance at normal incidence. The first consumer is the lantern lights' deferred way ([Lantern lights in the picture](#lantern-lights-in-the-picture)); a denoiser of our own and DLSS Ray Reconstruction, which take these
images as they are, come later (`work/rt/research/design-guide-buffers.md` has the study, section 1 the table of what each consumer takes). The code is `gpu/vk/vk_rt_guides.cpp` (`vk_rt_guides.h`), the patch
`rt_guide_spirv.h`, the rules without Vulkan `rt_guide_policy.h`, the views' shader `shaders/rt_guide_view.comp` (made by `shaders/rt_guide_build.sh`, a header of ours, none of #727's),
`tests/test_rt_guides.py`, `gpu/vk/tests/rt_guide_spirv_test.cpp`.

- **What is stored, and why that way.** Three storage images of the scene's size in the general layout: **normal** RGBA16F (rgb the unit shading normal, a the linear roughness: Ray Reconstruction takes a world-space normal in RGB16F with
  the roughness in its alpha as it is, and NRD's packing is a pass from it), **albedo** RGBA8 UNORM (rgb, no sRGB view; a 1), **specular** RGBA8 UNORM (rgb F0, a a flags byte over 255). Specular albedo (F0 times the environment BRDF's scale
  and bias, what Ray Reconstruction wants) is not stored: it is a function of F0, the roughness and N.V, which a consumer has (`rt_guide_policy.h specular_albedo`). Depth and motion vectors are the temporal chain's and the scene's depth, not
  written here. The flags (`rt_guide_policy.h`): 1 the normal and roughness were written, 2 the albedo was, 4 F0 is the constant 0.04, 16 F0 is a material's, read out of the program (`lerp(0.04, colour, metal)`), 8 the albedo's (or the
  material F0's) channels are in the program's own order and not proven to be red, green, blue by the sun's colour words; neither 4 nor 16: a material's F0 the patch did not find, 0.04 written, so approximate. **Flags 0 is "no guide"**:
  every pixel no patched program writes. The images are cleared to 0 at the first patched lit draw into the scene of each frame, so nothing is the frame before's.
- **Where each value is in a lit program** (read from the translated SPIR-V of the world's, the characters', the mesh-shader and the water's programs; [Global illumination](#global-illumination) and [Reflections](#reflections) have the rest of the
  program's end): the albedo is the loop-invariant factor of the lighting loop's three diffuse accumulators (`acc_c += (A_c * s) * (L_c * m) * (w / pi)`; `rt_roles_spirv.h`'s finder, without lifting it into a recipe), the normal the direction operand of the diffuse
  environment lookup (`textureLod(cube, (n.x, n.y, -n.z) / max|n|, L[388])`, turned back to the world by x, y, -z and made unit length), the roughness the other factor of the specular lookup's level (`roughness * L[388]`; the game's GGX takes
  `alpha = roughness^2`, read in the world program's text), F0 the constant 0.04 where the environment BRDF is `fma(x, 0.04, y)` (the reflection patch's own test of it) and, where three `fma(metal, colour - 0.04, 0.04)` stand, those three.
- **The way out** is a SPIR-V patch of the family of the GI, reflection and lamp patches, made where a program's module is made (`vk_progcache.cpp`, after the other three: a module can carry all four): three `OpImageWrite`s right after the later of the
  two environment lookups, at the pixel's own place (`gl_FragCoord`, held inside the image's size), the module given early fragment tests (the lit draws test EQUAL against the depth pre-pass and write no depth, `vk_draw.cpp`; so only the fragment
  that is drawn stores) and the three images in a descriptor set of its own, the one after the sets the other parts take (`ensure_layout`, one line). The patch needs every value defined where the store is (a definition in a block that dominates it,
  or before it in the same block: the blocks' dominators are `rt_roles_lift.h`'s), checked for each place; a module that cannot be given all of it gets what it can (the normal and roughness without the albedo). A module that writes the fragment's depth,
  has no GLSL.std.450, is older than SPIR-V 1.4 or has no specular lookup, or no diffuse one, is left as it is. `tests/test_rt_guides.py` and `rt_guide_spirv_test.cpp` run the patch on modules they make and check each for every operand defined where it
  is used (there is no `spirv-val` on this PC).
- **Why storage images and not extra colour attachments** (the study's option a: colour attachments on the lit draws). Targets (`vk_draw.cpp`) are the game's own textures: a pass's identity, its barriers, the pipeline key, the prepared pipelines on disk, the
  clears and the temporal chain's copies all count `at.n` of them, in some sixty places, and a draw into the scene with extra attachments needs a write mask of 0 on all of them for every program that is not patched; the prepared pipelines of an existing cache
  would all miss. A descriptor set is what GI, the reflections and the lamp shadows already use, and the reflections' debug build already stores into an image from the lit programs. The costs the other way: the stores are not ordered by the rasterizer
  (two coplanar surfaces may race; the early tests make the common case right), a draw that blends (water, glass, translucents) must not store, and early tests change what a lit program's discard does where its draw also writes depth (none of the lit
  draws in a scene; the same programs draw the sky's cube and the reflections' kept picture into other targets, where they bind the scratch set below and the tests could only matter if they wrote depth: not checked in the game).
- **The frame.** At the first patched lit draw into the scene's colour (the target most such draws of the frame before went into, as the lamp shadows find it): the pass is ended, the images made for the scene's size if they are not (a resize makes new ones and
  lets the old go 8 frames on), cleared, a barrier. From there a patched draw into the scene that does not blend binds the images; any other draw of a patched program binds a **scratch set** of three images of one texel, whose stores land in the one texel nobody reads.
  With the guides off nothing is patched, no set is made and every hook is one load: the pipelines are the ones they were.
- **Switch**: `RX_VK_RT_GUIDES=<0|1>`. Unset, on when a consumer wants them: the lantern lights' deferred way (`RX_VK_RT_DI_WAY` is not `inject`) with bit 32; with `1`, any `RX_VK_RT` bit makes them and the views show them. Read once (the modules are
  patched when they are made). A device with no stores from fragment shaders, or too few bound descriptor sets (a program with all four parts' sets and ours needs 5; the limit is 4 at least and 32 on every desktop driver), leaves its programs as they are
  and says so once.
- **The first start.** The guides change the module of every lit program, so **all the lit pipelines are made again**. The pipeline cache is keyed by the shader's own code (the driver's, content-addressed; the in-process key
  `pipeline_key` has no part in it, and the guides are read once, so a run never has both), the program cache keeps the translator's output unpatched and the patch is made as a module is made, and the module identifiers
  (`longshot_module_ids.bin`) are for compute programs only: patched and unpatched modules never mix, and switching `RX_VK_RT_GUIDES` back and forth makes each set of pipelines once. On the first start with the guides, with the default
  pipeline loading, a lit object is drawn only when its pipeline is ready: **for about a minute the picture has holes where the game's sky shows through, which fill in** (the log says so once: `vk: rt guides: the guides change the module of every lit
  program ...`); `RX_VK_LOAD=start` prepares them before the title instead (a long "Preparing shaders", as for GI).
- **Views**: **Normal** (x, y, z times 0.5 plus 0.5), **Normal-map detail** (the angle between the shading normal and the geometric normal the depth gives, both turned to the camera: grey, 30 degrees white, `RX_VK_RT_VIEW_DETAIL=<degrees>`: a flat
  wall is black, the brick relief grey, where the normal maps act is bright), **Roughness** (grey), **Albedo**, **F0** (grey times 10: 0.04 shows 0.4), **Guide coverage**: sky dark grey, a surface with **no guide magenta**, normal and roughness only (no albedo found) yellow,
  everything green, with the albedo's channel order a guess cyan, a material's F0 read out blue, a material's F0 not found purple. A pixel with no guide is black in the others. They are pictures of our pass, written over the scene's colour right after the fog's
  composite like the other views of ours ([Viewing one part](#viewing-one-part)); `RX_VK_RT_VIEW=normal|normaldetail|roughness|albedo|f0|guides` starts one for a run with no keyboard; they are skipped unless the guides are on. **Why they were pale**: the picture is written into the scene's linear colour
  and the game exposes, tone maps and encodes it for the display afterwards, which lifts a value (a normal's 0.5 grey comes out about 0.73): every value is now raised to `RX_VK_RT_VIEW_GAMMA` (2.2; 1 writes it as before) first, so what is shown is
  close to the value; the auto exposure still scales a whole picture, and the debug gain (`RX_VK_RT_DEBUG_GAIN`, 1) is not what whitened it.
- **Status line**, every 600 frames: `vk: rt guides: on, <w>x<h>; programs: <n> modules read, <f> with every guide (<g> of them with the albedo's channel order a guess, <m> with a material's F0), <s> with the normal and roughness only, <u> with none (<why,
  by reason>); a frame: <a> lit draws with the guides, <b> with the no-guide set (blended, or into another target), <c> lit draws of a program the other parts patched that has none`. The first patch of a run logs a line too, then every 4000.
- **Coverage over the program cache** (`work/rt/research/guides-notebook.md`; the census tool is a scratch one, not in the tree: of the 56,105 records' 46,412 fragment stages, **22,037 are patched** and 24,375 are not (23,348 have no specular lookup:
  they are not lit programs; 848 have no diffuse lookup; 142 write the depth; 37 have no GLSL.std.450). Of the 22,037: **18,665 get every guide** (albedo, normal, roughness, F0), 3,372 the normal and roughness only (2,787 have no lighting loop, 384 no
  accumulator triple of the diffuse shape, 131 no accumulators, 70 an albedo not defined where the store is). F0: 11,951 the constant 0.04, 3,484 a material's read out, 6,602 a material's not found (0.04 written, flag). The albedo's channel order is a
  guess in 4,562 of the 18,665 (the sun's colour words do not prove it: the roles census had 28 %). The lit programs by the roles census are 23,977 stages: 18,665 of them (77.8 %) have every guide. Per draw, not per program, nothing is measured:
  it needs a run.
- **Programs with no cube lookup** (the census, `work/rt/research/guides-notebook.md`): 3,371 lit stages with the accumulator triple and 1,708 with a loop and none (the toon / ramp families) have no cube lookup, so no guide. Their normal is in the loop only as
  loop-invariant factors of the cosines' dot products, in no order the program fixes (the terms of `n.x l.x + n.y l.y + n.z l.z` come in any order, and the sign is not told), so a normal read from them would be a guess: they are not patched, and the
  lantern lights' deferred pass lights their pixels by its [fallback](#lantern-lights-in-the-picture). The Market's characters are mostly **not** among them: the character programs `b41334d638259d9e` (all guides) and `0842c9c7a2ea271a` (everything, F0 not found) are patched, the run's pixel count had none without a guide while they filled a tenth of the picture, and the coverage view shows them
  purple, "everything, F0 a material's not found", which the game's tone mapping makes look pink; the lit pass's status line counts them with a guide).
- **Open**: the order of the stores against the colour (above); the material F0 of the programs whose fma has another shape; the albedo of the toon-ramp characters (the colour is applied inside the loop: no albedo, the normal and roughness stored);
  translucents, water and particles blend and write no guides (they would be Ray Reconstruction's transparency layer); mesh-shader draws and the characters were not looked at in a run; the stores' cost in a lit draw is not measured.

## Lantern lights in the picture

`RX_VK_RT` bit **32** (the Graphics tab's **Ray-traced lantern lights** row, after Ray-traced lamp shadows, with the AO row's kind of steps: **Off, Low, Medium, High, Ultra**; Off and on is read once, at the start, the step every frame, so stepping between Low and Ultra applies at once; Low half size and cut 0.10, Medium half size and cut 0.05, High full size and cut 0.05, Ultra full size and every light traced (cut 0, floor 0), the floor 0.005 for the first three; with `RX_VK_RT` given and the row Off the step is High; the steps are the deferred way's, the injected way stays at half size; a saved `1` from before the steps reads as Low; `RX_VK_RT_DI_SIZE`, `RX_VK_RT_DI_CUT`, `RX_VK_RT_DI_FLOOR` and the control file's `disize=`, `dicut=`, `difloor=` go over the row's step while they are set; `RX_VK_RT=32` is the lights alone, `=36` with global illumination) puts the lights we make ([Emitter lights](#emitter-lights): the lanterns' bulbs, glass and
window panes, in the [light grid](#light-grid)) into the picture the player sees, as direct light with a traced shadow each: a diffuse term, and in the deferred way a specular highlight. The code is `gpu/vk/vk_rt_di.cpp` (`vk_rt_di.h`; the way, the control file,
the status line, the injected way), `vk_rt_di_def.cpp` (the deferred way), the rules without Vulkan `rt_di_policy.h`, the shaders `shaders/rt_di.comp` and `rt_di_up.comp` (the injected way; made by `shaders/rt_di_build.sh`) and `rt_di_def.comp`
and `rt_di_def_up.comp` (the deferred; `shaders/rt_di_def_build.sh`; headers of ours, none of #727's touched), `tests/test_rt_di.py`. The **Lamps (DI)** view stays as it is, and is how to see the lights alone.

**Two ways, never both.** The way is chosen once a frame (`rt_di_policy.h way_of`): the control file's `diway=` over `RX_VK_RT_DI_WAY` over the [guides](#guide-buffers) being on. Where the way is the deferred one the injected pass does not run, and the
other way round; what the injected way left in global illumination's added image is cleared when the way changes while the game runs.
- **Deferred** (`RX_VK_RT_DI_WAY=deferred`, and the default whenever the guides are on, i.e. unless `RX_VK_RT_DI_WAY=inject` or `RX_VK_RT_GUIDES=0`): a compute pass **after the lit draws**, at the fog's composite of the world (`1a7482c0ec9991ea`: where global
  illumination's `RX_VK_RT_GI_WAY=composite` adds to the colour; the scene's colour before the game's fog, exposure and post-processing), and before global illumination keeps the lit colour for its next frame's rays, so the light bounces as the injected way's does. For
  every pixel **with a guide** it walks the lights of the grid cell the pixel's world position is in, traces the injected way's own shadow ray for each, and adds to the scene's HDR colour
  `kInjectScale * ( albedo * sum(incident * N.L / pi * vis) + spec * sum(incident * lobe * vis) )` with the guide's normal, roughness and F0. A pixel without a guide gets **nothing**. It needs no global illumination: **bit 32 needs bit 4 only in the injected way**,
  so `RX_VK_RT=32` alone is on where the deferred way is possible (the guides not switched off, the way not asked to be `inject`), and the Graphics tab's row no longer needs the global illumination row.
- **Injected** (`RX_VK_RT_DI_WAY=inject`; the only way without the guides): the lights are added to the term global illumination hands the lit programs, as before ([The injected way](#the-injected-way)): the depth's flat normal, no highlight, only the lit
  programs with the hemisphere ambient (about half), and bit 4.

The two terms of the deferred way:
- **Diffuse**: `albedo * (colour * attenuation) * (N.L / pi) * vis * pi`, N the guide's shading normal, the sum over the cell's lights, `vis` the shadow ray. **The calibration is the injected way's**: `rt_light_radiance` times `kInjectScale` (pi: the Lamps view's units, the
  derivation in `rt_di_policy.h` and `work/rt/research/di-notebook.md`) is added to the lit programs' ambient, which they multiply with the albedo and nothing else, so on a surface both ways serve, with the same normal, the same lights and the same gain, the deferred
  diffuse equals the injected term (`rt_di_policy.h deferred_diffuse == lit`, checked by `tests/test_rt_di.cpp`). The live gain (**Ray tracing: lantern light**, F5 / F6, x0.328 at the start) is in the lights' colours, so it scales both terms.
- **Specular**: the game's own lamp specular, read in the world program's text (`work/rt/shaders/1a8719e2daaab273`; `lit-shader-lamps.md` Q2): `colour * attenuation * F * D * Vis * N.L`, `F` Schlick's with the game's exponent `0.04 + 0.96 * 2^((-5.55473 v.h - 6.98316) v.h)`
  generalised to the guide's F0, `D` the GGX with `alpha = roughness^2` and its 1 / pi, `Vis` the Schlick-GGX of the game, `k = (roughness + 1)^2 / 8`, with the 1 / 4 (`rt_di_policy.h fresnel, ggx, visibility, lobe`: the C++ the shader repeats). A lantern is a
  sphere or a pane, not a point: its **angular size widens the lobe** as Karis' sphere light does (Real Shading in UE4, 2013: `alpha' = saturate(alpha + radius / (3 distance))`, the lobe's energy kept by `(alpha / alpha')^2`; the constant is from memory of the paper and
  not checked against it; the radius is the sphere's, or `sqrt(area / pi)` of a pane). **Its scale is the diffuse term's pi** (`rt_di_policy.h deferred_specular`): the game's lamps give the diffuse with 1 / pi of what the injected way adds, and the specular as it is, so
  taking pi on both keeps the game's ratio of the two; the calibration of the diffuse term is the owner's, by eye, and the highlight's is that ratio. `RX_VK_RT_DI_SPECULAR=<x>` (1) sets the **Highlights** look row ([Look settings](#look-settings)), which is where the strength lives, for the run, and `dispec=<x>` in the control file, while it is set, is over the row; both scale the highlights alone, so they can be judged apart (0: none).
  No Fresnel-weighted diffuse, no multiple scattering, no specular occlusion; the highlight is not in the Lamps view.

- **Which lights trace: a relative cut and a floor** (`rt_di_policy.h`, `shaders/rt_di_def.comp`; the deferred way only, the injected pass is as it was). The pass's time follows the grid (a cell holds up to 24 lights, and a pixel traced one ray each):
  at the Market's door at night, 1,431 cells and 16,133 indices took 4.6 to 6 ms at 1707 x 960 against 1.1 ms at 1280 x 720 with 892 cells. So for a pixel every light of its cell first gets a weight with no ray, the luminance of what it would add
  unshadowed (`albedo * diffuse + highlights * specular`, the fallback pixel's albedo its mid reflectance, no highlight), and only the lights with a weight of at least **`cut` times the sum of the weights** trace a shadow ray, and the heaviest one always.
  The lights left out are added times the **weighted mean visibility of the traced ones** (`sum(w vis) / sum(w)` over them), so a pixel in the shadow of its main lights takes no light leaked from the small ones. `cut = 0` is the picture before this
  (every light traced, nothing scaled). No ray's set-up is made for a light that is cut (measured on the GPU at the Market's door: about 0.8 ms for each ray a pixel and 1.3 ms for walking 24 lights once). A **floor** also, at both sizes (the half-size pass reads the scene's colour read-only at binding 11, the texel's own pixel; a floored texel writes zero terms but keeps its normal and depth, so the upsample takes it as a texel with no light, weighted as any other by its plane, and not as a hole filled from its neighbours; at the edge of a lit region its pixels blend its zero with the lit texels': a soft edge, not a cut one): when the whole
  unshadowed sum times the scale is under **`floor` times the luminance of the pixel's own colour** the pixel takes nothing and traces nothing (`floor = 0` never). **`RX_VK_RT_DI_CUT=<0..0.25>`** and **`RX_VK_RT_DI_FLOOR=<0..0.1>`** at the start (unset: the row's step),
  **`dicut=`** and **`difloor=`** in the control file while the game runs. They travel to the shader in the pass's `div` push constant, whose bits 24..31 hold the cut's code and 10..15 the floor's (a code squared times the most: `cut = (code / 255)^2 * 0.25`,
  `floor = (code / 63)^2 * 0.1`, so 0 is exactly 0). The status line says `N.N lights a lit pixel, M.M rays traced a lit pixel (K lit pixels, F taken by the floor)`, counted by the pass (a few frames old, as its pixel counts are); a lit pixel is one whose cell holds a light.
  One full walk, then only the lights that trace: the first loop works each light's terms out once, keeps its weight (one small array) and adds its unshadowed diffuse and highlight to running totals (the lobe only for a pixel with its own F0 and highlights above 0); the second works out again the terms of a light that traces, traces it and takes its terms off the totals, and what is left (clamped at 0) is the lights not traced. A cell of 24 with a cut that traces three costs 27 evaluations and no large arrays (arrays of every light's terms were slower on the GPU than the second evaluation they saved). At cut 0 nothing is left and the left term is skipped. Lights past the 32 of the local arrays (`RX_VK_RT_GRID_PER_CELL` above 32) trace as they always did.
- **The fallback** (`RX_VK_RT_DI_FALLBACK=0|1`, 1; `difallback=`): a pixel of the surface that has no guide, or no albedo, is not left dark beside a lit wall. It is lit **diffuse only, no highlight**, with the normal the guide has (a normal and roughness
  without the albedo) or else the **normal from the depth** (the injected way's: across each axis the neighbour nearer in depth, turned to the camera), and as albedo **the hue of the pixel's own lit colour** (its luminance taken out, a grey where it is too
  dark to have one) **at a fixed mid reflectance of 0.5** (`RX_VK_RT_DI_MID=<x>`, `dimid=`): what a surface that gave half of its light back looks like. Chosen because the lit colour is what the game made of that surface's albedo and the
  ambient and the lamps, so its hue is the albedo's up to the light's; 0.5 is neither black nor white (a choice, not a measurement). It applies to translucents (water, glass) too: they bind the scratch set and have no guide.
  Half size does the same with the texels' sums and the pixel's own colour. The pixels it lights are counted in the status line.

**Cost.** A pixel with no light in its cell (most of a scene) costs: the depth, two guide texels, the grid's cell look-up (a hash and a few reads), and nothing else (no normal, no albedo, no scene read or write: the store is skipped when the pass added
nothing); a pixel of the sky costs the depth alone. One with lights costs a shadow ray a light, as the injected way's does, at full size instead of half: the deferred pass was measured 5 fps behind the injected way at half size at the Market's door
(42.2 against 47.2 fps). `RX_VK_PASS_TIMING=1` (the same as `RX_VK_GPU_PROFILE=1`) times the pass (`rt di: deferred, the lights on the guides`) in the profile's own report every 600 frames; the profile has no call to read a label back, so the status line
does not repeat it. Half size (`RX_VK_RT_DI_SIZE=half`) is the cheaper way to compare.

**Pass and size.** `rt_di_def.comp` at the **scene's size** by default (`RX_VK_RT_DI_SIZE=full`, `disize=full`: normal maps and highlights are per pixel; it writes the scene's colour, `r11g11b10f` read and written by each pixel's own invocation), or at **half**
size (`RX_VK_RT_DI_SIZE=half`): a half-size texel's sums (the diffuse irradiance, the highlight, and the pixel's plane) and `rt_di_def_up.comp` with global illumination's plane-aware weights, as the injected way's upsample (`rt_di_up.comp`), the diffuse sum
multiplied with each pixel's **own** albedo from the guide at the scene's size, the highlight as the half-size pass found it. The injected way's size stays half unless `RX_VK_RT_DI_SIZE=full`. Three builds of the trace, as the Lamps view's: opacity micromaps, the
cut-outs' baked bits (`RX_VK_RT_ALPHA=1`), plain; the ray's start, stop, mask and cut-out rules are the Lamps picture's (`lamp_visible` is that picture's, line for line, which the test compares). The pass counts the pixels it lit and the pixels of the surface with no guide
(the sky left out) into a host-visible buffer, a slot a frame, read back five frames on. Profile spans (`RX_VK_PASS_TIMING=1`): `rt di: deferred, the lights on the guides`, `rt di: deferred, to the scene's size` (half only).

### The injected way

`rt_di.comp` and `rt_di_up.comp`, as they were (the text below is that way's; bit 4 is what it needs):
- **The way in** is global illumination's. The lit programs take `ambient = max(ambient * scale + added, 0)` and multiply that with the surface's own albedo ([The way in](#the-way-in)); `added` is
  an image of the scene's size that `vk_rt_gi.cpp` fills (`rt_gi_upsample.comp`) and the programs sample. Our term is **added to that image**, by a pass that runs right after GI's upsample and before the first lit draw
  samples it (one hook line in `compute()`, and one that makes the image exist when GI's own `RX_VK_RT_GI_ADD` is 0). So GI's temporal and a-trous filters never see it and never blur its shadows; the lit colour GI keeps for the next
  frame's rays has it in, so the light bounces. Only the lights WE make are in it: the game's own lamps are lit by the game's programs (with our lamp shadows, bit 16), so the pass loops over the grid alone, never the game's list.
- **The pass.** `rt_di.comp` at **half** the scene's size (texel `t` is the scene's texel `2t`, as GI's half-size texels are): the pixel's place in the world and its normal from the scene's depth exactly as the Lamps picture
  makes them, then for each light of the grid cell it is in `rt_light_radiance` times one shadow ray, with the Lamps picture's own start, stop (outside the light's own radius or the bounds of the glass or pane it was made from, plus 0.1 m),
  mask and cut-out rules (the lamp shadows' `LampRules`; three builds as for that picture: plain, OMM, ALPHA with the baked bits). `rt_di_up.comp` takes it to the scene's size with GI's own approach (each of the four texels by its
  bilinear share and by how near the pixel's point lies to that texel's plane, plus a floor of 0.02) and adds it to the added image. At 4K the pass costs the Lamps picture's cost at a quarter of the pixels (about 6 to 8 ms at the Market's
  door with the long ranges, measured for the picture at full size: so roughly 1.5 to 2 ms, plus the upsample, which was not measured). `RX_VK_RT_DI_SIZE=full` computes at the scene's size (no upsample's weights: the texel is the pixel's);
  both passes have profile spans (`rt di: the lights' term`, `rt di: to the scene's size`: `RX_VK_PASS_TIMING=1`).
- **Strength.** `rt_light_radiance` is `colour * attenuation * max(N.L, 0) / pi`, the game's own lamp term before the albedo, and GI's added term is in the same units ("irradiance over pi, before the albedo": `rt_gi_spirv.h`; the rays'
  mean radiance goes in as it is). The game's physics alone would add the sum as it is (a factor 1). The Lamps picture shows **pi** times the sum into the scene's colour over a white surface (a pixel of 1.0 is a lamp's colour at full
  attenuation straight on). The term is calibrated to that picture: it is **pi times the sum** (`rt_di_policy.h kInjectScale`), so a white, fully diffuse surface (albedo 1) has in the final picture, before the game's exposure,
  what the Lamps picture shows for the same lights and gain; a surface of albedo a has a times it, and the game's own lamps would give 1 / pi of it (the lantern light gain, x0.328 at the start, was chosen by eye in the final picture, not in this one: x0.0859 was chosen here).
  The live look settings of the lights ([Look settings](#look-settings): the lantern and window light, the warmth, the reach) are in the lights' colours and ranges, so they act on this term at once, as they do on the picture.
- **What this way lacks.** No normal maps (the normal is the depth buffer's, as in the Lamps picture), no specular, no sphere's horizon term; the shadow ray goes to the light's centre (hard shadows). Only the lit
  programs GI patches take it: those with the hemisphere ambient (about half of all), which is why the deferred way exists. **Double counting is not solved** in either way: the game's own baked glow around a lantern (its warm ambient, its bulb's halo) is still there under the new light.
  A pixel whose depth does not agree with the structure's (leaf edges) is lit or shadowed by the structure's geometry.

### Switches and the control file

- `RX_VK_RT_DI_WAY=<inject|deferred>` (unset: deferred when the guides are on), `RX_VK_RT_DI_SIZE=<half|full>` (the deferred way's full, the injected way's half), `RX_VK_RT_DI_SPECULAR=<x>` (1, the highlights' strength, 0 to 16), `RX_VK_RT_DI_FALLBACK=<0|1>` (1) and `RX_VK_RT_DI_MID=<x>` (0.5), `RX_VK_RT_VIEW_GAMMA=<x>` (2.2) and `RX_VK_RT_VIEW_DETAIL=<degrees>` (30) of the guide views, `RX_VK_RT_GUIDES=<0|1>` ([Guide buffers](#guide-buffers)).
- In the lamp shadows' control file (`RX_VK_RT_LAMPS_CTL`, read once a frame, the other words are theirs): **`di=0|1`** turns the term off or on while the game runs (for pictures with and without in one run), **`diway=auto|inject|deferred`**, **`difallback=0|1`** and `dimid=<x>` change the way (the injected way
  needs bit 4: without it the term is not added and the status line says why), `disize=half|full` the size, `dispec=<x>` the highlights. With the **Ray tracing: show** row Off (F8) the term is not added in either way. With `di=0` the pass does not run (and, where GI's own
  added strength is 0, the injected way's image is cleared once). `vk: rt di: switches now: ...` is logged at each change.
- **Status line**, every 600 frames: `vk: rt di: on, deferred way, full size (2560x1440), 4 lights in the grid, highlights x1.00; the term was added this frame; 598 of 600 frames since the last line had it; 1234567 pixels with every guide, 4321 lit by the fallback (no guide, or no albedo: ...), 89 with none and not lit (the sky left out)`, or `the term was
  not added this frame (<why>)`: switched off (`di=0`), global illumination made no frame (the injected way), no fog composite into the scene (the deferred), no guide buffers this frame, no lights in the grid, no top level, a pipeline or image not made, the cut-outs' bits not
  baked yet. The pixel counts are the pass's own, a few frames old (the sky left out: a pixel counts as lit by the fallback where depth is below 1 and the flags say none or no albedo, and as not lit where the fallback is off). The first frame with the term logs one line with the strength.

### Telling the causes apart: live words for the panes and the day

Two faults were seen in the Market with the lanterns' and windows' lights (2026-11-17): the **sides of beams, window reveals, frames and corner posts lit at full strength while the wall itself stays dark** (the Lamps picture,
and the composed picture), and **lights that still show by day**. The code's reading: a window light is a facade group's centroid with a shadow ray that **stops short of it by the group's bounds** (`quad.y`, 3.8 to 5 m for a merged
facade; `rt_show_lamps.comp` `lamp_visible`, `rt_di_def.comp`, `rt_pt.comp`: `end = len - stop_x`, and where that is not past the start offset the function returns visibility 1 and **casts no ray**), so every pixel within that distance of
the centroid, on the street side, gets the light unshadowed; the wall is dark because the glass sits in or behind its plane (N.L <= 0), and the faces at right angles to it face the centroid sideways. By day the strong survivors the log shows are
panes of program `7b79f7353d5c033d` (34 lights of colour 23.6, range 30 m, constant day and night), lights out of view that keep their night colour (held for the area, redrawn only when seen), and the absolute floors (`kPaneMin` 0.02,
`kMinColour` 0.05, the cutoff 0.02) that are far under the sun. To tell the causes apart in one start these are **live words** of the lamp shadows' control file (`RX_VK_RT_LAMPS_CTL`, read once a frame by the lights' own code,
`vk_rt_emitters.cpp poll_ctl`, one `vk: rt emitters: live words now: ...` line a change; the other words of the file are the others'). **Every default is today's behaviour, bit for bit.**

| Word | Default | What it does and what its outcome tells |
|---|---|---|
| `panes=centre\|point` | `centre` | `point`: the **Lamps picture** and the **deferred way** send a pane light's shadow ray to a point of one of the group's real panes (the pane's nearest point to the pixel, ended 5 cm in front of its plane, so the wall, a shutter or a beam shadows it and a face that sees no glass gets none), not to the centroid with the group's stop. The light's strength, attenuation and cosines stay the centroid's: only the visibility changes. If the lit beams and reveals go dark, the unshadowed zone was the cause |
| `panelights=0\|1` | `1` (`RX_VK_RT_PANES`) | the panes (windows and flat glowing surfaces) are lights at all; `0` lets the held ones fade out and makes no new ones. If the lit lines go, they are panes; if not, bulbs, glass or the game's lamps |
| `islandgap=<x>` | the environment's (`RX_VK_RT_ISLAND_GAP`, 0.5) | the grouping of a draw's islands (0: no grouping, a light a window); live: the island cache is cleared and the held panes are let go, so those out of view come back only when seen again. Smaller groups have smaller stops, which shows how much the group's size is the cause |
| `relcut=<share>` | `0` (the fixed numbers) | a light is on, and its range is set, by what it gives against **the scene's light now** (the luminance of the sun's colour plus the hemisphere's ambient times the game's ambient scale, read once a frame from the lit programs' light block, `c6[20..22]`, `c6[292..298]`, `c6[272]`: no baked probe is in it), not by 0.02 and 0.05: a light whose colour as the passes get it (the look gain on) has a peak under `share` times it is not entered (it fades out), the others reach as far as they give that much. It never makes a light the fixed rules refused. 0.01 to 0.05 is the range to try; 0, or the light block not found, is today's |
| `keep=<frames>` | not asked (`RX_VK_RT_EMITTER_KEEP`, 0: for the area) | a held light whose draw has not come for that many frames fades out over the next quarter of that and is let go after it. A lantern behind the camera goes dark after it, which is the price. If the day's lights go with it, they were stale night lights |
| `paneflat=<x>` | `0` (the rule's 0.6) | a pane needs `|sum of area-weighted normals| / area` of at least this to be a light (`rt_emitters_policy.h kFlat` is 0.6): `0.95` takes the crumpled or curved surfaces (cloth, bunting: the 7b79f panes are 0.82 to 0.92) and no window (the log's windows are 1.00) |
| `panemax=<L>` | `0` (none) | a pane whose radiance before the gain is above `L` is no light: `5` takes the 23.6 panes of `7b79f` and keeps every window and lantern in the log (windows 0.02 to 2.4, lanterns' bulbs and glass are not panes) |

**What `panes=point` stores and what it costs.** The grid's buffer has a **pane region** after the largest index list (`rt_light_grid.h`; the header's word 7 is its first word, 0 before this): for each light up to `kPatchesMax` (8) **panes**, each
a rectangle in the group's plane as a centre with its area, a half-axis u and a half-axis v (3 vec4, **48 bytes**; **384 bytes a light at most, 393 KB for the grid's 1024 lights**, `rt_light_grid.h buffer_bytes`); an area light's record says
where its panes are in its `cone` words, as bits (the first pane's number, how many). The rectangle is the island's vertices' extent on the plane's basis (up and the normal), its area the island's triangles', so an L-shaped or round pane is a
rectangle that covers more than it. On the CPU an emitter carries them too (40 bytes each, 320 per light, copies included). A group of more than 8 islands keeps the **8 largest by area** and counts the rest (`list=1` says `panes=8(+n not carried)`):
a pixel that sees only the others' glass gets no light from the group. The pane region is written only when the set of lights or their panes changed, never for a colour. **Which pass uses which point**: the Lamps picture and the deferred way have
no accumulation or temporal filter of their own, so they take **the nearest point of the nearest pane** (the same every frame, nothing to flicker); the path mode has an accumulation, so it should take **a random pane by area and a random point of it per
pixel and frame** (`rt_pane_target_sample`, `rt_lights_panes.glsl`). The shader functions the path mode calls are in `shaders/rt_lights_panes.glsl` (a file of its own, so that the shaders that include `rt_lights.glsl` and do not read the grid keep
their headers): `rt_pane_count`, `rt_pane_first`, `rt_pane`, `rt_pane_target_closest(l, P, target)`, `rt_pane_target_sample(l, xi, target)` for the ray's end, and for the day `rt_light_luma`, `rt_light_weight`, `rt_light_traces`,
`rt_light_floored`, `rt_light_left_visibility`: the relative cut and floor of the deferred way (a pixel's lights weighed unshadowed, only the ones that weigh `cut` times the sum traced, the rest times the traced ones' mean visibility, a pixel whose
sum is under `floor` times its own colour taking nothing). Nothing in `rt_pt.comp` calls them yet. The injected way and the game's own lamp shadows have no stop rule of ours to change (the game's list has no pane in it).

**Program `7b79f7353d5c033d`.** `RX_VK_RT_EMITTER_LIST=1` (or `list=1`) now also tells, once for each program that made a light, **how its draw looked the first time** (`vk: rt emitters: program <key>, its draw the first time (<n>): draw <k>
of the frame's scene draws before it: <count> indices (<tris> triangles), <instances> instance(s); blend <on|off> (src dst), depth test <t> write <w>; class <c> dependence <d>, the colour <r g b> (exact | texture taken as 1); the shape: <area> m2, <tris>
triangles, <islands> islands, bounds radius <m>; textures: tex(n): [c<buffer>+<offset> <type> #<texture> n<NVN format> i<image format> v<view format> <w>x<h>x<layers>/<levels> ...]`), and a pane's line says `flat=` and `panes=`. From the code: a lit
program (`rt hit` log: tint `c5[32..34]` 1 / 0.51 / 0.03, a constant 0.214 in `c5[36..38]`), class `pixel/view`, so its colour is folded as an **upper bound** (the rim factor and the texture taken as 1, scaled by the pane share 0.5) from draw words alone, which do not
change with the time of day; shapes of 4 to 28 m2 of 6 to 21 islands with `|sum|/area` 0.82 to 0.92 (crumpled, not a plane) at x -46 to -34 along the Market's street. **Suspected**: cloth (the banners and bunting that hang across the street, whose
translucency or rim term the fold reads as emission of 47). Not known; the list line settles it (a texture of a banner's size, no depth write, instances, the order in the frame). **The rule that would exclude it** is `paneflat=0.95` (it takes
every surface under 0.95, so also a bent or merged window group: the log's windows are all 1.00, but a facade merged across a corner would go) or `panemax=5` (every pane brighter than 5, so a window the game lights very strongly); both default off.

### Emission and openings

The path mode is to use the game's own emissive surfaces instead of stand-in lights (the facts: `work/rt/research/emissive-facts.md`). Two steps are built; they change nothing by default.

**Window glass that lets rays through** (`vk_rt_glass.cpp`, `rt_glass_policy.h`, `tests/test_rt_glass.py`). A window pane is its own draw and its own instance (the temple's glass is: its instance picture shows it apart from its frame), a lit draw that writes depth, instance mask
0x01 or 0x02, so every ray takes it, and the sun cannot come in: the temple by day is black in the path mode. An instance of **mask 0** is taken by no ray (all 8 mask bits are in use, mask 0 needs none), so the sun, the sky ray, the bounce and the specular ray pass it, untinted.
Live words of the lamp shadows' control file (`RX_VK_RT_LAMPS_CTL`, read once a frame by the glass's own code, one `vk: rt glass:` line a change; `RX_VK_RT_GLASSPASS` at the start):
- `glasspass=off|all|camera`, default **`off`** (today). `all`: every instance of a **window program** has mask 0, glowing or not (a window program is one whose flat panes the emitters class as windows: a lit draw whose colour depends on the view, found when
  its panes are looked at, `kWindow` in `rt_emitters_policy.h`, glowing or dimmed by the time of day; a lantern's glass is the emitter's own surface and not one). The decision is by program, so an instance of that program that is not a pane (a curved or a larger part of a mesh)
  goes with it. This is the experiment word for the temple by day. `camera` is the proposal below: it is parsed and acts as `off` until its probe pass is built.
- `glassprog=<hex>[,<hex>...]` (`none` clears): programs that are windows besides those the emitters found, for a program the emitters never classed (the temple's windows: run `list=1` or the census there for its key).
- `glasspick=x,y` (fractions of the picture, 0 to 1; `off` clears), in the same file: the path mode's probe looks at that pixel, finds the instance the eye's ray meets there, adds **the program of the draw that made it** to the glass set (kept apart from `glassprog=`, which a new `glassprog=` line does not drop) and logs `vk: rt glass: glasspick (x, y): instance N, program <hex> (glassprog=<hex>), geometry, mask, triangles`. It takes effect under `glasspass=all`. An instance of mask 0 (glass already passed) is not met by the probe's ray, which takes every other mask.
- **What the probe says it is** (`probepixel=x,y` in the path mode's file; the status line `probe pixel sees:`): the instance's number in the top level, its distance, its instance mask and class (static, skinned, terrain, shadow cascade, late), its material slot, the program key of the draw that made it in the `glassprog=` form, its geometry's hash and its triangles. The eye ray is one extra ray from the eye through the pixel in the trace pass (every mask but 0), and the scene keeps what each instance is made from (`describe_scene_instance`, vk_rt_scene.cpp) only while a probe is on: turning it on places the stored instances again, so the first status can say that the scene does not know it yet. **The guided draw's program is not kept by the guides** (they are image planes of values and flags): `lateprobe` lists unguided draws by program, and the guided ones are told by this line, the instance being the same surface.
- **The casters' census** (`RX_VK_RT_CASTER_CENSUS=1`; no behaviour, vk_rt_casters.cpp, rt_caster_census.h). The top level holds some objects twice for the sun's ray, as the camera's pre-pass draws them and as the game draws them
  into its shadow maps. The census tells how many casters have a camera instance that is the same object, and by what: **the same object block** (the address of the draw's object uniform block, `n.object`: the game's own
  identity of an object, if the shadow passes bind the block the pre-pass binds), **the same world matrix with another geometry** (a level of detail of one model; the identity matrix, a world-space batch, is no object), or
  **none**. Every 600 presents, one frame has every stored row written again (the store's `make_all_urgent`: one frame of 600 costs a full pass of the remembered models) so that all casters are seen, and the log gets
  `vk: rt casters:` lines: for each source (this frame's cascade draws, the cascades' mesh cards, the cascades' solid mesh draws, the static shadow map, remembered camera models) the instances and triangles a frame, how many of
  them are taken by the sun's mask 0x9f (mask 0x80) and how many are blockers (0x40 alone: geometry the camera never drew, which 0x9f does not take), and the shares; then the static shadow map's casters, **placed or not**, split
  into the camera's own geometry at a place the camera has drawn it, the camera's own geometry at another place, and another geometry (a stand-in, another level of detail), each with how many have a material slot and a
  cut-out's records, and how many of the camera's static models (the remembered set) are not in the static shadow map at their place or at all. The path mode's probe (`probepixel=`) adds `probe pixel sees: instance N was
  placed as <source>, last drawn by the camera <n> frames ago; object block ..., world matrix cell (...); camera instances sharing the object block: <n> [program, geometry, triangles, mask] ...; ... sharing the world matrix
  (another geometry): ...`, and **`probe pixel's sun ray`**: two lines, with the shadow rays' mask and without the casters' bit 0x80, listing up to six instances the sun's ray meets in order from the surface point (a ray
  query in the probe's pass for that one pixel, cut-outs as whole triangles; no new pass), each with its distance, mask, program, triangles and what placed it.
- **The swap rule's probe** (`RX_VK_RT_KEPT_SWAP_PROBE=1`, default off; the rule itself is off): the rule is evaluated and for each copy it WOULD let go `vk: rt scene swap probe:` says the copy (key, program, triangles, the vertex stream's bytes, sphere, last drawn, distance
  then) beside what stands where it stood (key, program, triangles, sphere, when its run began, centres' distance, the pairs known), up to 160 lines; nothing is let go. Two faults of the first version are fixed for it: the history of pairs drawn together was capped at 400,000
  and **a pair past the cap is not learnt, which is less protection** (the dense street filled it and 3,000 to 5,900 copies an interval went), now a full history refuses every replacement; and a copy's sphere was made of the whole bound vertex stream, which may hold a batch
  of models (every part then "stood where" every other), now of the vertices of the draw's own indices.
- **Bottom levels over the video memory's bound, and what our parts hold.** The first rule (every idle bottom level freed at 85 %, no new build for kept casters) threw away 19,000 bottom levels in the Market, where the memory sits at 87 to 94 % of what is allowed,
  and the owner lost off-screen casters' shadows: the bottom levels are 300 to 400 MB of 12 GB, so freeing them cannot bring the memory under a bound. Now, every 64 presents, with the store or without it, over `RX_VK_RT_IDLE_FREE_AT` (88 %) only a bottom level **nothing refers to**
  is freed, the oldest first, down to 3 points under: no store slot pins it and no remembered copy, no static shadow map caster, no carried or late draw and no note of the frame names its geometry. A bottom level any of those names is a caster in use: it stays and is
  counted as spared. **No build is ever held back.** The store's own video-memory rule, which lets go of REMEMBERED casters, sat at 85 % and fired constantly (2,960 slots in an interval); it now sits at 93 / 89 % (`RX_VK_RT_VRAM_HIGH`, `_LOW`). `vk: rt memory: ours <n> MB counted
  at our allocation sites, of the driver's <n> of <n> MB in use: the bottom levels <n> MB; the scene's arenas, top level and tables <n> MB; the path mode's images and histories <n> MB; the denoiser ...; idle bottom levels freed ... spared ...` every 600 presents: our allocations
  by the file that made them (`create_buffer`, `create_device_buffer` and `create_image` record the `std::source_location` of a `vk_rt_*.cpp` caller; the destroys forget), so a part that grows shows.

  **After a loading screen (`warpfree=0|1`, `RX_VK_RT_WARP_FREE`, default on):** 3 frames (the next pass, every 64 presents) after frames with no scene (a loading screen: the old area's remembered models were let go) every bottom level nothing refers to is freed, whatever the video memory says. A camera jump with no loading screen (a free camera, a cut between two views of one place) is NOT a warp: it arms nothing, and the remembered models stay (`jumpclear=0|1`, `RX_VK_RT_JUMP_CLEAR`, default 0; `jumpclear=1` lets them go at a 30 m jump as #727's rule did). The over-88 % rule frees a bottom level only when it was unused for `RX_VK_RT_IDLE_KEEP` frames (600; the word `idlekeep=<frames>`), and the status line counts the bottom levels built again after our passes freed them (`built again after we freed them`, within 1800 frames: a thrash). The words of ours are read from the path mode's control file (`RX_VK_RT_PT_CTL`, not the scene's `leave.ctl`) and every change is confirmed by `vk: rt kept: the path mode's control file now says: ...`.
  **A swaying draw the camera does not issue (`clothkeep=0|1`, `RX_VK_RT_CLOTH_KEEP=<frames>`, 3600, default on):** its last captured shape stays a caster, placed as it was, and the next capture replaces it (a banner or a tent out of view kept its shadow with `cloth=0` and lost it with the capture on). Counted in the taken-away line.
  **The textures' squeeze line (`vramline=<pct>`, `RX_VK_RT_VRAM_LINE`, 86; 0 the replay's own):** with `RX_VK_RT` on, the count above which the textures give up the excess is 86 % of what the driver allows, not the replay's 97 % (which is 7 points past the 90 % at which a machine is watched, with 3 to 4 GB held that the textures' budget does not count). One marked hook line in vk_texture.cpp; the memory line says the passes the lower line alone asked for and the MB over it.
  **The swaying cloth's capture pipelines of programs fed by an object's own words** are built into the pipeline cache and let go at once (`RX_VK_RT_CLOTH_PREPARE_KEEP_OBJECTS=1` keeps them): a pipeline kept alive is the driver's code in video memory; made again at first sight it is a cache hit.
  **Pipelines (what a session holds):** with `RX_VK_LOAD=start` every noted pipeline (33,091 in the Market's lists) is alive from the start: 2.3 GB outside VMA at a fresh start, 3.5 GB later. `RX_VK_LOAD=create` (the default where the GPU has mesh shaders) builds each into the pipeline cache and lets it go, and makes a program's pipelines when the game makes the program: only those a session uses are alive.
  **Window panes and the pre-pass's solids (`glassintake=0|1`, `preupgrade=0|1`; `RX_VK_RT_GLASS_INTAKE`, `RX_VK_RT_PRE_UPGRADE`, both default on):** camera instances come from draws that write depth and are not blended; a window pane's lit draw writes none, so the glass was an instance only where its depth pre-pass draw (program 2da3572d6933bfd1: constant output, no texture) was taken, and a pre-pass draw that came after the top level was built was carried as class 0x20, which the rays' mask 0x9f skips. A lit draw of a window program is now an ordinary camera instance when the pre-pass has none of that geometry this frame (carried to the next frame when the top level is built, keeping the camera's class). A lit draw that cuts out gives its cut-out to the instances of its geometry the pre-pass made solid. The line `vk: rt scene: window panes: ...` counts both and says how often the pre-pass's instance already stood.
  **Our CPU by part (`vk: rt cpu by part`):** `RX_VK_RT_COST` (default: one frame in 8 timed, so the line costs next to nothing; 1 every frame, 0 none) now prints one line every 600 presents, sorted: the top level and its parts (the notes' loop, the remembered walk, the instances' upload, the unseen swaying draws placed), scene_note_draw, the swaying cloth's note, the emitters, the guides' and the mode's hooks. **The kept class is on by default** (`keptclass=0` turns it off): with it off a kept model carried the caster class 0x80, which the reflection rays (mask 0x17) do not take, so the models a mirror sees and the camera does not drew in and out (the pond, 2026-11-18).
  **Defaults after full6 (2026-11-18; the bar: a default is proved by a test or supported by a run's numbers, the rest is off behind its word):** ON: `keptclass` (the pond: 4,965 kept models carried 0x80 and the mirror took none; the owner: "the pond is better"), `vramline` 86 %, the pressure order with `RX_VK_RT_KEEP_NEAR` (tests/test_rt_inst_bound.cpp: no near caster is given up for memory, the far ones farthest first), `budgetkeep`, `clothkeep` (the banner stands), the swaying cloth's slot pool (tests/test_rt_cloth_keep.cpp). OFF: `warpfree` (528 freed after loading screens, 474 built again, 249 within 1800 frames), `hulls`, `cascut`, `glassintake`, `preupgrade`, `clothkey` (their lines name what they looked at).
  **Compacting the bottom levels (`blascompact=0|1`, `RX_VK_RT_BLAS_COMPACT`, OFF):** a structure made new for a model (no micromap) while the word is on is made and built with ALLOW_COMPACTION; three frames later its compacted size is asked (a query pool of VK_QUERY_TYPE_ACCELERATION_STRUCTURE_COMPACTED_SIZE_KHR, 16 a frame, read without waiting); one smaller by 15 % and 32 KB is copied into a structure of that size (vkCmdCopyAccelerationStructureKHR, COMPACT mode, 8 a frame); four frames later it is swapped in, its rows in the instance store are written again and the old structure is destroyed 8 frames on, then the deferred list's 8. A model let go, a rebuild from changed memory, the word switched off or a size that never returns cancel what is pending (rt_blas_compact.h, tests/test_rt_blas_compact.py). The line `vk: rt memory: bottom-level compaction` counts registered, asked, copied, compacted, MB saved and each skip's reason. Device facts (play-1118-182305): `acceleration structures 1, ray queries 1`, no micromaps.
  **The sun-ray probe names the blocker:** each list has five different instances at most, each once with how often the ray met it, its first distance, its program and its geometry; and words 11 and 12 hold the sun's own ray run as the pass tests it (the cut-outs' baked bits, holes passed): `THE SUN'S OWN RAY ... IS STOPPED by #n` or `reaches the sky`. A hull candidate line carries the draw's colour write mask.
  **full7 (2026-11-18):** `clothkey` is ON by default now (by place alone: 945, then 2,266 piece swaps a line and the tent vanished out of view; by shape: 0 swaps and "tent works"; tests/test_rt_cloth_keep.py holds the swap case). The hull rule's candidate had to be stricter: its 1,626 "hulls" were placements (one a frame), mostly a model's first frames (its lit draw and slot come after its pre-pass) and flat-coloured models (slot 0 for good); a hull is now a constant-output draw (no texture, no discard, no attribute and no constant buffer read) of a geometry no lit draw ever drew in 30 frames, and the status line counts the different geometries. `roomrule=1` (off): the textures' squeeze waits "while VMA's blocks hold an eighth of the allowance free", and in this mode most of that free space is our buffers' (the Market: 1,822 MB free of 12,938 allowed, 1,617 the line, textures 3,423 MB against a budget of 2,840: "room in the blocks: not squeezed"); the word counts the image pools' free space alone. The line `vk: rt memory: the scene's N MB by part` names each part of the scene's number.
  **The swaying cloth's mesh slots:** a mesh slot (1,024 in all) was taken once for each entry and never given back, so every cloth piece of a session (the trees' far LODs of the Hyrule Field, the banners of three areas) used one for good, and in the Market a new tent piece found none ("52 draws taken, 41 in the top level"). Entries now give their slot back when unseen for `RX_VK_RT_CLOTH_KEEP` frames, and with none left the entry captured longest ago gives its up. The line `vk: rt scene: the swaying cloth's captures` says the entries alive, the slots, those given up, the piece swaps under one key and the captures REFUSED for want of a slot (must stay 0). `clothkey=0|1` (`RX_VK_RT_CLOTH_KEY`, default 0) keys an entry also by its index stream's shape: the pieces of a tent stand in one world matrix, and by place alone their entries are told apart by their order in the frame.
  **Hulls and cascade cards (OFF):** `hulls=1` leaves out a plain pre-pass draw (constant output) of a geometry no textured lit draw gave a material slot, whose object block a lit cut-out draw uses (the first version tested the absence of the geometry's material ENTRY, which every draw into the scene's colour creates, the pre-pass's too: it could never match); `cascut=1` makes a cascade's mesh draw whose program cuts out and whose cut was not baked a blocker. Each candidate is told once with its verdict and why (`candidate hull`, `a cascade's mesh draw, program ...`).
  **What holds the driver's number (`vk: rt memory: the driver's N MB = ...`):** the image pools' blocks (textures, render targets, others, each with what is in use), the buffers' blocks (ours counted at our sites, the rest the mirrors, capture buffers and uploads), and what the driver holds outside VMA (the graphics pipelines' code, FSR's own memory, sparse texture chunks), with the pipelines alive and the cloth capture's among them; the precompile line `the driver holds N MB outside VMA's blocks before the notes' pipelines and N after` gives the cost of a pipeline.
  **What took casters away (`vk: rt scene: shadow casters (remembered copies) taken away since the start, by rule and its switch`):** every 600 presents, the remembered copies let go since the start by each rule (the store's age, cap, bottom-level budget, video memory and table bounds, the level-of-detail swap, the game's replacement, the swaying cloth's copies) with the switch of each, and the bottom levels freed that are not casters.
- **Kept copies a level of detail has replaced** (`keptswap=0|1`, the live word of `RX_VK_RT_PT_CTL`; `RX_VK_RT_KEPT_SWAP`; default **off** again: in the all-in build's Market run it let go 400 to 540 copies an interval of the pre-pass's general program (buildings), not a handful of tree levels, and building shadows vanished; **`keptswap=1` turns it on, `keptgone=0` off**; see the analysis in the research note before it is proposed again). The absence rule above is wrong in this game; what tells a swap from culling is
  that something takes the copy's place. A remembered copy A is let go (`rt_kept_swap.h`) when a geometry B (drawn now or itself kept) **stands where A stood** (their sphere centres within 0.35 of the sum of their radii, the radii within a
  factor of 6), B's run of the camera's draws **began within 8 frames of A's last draw**, and **A and B were never drawn in the same frame by the pre-pass while their spheres overlapped** (the pairs are learnt each frame: the parts of one building
  are drawn together, the levels of one tree never are). Both directions follow: walking away, the near model's copies are replaced by the far picture, walking in, the far picture by the near parts (a far picture is replaced by any one of
  several smaller parts in its place); a chain (picture, crown, parts) is replaced link by link. In doubt the copy stays. A culled building and its neighbour are not where each other stood (centres 12 m apart against radii of 8 and 10), a
  part drawn together with the copy once never replaces it. `vk: rt scene: <n> remembered copies let go as replaced by a level of detail ... by program: <key> x<n>, ...` every 600 presents, and the pairs learnt.
- **Kept copies the game has replaced** (`keptgone=0|1`, the live word of `RX_VK_RT_PT_CTL`; `RX_VK_RT_KEPT_GONE`, default **off**: a night run of the Market (4,804 copies let go in 13 intervals) lost real shadow casters, hard-edged moonlight patches on streets that buildings shade, and the tree in the square still cast its billboard. "In view and not drawn" is not "gone": the game culls what is hidden behind a house, and a cascade is fitted to the view, so a caster within its distance and outside its volume is not drawn either. The code is kept for a rule that finds the replacement, not the absence; `RX_VK_RT_KEPT_GONE_FRAMES`, 20). The remembered models (`S.remembered`, kept with or without the instance store) are for what the game still has and the
  camera does not draw now. A level of detail the game swapped out (a tree's 46-triangle far picture, 18 m tall, 2.4 m thin, last drawn by the camera 700 frames ago, class 0x02 beside the near model the game draws now) was kept
  all the same and its silhouette was a solid block in the sun's shadow, back whenever the camera came near again. Only the camera's pre-pass refreshed a copy's "drawn" time. Now a copy is let go (`rt_kept_gone.h`) in two cases. **(1) Proven by the cascades:** a sun cascade has drawn this very geometry key (the cascades draw every caster within their reach each frame, whatever the camera sees), the
  copy is within their reach (the 90th share of the distances of this frame's cascade notes: not known, nothing is proven), and neither the pre-pass nor a cascade has drawn it for 20 frames: the game has replaced it. The camera's view
  does not matter then (a player looking down at a tree's shadow does not see the crown above the picture that casts it: the first version, which wanted the copy wholly in view, let the far picture go only once the camera was tilted up).
  **(2) A geometry no cascade draws** (remembered from the camera alone): as before, only when its sphere lies wholly in the camera's view volume, nearer than the distance it was last drawn at (a little over) and within the reach, with
  no pass having drawn it for 20 frames. A copy at a place where the static shadow map also holds a caster (`static_keys`) is **spared** in case (2) and counted: its shadow is the shadow map's. A caster only the static
  shadow map ever drew is not in the remembered set at all (a copy there needs a pre-pass note of the camera), so the rule never touches those shells. A model behind the camera, off screen or beyond the reach is not judged in case (2), the
  preload set's included. Levels of detail are not recognised directly: the parts of one model (walls, roof, windows) share its matrix and object block as the levels of one tree do, so a twin by matrix or block would drop a part that is only culled.
  `vk: rt scene: <n> remembered copies let go as replaced by the
  game ... by program: <key> x<n>, ...` every 600 presents.
- **A blind cloth scan shows, and heals.** The cloth capture knows a swaying program from the SPIR-V of the programs translated in this run and from one read of the program cache. A run that started with an empty cache (another translator stamp) saw 1 vertex stage instead of 44,182. A program
  asked of and not read is now read from the cache again, for it alone, every minute while there are any (`<n> programs that had not been read were read from the program cache on a retry`), and is never taken as "not swaying" for want of being read; the cloth line says
  `programs read <n> of the <n> drawn (<n> not read, <n> retries of the cache, <n> read by them)` and `of the draws taken <n> are cut-outs with their baked bits`; the path mode's probe line says `a swaying-cloth draw taken by transform feedback this frame` for a captured instance.
- **The swaying cloth** (`RX_VK_RT_CLOTH=0|1`, the live word `cloth=0|1` of the path mode's file `RX_VK_RT_PT_CTL`; default **on** since 2026-11-17: the owner ran it for three sessions without a fault; the transform-feedback capture was the suspect of the device loss of 2026-11-16, so `cloth=0` is the kill switch; with it off nothing of it runs: no scan, no capturing vertex stage, no render pass ended and opened again). Plants move in the sun's shadow because they are task/mesh draws: the scene captures what the mesh stage
  wrote. The banners, bunting and ropes of the Market are plain vertex draws, taken as known (world = M * position + origin), so their vertex stage's sway was never read and their bottom level stood in its rest shape
  (a run of the Market by day: 53 draws and 56,000 triangles a frame in 13 programs whose vertex stage moves the position by a sine of a uniform-fed value, 38 of the draws in the sun's cascades, 16 in the pre-pass).
  Such a draw is now **taken by transform feedback each frame**, as the Lost Woods' leaves are (`vk_rt_scene.cpp` `xfb_cloth_note`): its program is found by the cloth probe's SPIR-V scan (rt_cloth_scan.h), the draw is recorded once
  more with the vertex stage patched to write its clip positions (rasterizer off), `rt_scene_mesh.comp` unprojects them with the draw's own camera block (view: words 0 to 11 of uniform block 0, projection 28 to 43, as the
  mesh draws' block) and a bottom level of its own is built from them every frame (the plants' every fourth frame is too slow for a swinging banner). The instance is placed by **the same `place()` as the rest shape's note**, carrying that note whole: its class and mask (the cascades' copy 0x80, the pre-pass's 0x01, a cut-out 0x02), material slot (the tinted one too), two-sided flag, cut-out
  (the texture, the alpha reference as the game reads it, `fade=`, `fadeout=`), baked bits and hit record. **A cut-out keeps its cut:** the capture writes the draw's corners in its index order, so triangle t is the same card as the rest shape's
  and the bits baked for the rest shape's triangles are the captured ones' (a first run with the cut dropped made every card whole: a tree's sun shadow one solid shape). A cut-out is taken only where the cut goes with it: bits (not
  micromaps), already made, a reference the game draws something of; else it keeps its rest shape and is counted (`<n> cut-outs left to their rest shape`). **Bounds:** `RX_VK_RT_CLOTH_TRIS` triangles a frame (60,000) and `RX_VK_RT_CLOTH_RANGE` metres (120); the nearest first, the radius
  shrinking as the budget fills (the draws come in the game's order); `RX_VK_RT_CLOTH_PRE=0` leaves the pre-pass's copy in its rest shape (each capture ends the scene's pass and opens it again). A draw that is not taken (the
  capturing vertex stage not made yet, the cap, the distance) keeps its old note, the rest shape. A kept copy of a taken program (the static shadow map's, drawn once at load with the wind of that moment, and the remembered
  one) is not placed any more. It needs `VK_EXT_transform_feedback` (asked for with the falling leaves, whatever `RX_VK_RT_XFB` says). **Watch:** the lines below; `vk: rt cloth: capture on: a frame has <n> draws ... taken` with <n> above 0, the scene status line's `<n> captured by transform feedback, 0 not`, and no `vk: rt scene: no capturing vertex stage for program id` lines mean it works; any `device lost`, `VUID`, `GPU page fault` or `submit ... failed` line, or `not` above 0 for more than a few seconds, means write `cloth=0` (or start with `RX_VK_RT_CLOTH=0`). The log: `vk: rt cloth: capture on: a frame has <n> draws of the swaying cloth taken
  (<n> triangles; pre-pass, cascades), <n> left out for the cap, <n> for the distance, <n> asked and not captured, ...`, every 600 presents.
  **Prepared with the preparation:** a preparation with the capture on in its environment (the default; `RX_VK_RT=72 longshot.exe --prepare-shaders --compile-shaders most`) scans the program cache, makes the capturing vertex stage of each program flagged and builds the capture pipeline of each of its notes beside the note's own (`vk: precompile: the swaying cloth's capture: <n> capturing vertex stages made, <m> capture pipelines built`); play makes the stages at its start the same way (`the capture's stages ready at the start: <n> of the <m> programs flagged`, and in the cloth line), so the first draw does not find them unready. The pipelines are kept by the module's code in the pipeline cache.
  **The scan's classes (`clothscan=0|1`, `RX_VK_RT_CLOTH_SCAN=1`; default 0, the loose scan):** a sine of ANY uniform that reaches the position flags a program: 10,443 of the Market cache's 21,823, of which 6,063 are fed by an object's own words alone (its matrix, a packed rotation) and 4,380 by others; the wind and time words are those of the frame block (index 140 and more: 141, 152, 153, 155, 169, 170 and Link's hair 214, 215: 421 distinct programs). `clothscan=1` takes only the programs a frame word feeds; the cloth line says the draws taken of each kind (`fed by the frame's wind and time words N, by an object's own words alone M`), so a run shows what the loose scan takes that is not the wind. The preparation builds capture pipelines of the frame class without a limit (`RX_VK_RT_CLOTH_PREPARE_MAX` 6000 all in all) and of the other class up to `RX_VK_RT_CLOTH_PREPARE_OBJECTS` (1500). Its start line gave "0 capturing vertex stages made" when the translate hook's scan began first (a preparation always does): it now waits for that scan and makes the stages from it.

- **The cloth probe** (`RX_VK_RT_CLOTH_PROBE=1`; no behaviour; vk_rt_cloth.cpp, rt_cloth_scan.h). The banners, bunting and ropes of the Market stand still in the top level, in a rest shape that is offset from where the game draws
  them. The scene takes an indexed one-instance draw with a position at attribute 0 and an object block as a **known** rule (world = M * position + origin) and never reads its vertex stage, so a wind term in the stage
  or a bone layout the skinned test (`skinned()`: seven attributes, an integer joint attribute 6, a 48-byte-matrix block at binding 3 or 4) did not take is invisible. The probe says which, once: **the vertex stage's SPIR-V** of
  each program translated in this run, and every program of the cache (a thread reads it once), is scanned for a `Sin` or `Cos` in the dataflow of the position output whose argument is fed by a uniform word
  (the block and word are named); and each draw taken as a static model is noted with the program, its triangles, the pass (the pre-pass, a sun cascade, the static shadow map) and whether it carries an **integer attribute
  after the position**. The log has `vk: rt cloth: program <key> (<pass>), <n> triangles: its vertex stage moves the position by a sine of a uniform-fed value (...)` or `... it has an integer attribute <i> ...: the skinned
  test did not take it`, once a program, and every 600 presents `vk: rt cloth: a frame has <n> draws (<n> triangles) whose vertex stage moves the position by a sine ..., and <n> draws placed as static models that carry an
  integer attribute ...`. The path mode's probe line (`probepixel=`) adds, to `probe pixel sees: instance N was ...`, `cloth probe: its vertex stage moves the position by a sine of ...` or `it has a joint attribute the skinned
  test did not take`. The scan is a candidate test (it flags the vegetation's wind too).
- **A kept real model** (`keptclass=0|1`, the live word of the path mode's file `RX_VK_RT_PT_CTL`, read every 30 presents; `RX_VK_RT_KEPTCLASS=1` at the start; default 0). Today a remembered model (the camera drew it for 8 frames and has left it)
  and a static shadow map caster whose geometry the camera has drawn are placed with the caster's mask 0x80 (`kBlocker`, then `kCaster` because their bottom level was `shown`), the same bit as a shadow-only stand-in,
  so a ray with the path mode's `suncards=visible` mask 0x17 loses both. With `keptclass=1`, **in the path-traced mode only** (the older parts do not run then: `path_run_bits`; with the word off or the mode off the masks are exactly
  the old ones), those two kinds carry the camera's class of their own note, `kOpaque` 0x01 or `kCutout` 0x02 (a remembered cut-out kept 0x02 already), and 0x80, 0x40 and 0x08 are left to what only a shadow pass draws: the stand-ins
  and the cascades' cards and solid draws. A cascade's own draw of this frame stays a caster. A change of the word writes every stored row again (`make_all_urgent`, the glass rule's way), so the next frame has the new masks; the
  check mode recomputes the expected rows by the same `place()` and needs nothing. The hit records and the cut-outs' bits are by geometry and region, not by the mask (only the logs name the mask's class). Every 600 presents
  `vk: rt kept: instances now: <n> real and drawn now, <n> real and kept (<n> of them carry the camera class), <n> shadow-only; keptclass <0|1>; the preload set <n> of its cap <n>` counts the instances the scene has
  (triangles too). **Foliage is not covered:** the camera's leaf cards are per-draw bottom levels made each frame and not kept, so a tree behind the camera has only the cascades' cards (0x88): under `suncards=visible` it casts nothing (a proposal is in the research note).
- **The preload set** (`keepall=1|0`; `RX_VK_RT_PRELOAD_MAX=<n>`, 9000). `keepall=1` marks every model now remembered (`frames >= 8`) as the area's: it is **not aged** (`RX_VK_RT_KEEP_AGE`, the bounds' age), **not sent away by the
  distance** (`RX_VK_RT_KEEP_BOUND`), **not counted in the ordinary cap** (`RX_VK_RT_INST_MAX`), has **its own cap** (the oldest over it are let go, down to 95 %), is **let go first for memory** (the bottom levels over their budget, the video
  memory, a table the records hold: the whole set before an ordinary slot, the oldest first), and **survives a camera jump** of more than 30 m (a loading screen still lets everything go: it is another area). `keepall=0` puts them back.
  A model let go for memory is taken out of the set and comes back only by the camera's 8 frames; the capture will mark what it sees by the same call (`preload_mark` in vk_rt_scene_inst.inc). By the Market's last run (8,414
  remembered against the ordinary cap of 9,000): `keepall=1` there marks about 8.4 thousand, under the preload cap (9000) and out of the ordinary one, so the ordinary set starts empty and fills again to its 9000 as the walk goes on:
  up to about 17.4 thousand slots in all, and the bottom levels' budget (1,536 MB in that run) is what decides: the set goes first when it is over 90 %.
- **The instance store** (`RX_VK_RT_PERSIST=1`): a stored row has the instance's bytes, mask included. When the word, the named programs or the set of window programs changes, every row is marked to be written again at its next look (`make_all_urgent`, `rt_inst_policy.h`; before the rows are
  looked at in the same frame, so the rows follow the next frame at the latest); the check mode compares the store's rows with the frame's own, which both come from the one place that sets the mask. A frame's lag in the store is possible on the frame the word changes.
- The status line (every 600 presents): `vk: rt glass: glasspass all; <n> window programs found by the emitters, <m> named; <k> instances had mask 0 on the last frame (<t> in all)`.

**The camera rule (a proposal; its rules are built and tested, its probe pass is not).** A pane must be either passed (an opening: the light behind it is the sky and the sun) or hit (a lit window seen from the street: the glow is the surface). It is an opening only
while the camera is on its **enclosed side**. *Which side is enclosed*, once per pane and cached with its geometry: two rays from the pane's centre, 0.1 m off its plane, along +normal and -normal, each up to 120 m against everything but window glass; each gives the first hit's distance or
infinity. `rt_glass::enclosed_side`: one side open (a miss, or past 120 m) and the other meeting something within 60 m: the near side is enclosed; both meeting something: the nearer, if the other is at least 3 times as far; both open, or both near and alike (a street between houses against a
room behind the glass), or one near side met only past 60 m: **undecided**. *Per frame*: the side of the pane's plane the camera is on (`camera_side`); an opening = decided and the camera on its enclosed side (`is_opening`). So inside the temple its windows are openings; in the Market's street
the houses' windows stay lit surfaces (a closed house's wall 3 m behind the glass against a street 10 m across: the house is enclosed, the camera is not on that side); outside the temple at night its windows glow. **Where the rays would be made**: a small compute pass in `scene_tlas`'s recording after the top level
is built (a ray query for each new pane, one dispatch of a few dozen invocations; the glass instances' own mask is 0 only when passed, so the probe uses a mask that leaves window programs out) and a host-visible read-back a frame or two later like the emission means; a pane per instance (its centre and
normal from the draw's triangles' area-weighted sum, once, cached by the geometry's key and matrix). Cost: two rays and 32 bytes a pane once, nothing per frame but a dot product a pane. **While a pane is undecided** (no result yet, or `undecided`) it stays opaque, as today. A mask per frame
means the store's rows of window programs are written again when a pane's camera side flips, the same call as above. What can go wrong: a pane that is part of a larger mesh (the decision is the instance's, not the pane's), double-sided glass (the two sides are one instance), a closed house modelled
with a room behind its windows (an opening from inside the room, as it should be), a house with nothing behind its painted window (the probe's near side is the wall: enclosed behind the glass, so seen from the street the window stays a surface).

**The windows' emission records for the path mode (alpha 3).** The path mode measures the glow of a class the scene says glows, from the game's own colour at that slot's pixels (`rt_pt_slots.comp`, the paragraph "Measured emission" above). The scene's part
(`window_emission` in `vk_rt_scene.cpp`, the emitters' `window_state`): for a draw of a **window program** (the emitters' kWindow class: a flat lit pane whose colour depends on the view) its geometry gets **a slot of its own** and the slot's emission record is written
whole, `rgb` = the class's upper bound (the folded colour per channel times 1.25: the fold is an upper bound, which is its right use) and **alpha 3 while the pane is lit now** (the rule that makes it a light today: not dim, by the time of day too), **alpha 0 and rgb 0 when it is off**.
The record is written only on a change of the state or the bound (a tenth) and again every 600 frames, directly (`vkCmdUpdateBuffer` into the materials' emission block). The decision needs the emitters running (the lamp list read: `RX_VK_RT_LIGHTS=1` or bit 32), but not their lights:
`panelights=0` keeps the windows' state (the panes are looked at, no light is made).
- **Withheld, judged per DRAW and per PANE** (`rt_emit_islands.h` gives every island its own flatness; `emitters::window_state` is the draw the scene just noted, on the same thread): a draw's geometry is flagged only when the draw gave window panes and **no lantern's glass**
  (a program such as `0144a95e42e1bfce` draws both a flat 18-triangle pane and the lanterns' glass: its glass draws are not windows), when **at least one of its panes (islands of 0.04 m2 or more) is a plane** (|sum of area-weighted normals| / area at least 0.95: a facade merged round a corner,
  0.86 as a group, holds its planes; cloth that billows holds none), and when its folded colour peaks at 16 or under (7b79f's draws of 47 are not flagged, its sibling `1ab87149dd1694af` neither). A draw that fails turns a geometry it had flagged off. The first withheld draw of a program is logged with
  the numbers (`window draw of program <key> is withheld from the emission records: its most planar pane has |sum|/area ..., its folded colour peaks at ...`) and the status line lists them. A draw of `7b79f7353d5c033d` with a colour of 0.35 and one flat island of 472 triangles passes: that is the owner's look.
- **A slot is per albedo texture**: a wall that shares a window's albedo texture would be measured as glow if the window used the shared slot. So the window never uses it: on the first lit draw while the pane is on, its geometry is given **its own slot** (the same mean job, a new record), and the wall
  keeps the old one; the instance store is told as for any slot change. A window that is first seen when it is off keeps the shared slot until it is on once (its record would be 0 anyway). A geometry without a slot of its own is never flagged; there are 4096 slots.
- **Other classes of ours**: a flat pane of class `solid` (not view-dependent: kPane) and a lantern's glass of class `solid`/`view` (kGlass) are not flagged: the glass of the lanterns that the game gives a record is #727's glow family (alpha 1 or 2), the rest are in no instance I could confirm; bulbs are in none. Only windows are flagged.
- **The glow family** keeps its record: a slot the family owns (`S.emission_owner`) is left alone.
- **Status** (every 600 presents): `vk: rt scene: the glow family's emission records: <n> slots with a record that is not zero now, <z> zeroed (off for 120 frames); by program: <key> x<k> ...` (what #727 wrote while the glow is on: it must not be 0 at night), and `vk: rt scene: the windows' emission records: <n> slots flagged alpha 3 now (glow on), <m> windows' geometries have a slot of their own; by program: <key> x<k> ...; withheld: <key> (<its numbers>); ...`.

**Emissive triangles (data for the path mode to aim rays at)** (`rt_emissive.h`, `shaders/rt_lights_emissive.glsl`, `tests/test_rt_emissive.py`). The path mode takes no light list: a surface that glows adds its emission. At night only 0.5 to 1.3 % of the bounce rays land on a glowing surface,
so a street is lit by almost nothing; **aiming a ray at a point of a real emissive triangle is emission too** (what a light list stood for, made of the surface itself), and it needs nothing there to hit, so a bulb, which is in no instance, is sampled all the same.
- **What is in it.** For every light the grid lists: a pane's or a lantern glass's **real triangles in world space** (the draw's islands, grouped as the lights are, `emit::triangles_of`; outward by the draw's winding; the largest 512 by area, the rest counted), a bulb's **ball** (an 80-triangle icosphere at its
  place and the drawn ball's radius, 5 cm: the lights' own radius is a choice), and a **draw withheld from the emission records (the cloth) has none and is not in the list**. Static draws are read once (the geometry-key cache of islands holds the triangles, shared); a moving one is read again as before (the islands line's
  misses). Flames and sprites are lights only under `flames=1` (see Flames: a proxy of their own, the colour a guess); by default they are not in the list. A light's **slot** is the material slot of its draw's geometry, told by the scene after the draw (`emitters::note_draw_slot`), with whether the slot has an emission record (the glow family's, or a window's own).
- **Where it lives.** In the light grid's buffer, after the pane region, so **no new binding**: with P = the header's word 7 and C = (word 4 - 8) / 20, the region starts at word P + C * 96 (`rt_emissive.h` has the layout: a header, the **slot bits**, a record of 16 words a light in the grid's own numbers, 12 words a triangle). 20,000
  triangles are 0.9 MB with their alias tables; the pool holds 32,768 and counts the rest. Written whole when the set of lights, a slot or a withheld draw changes; a light's colour (the hour moves a bulb's) is patched in its record when it moves by a twentieth, the triangles are not made again.
- **Choosing a triangle: an alias table** (Vose), not a CDF: one number picks an entry, a second takes it or its alias, O(1) and exact, a pdf of area / the light's area; the point inside it is uniform (the square-root mapping), so the pdf of the point is **1 / the light's area** whichever triangle holds it. A CDF is a search for the same thing.
- **What it radiates.** For a record with the flag `HasSlot` the shader reads the slot's emission record or its measured mean (**the same value a hit and the pixel itself use, so the three agree**); a bulb has no slot: **the game's own drawn colour** (the blend's weight in), honest at the hour it is drawn (6.7 by night, 0.16 to 0.2 by day) and stale for a bulb out of view (`keep=`);
  a pane or glass with no record has a **guess**: the folded colour times the pane share (flag `Guess`: an upper bound's half, not a measurement). The record's `emission` words hold the bulb's or the guess's value (the game's units, the lantern gain not in them: the row scales our stand-in lights, not a surface).
- **Sampled directly: the slot bits.** Bit s of the slot bits is set when a light of the list stands on material slot s: **a diffuse bounce that lands on such a surface must not add its emission a second time** (the path agent adds emission at a hit only where the surface is not sampled directly, or the ray was a specular one). The flag lives
  in the region, not in the record's alpha (which is the path agent's 0 to 3) nor in the instance's custom index (its free 12 bits would be read as a slot by every reader that clamps it to 4095: `min(record, 4095u)` in the path mode, the reflections and global illumination). A bulb has no slot and is in no instance, so no hit can double it.
- **The interface** (`rt_lights_emissive.glsl`, included after `rt_lights.glsl` and `rt_lights_panes.glsl`, `RT_GRID_BINDING` defined before: the grid's buffer is the only binding): `uint rt_emissive_lights()`; `RtEmissive rt_emissive(uint light)` (`first`, `count`, `slot`, `flags`, `emission`, `area`, `centre`, `radius`, `normal`, `kind`); `bool rt_emissive_slot_sampled(uint slot)`;
  `bool rt_emissive_sample(uint light, vec4 xi, out vec3 point, out vec3 normal, out float area, out RtEmissive em)`: `xi.x` picks the alias entry, `xi.y` the coin, `xi.zw` the point; the pdf of the point is `1 / area`; `float rt_emissive_target(RtEmissive em, vec3 emission, vec3 P, vec3 N, float cut)`.
  The light's number is the grid's (`rt_grid_light(i)`, the cell's indices): the record has the same number. Shadow ray: from P to `point + normal * 0.05` (a one-sided pane: only if `dot(normal, P - point) > 0`), the lamp shadows' own rules.
- **Choosing an emitter at a receiver without ranges**: the grid still finds the lights near a pixel (cells; **the ranges are a bound for which cells list a light, not a light's reach**). Among a cell's lights, resampled importance sampling by `rt_emissive_target`: the luminance of what the light radiates times its area, over the squared distance to its centre plus its area (the near
  field bounded as the area light is), times the receiver's cosine and, for a one-sided pane, the emitter's; **0 under `cut`**, a share of the scene's light now (the `relcut` idea: the sun's colour plus the hemisphere's ambient, `emitters::relative_cutoff`): a light that gives less is not worth a ray. That is still a heuristic: it ignores occlusion and the light's shape beyond its centre; a
  light tree over the 1,024 emitters would not.
- **A lantern's bulb inside its glass.** The bulb is inside the glass, which is in the top level, so a ray to the ball is blocked by its own lantern. Where the glass was merged into the bulb (`merge_glass`), the bulb row carries the glass's triangles and the **glass stands for the lantern**: the ball is not also listed (it would count the lantern twice). With a record on the glass's slot, the lantern radiates what that record says. **With no record (the `0144a95e` kind) the value is a guess, flagged `Guess|Bulb`**: the bulb's own colour (the game's number for the lantern) times the ball's area over the glass's, at most 1, so the **power is the bulb's** (the ball's area times its colour) and only the spatial spread is the glass's. That is honest in power and a guess in distribution (a lantern's glass is not uniformly bright); it is not a measurement.
- **The cell lists** (header words 8 and 9: where they start, and the count of words; written by `rt_emissive::append_cells`, read by `rt_emissive_cell_count(cell)` and `rt_emissive_cell_light(cell, k)`, in the order of the grid's buckets). The grid's own lists are for the stand-in lights and are long (the Market, by the log: 49,651 indices in 4,202 cells, mean 11.8, 22.8 % of the cells at the cap of 24), too long for a few uniform draws to find the lights that matter. A cell's **emissive list** has only the lights that are **on, have triangles and are not wholly behind a one-sided pane's plane** relative to the cell, **ranked by `power * area / (d^2 + area)`** for the cell's nearest point (a cut under the grid's relative cut drops the rest), **heaviest first, and capped at `kCellMax` = 8**. The cell's list length then runs 0 to 8; the status line's second line gives the cells, the mean, how many were cut and the histogram (`cells with 0..8 lights: ...`), read from the log of a run.
- **Rupees** (a proposal, nothing changed in #727's writer). The path pass ignores #727's "tinted sheen" records (alpha 2) because they made Link's gear glow. A rupee is told from gear at `tinted_sheen` by **program**: the rupee's program (`a5ab9e9efb5f0553` in the Market's log) through the existing `RX_VK_RT_TINT_PROGS` / `material_tint` list; where one program draws both, by **geometry** (a rupee is a small mesh, the gear's skinned and large) with a marked set filled at `tinted_sheen` by one line (`(ours, not #727's: ...)`), the record then written with alpha 2 only for the geometries in the set. Not built: it would touch #727's writer by that one line.
- **Status** (every 600 frames, with the light grid's): `vk: rt emitters: the emissive list (what the path mode aims rays at): <n> lights, <t> triangles, <a> m2 (bulbs ..., panes ..., glass ..., windows ... each with lights, triangles and area); <s> with a material slot, <l> triangles left out past the pool; <k> KB; ...; draws withheld: <program> (<numbers>); ...`.

**Flames (torches, a burning stick: the unlit sprites as emitters)** (`make_flame` in `rt_emitters_policy.h`, `flame_draw` in `vk_rt_emitters.cpp`, `emit::sprite_of`, the tests in `test_rt_emitters.cpp` and `test_rt_emissive.cpp`). In a dungeon the torches are the light, and a flame is a sprite with no surface a ray can hit and no instance in the top level, so until now it lit nothing in the path mode. A flame is made a light of the bulb kind (`flame` set), so the grid, the fades, the live words and the emissive list take it as they take a bulb.
- **Live word.** `flames=0|1|2` in the lamps control file (`RX_VK_RT_LAMPS_CTL`), read every frame: 0 the candidates are counted and not lights, 1 the warm ones, 2 every hue (a blue fire). **The default is 0**: no log has a torch in it (the Market has none; the Deku Tree's `4ce17199eff584d4` and `8832d35d4c4b6df5` are lit meshes with a glow word, not sprites, and the glow family and the emissive list already take them), so what a program is cannot be trusted before one run in front of a torch has shown the candidates. With the word at 0 the first 24 candidates are told in full (`flame candidate n (flames=0, not a light) of program ...`) and the status line counts them by program, so that run needs no change of the word to learn what is found; then `flames=1` is written live.
- **How a flame is told from the rest** (all must hold, each refusal has its verdict in the table): (1) the fragment program is **unlit** (no lighting loop), has a **texture**, reads **no storage block** (that is a particle system's records: counted as refused, and an instanced draw never reaches the hook anyway) and its colour is **not screen-dependent** (a soft particle's depth fade, a distortion: refused); (2) the blend is **additive** (the destination factor one; smoke, dust and decals blend by the inverse of the alpha and darken as much as they add: `flame: not additive`); (3) the draw **tests depth and does not write it** (a world sprite; a HUD or screen sprite has no depth test, an opaque or cut-out draw writes it); (4) the bounds' radius is 3 cm to 0.8 m and the mesh has at most 64 triangles (a spark is under, a halo, a light shaft or a sky card over); (5) with `flames=1` the colour is **warm**: red at least green, blue at most 0.6 of red (a white or blue glow sprite, Navi's, magic: `flame: not warm`); (6) the folded colour times the coverage is not dim (0.05). **Navi and the fairies** are told apart by the blend and hue (their sprites are blue or white), by the fairy's own mesh checks (`shape: the fairy's`) and by the game's lamp of type 100 near them: a flame beside a game lamp is left out as a bulb is, unless the lamps are unused (below). **A spark** is too small and does not last (it is a different mesh key every few frames; a light not drawn for the `keep` frames goes). **Smoke and dust** are not additive. **A glow sprite** (a halo round a lantern) is bigger than 0.8 m or not warm; one that is warm and small is taken, and that is the classification's known doubt: it is a light the size of a flame, which is not wrong in power. What is **not** decided from one draw: animation (a flame's flicker is seen over frames: the status counts how many held flames moved, not how many flicker).
- **Its shape.** A closed **ellipsoid proxy** of the 80-triangle ball, stretched upward: horizontal semi-axis 0.5 and vertical semi-axis 1.0 of the sprite's bounds' radius R (the flame is narrower than its quad and as tall as the quad's half diagonal, an assumption), centred on the bounds' centre, written in the emissive list like a bulb's ball (`Bulb|Guess`). **A flame that moves** is found again by its mesh key and program within 0.75 m of where it was (a burning stick in Link's hand keeps its light and its fade), its proxy is made again when it has moved a centimetre (the grid's own rule for a moved light: the emissive list is written again with the grid, a megabyte at most; the status counts the moves followed). **A torch drawn as several sprites** (flames within 0.4 m of one another) is one light: the strongest stands (colour times R^2), the others' radiance scaled by their area over its own is added to its colour: the power is kept.
- **Its emission and the units.** Every number in the mode is a **radiance in the scene colour's units**, what a lit surface adds to its colour, and the flame's is of the same kind: the drawn colour (the draw words folded, the texture taken as 1: an upper bound) times the blend's weight times a **coverage of 0.3** (the mean of a sprite's texture times its alpha over its quad: **a guess, no texture's mean is read**), then times the proxy's gain `8 R^2 / area(proxy)`: the sprite shows from any side the intensity (radiance times visible area) L * 2 R^2 (a square of half diagonal R), and the proxy of mean projected area `area / 4` is given the radiance that shows the same, so the power a flame sends out is `pi * L * 2 R^2` (scene units times square metres, the status line's `power`). **How exact:** a glass's or a pane's record is the game's own word or a measured mean (exact), a window's record an upper bound of 1.25 (a bound), a bulb's ball the exact drawn colour; **a flame's is a bound times a guess: right to a factor of two or three, and no better until a texture's mean is read** (the coverage is one constant, `kFlameCoverage`, and a torch that looks too dim or too bright in the first run says what it should be). The DI stand-in light the grid also holds for the flame has the bulb's units (an irradiance at the stand-in's radius) and is not what the path mode reads. **The flicker:** the game's colour moves every frame; a held flame takes 0.3 of the way to each frame's colour (about three frames), and the emissive record is patched when it has moved by a twentieth, so the room follows the flicker without a strobe at the game's rate. The denoiser's temporal history (8 frames and more) smooths it further; nothing more is wanted of it, and a room that strobes would be the first run's finding (`kFlameSmooth` is the constant).
- **The game's lamp beside a flame.** By the owner's decision the game's lamps are not used in the path mode, so the has-lamp rule (a bulb within 0.6 m of a game lamp is the lamp's own light and is left out) **must be off for flames there**, or a torch that has a lamp would have no light. `List::flames_beside_lamps` is that switch: the control file's **`flamelamp=1`** sets it, and **`emitters::set_path_mode(true)`** (called by whoever turns the mode on; the path agent's file, not ours) sets it too. With neither the flame is left out beside a lamp as a bulb is, which is right for the lantern light mode where the lamp is used (a flame there would count the torch twice).
- **What a path that looks at the flame sees.** The game's sprite is drawn late over the picture, and the late copy keeps it, so the flame on screen is the game's and nothing more is needed. What the proxy does not give: the flame in a reflection or seen through a bounce (no instance: nothing a ray can hit), the glow sprite's own halo. That is as for the bulbs.
- **Status** (every 600 frames): `vk: rt emitters: flames (flames=<n>, kept beside a game lamp <0|1>): <h> held, <m> of them moved (<f> moves followed), <c> candidates told while off; textured additive world sprites the program refused: <a> with storage blocks (particles), <b> lit, <c> screen-dependent; by program: <key>: <n> (<m> moving) power <P>; ...`, and the table rows `(flame)` with the verdicts above. **What one run in front of a torch must show**: stand a few metres from a wall torch and then hold a burning stick (a Deku stick lit at a torch) with `flames=0`: the log must have `flame candidate` lines for the torch's program with a colour above 1, a radius of 5 to 40 cm, a few triangles, blend dst 1, depth test 1 write 0, and the same mesh key for the stick at different places; the status must have held 0 and no refusals by storage for it (if the fire is a particle system, the line says `with storage blocks` and the flame cannot be taken from the hook). Then `flames=1` live: held 1 for the torch, the stick's `moved` count rising, and the wall beside the torch lit in the picture at the path mode (a picture by the torch with the word 0 and 1 is the comparison). If the candidates are not warm, `flames=2`; if they are too many (a glow sprite taken), the program keys in the line say which.

**The particle route (a torch's fire is a particle system; the first torch run, `play-1117-151952`).** The run in front of a wall torch on a pillar in the Deku Tree, B1, with `flames=2 flamelamp=1`: 0 held, and 3,000 to 5,647 textured additive depth-testing sprite draws in 600 frames (5 to 9 a frame) refused "with storage blocks": the recogniser of `make_flame` takes a draw whose program reads no storage block, and a particle system's does. The status line's "by program: none" is because a refusal is counted and not named.
- **What is known from the code** (`rt_emit_records.h`, `vk_rt_emit.cpp records_note`, `windows-notebook.md`; read from the programs' SPIR-V and from two earlier censuses of the Kakariko village, `kak-village-145937`). The programs of this kind take a particle's state from **a record of 256, 272 or 288 bytes in a storage block**, picked by an **instance table** (16 bytes an instance: the first word is the record's number) in another block, and read **a clock word that every instance reads alike** (the vertex stage culls a particle whose start is negative or in the future, or whose age is over its lifetime). The record has, by the programs read: a 4x3 matrix or a position at +128 (or +16/+32/+48 and +128), a start time (+252), a lifetime (+264, an integer in the game), colour words at +208 and +224; **all of it is in the game's memory and the host reads it** (`memory_read_as_submitted`, at the address the stage's descriptor gives, the same mirror the census of the instanced draws used: values were plausible: clocks of 152.86 s, records of 256 bytes, unused slots filled with `6f6f6f6f`). `rt_emit_records::place_of` gives the place the stage composes from a record for the layouts it knows (the draw's matrix times the position at +128, or the three rows at +16/+32/+48 and the translation in a block).
- **What only a run can tell**: which program the torch's fire is (the particle programs seen are the mist, dust and smoke family, lit; the fire's is another and unread: nothing in any log names it); its layout (the offsets above are the mist's); whether its draw is instanced, one batch of quads picked by the vertex number (the layout map then finds no instance table: `not found: ...`) or an indirect draw; whether the positions are in the world or in the emitter's own frame (a matrix of the draw times a local place: the census prints `place=` only for the layouts `place_of` knows, and the raw words beside it); which words are the start and the lifetime of the fire's particles (a dead particle's slot keeps its old place: a bound of the live ones needs them); whether the fragment stage's own storage blocks (it reads some) hold the colour. **So no positions are decoded for the flame in the first build**: a decode of an unread layout would be a guess.
- **The census** (`rt_flame_census.h`, `census_draw` in `vk_rt_emitters.cpp`, `emit::particle_look`; **off by default**: `flamecensus=1` in the lamps control file, live, or `RX_VK_RT_FLAME_CENSUS=1`). For each program whose draw is blended, tests depth and does not write it and whose vertex or fragment stage reads a storage block (up to 12 programs), once a status interval: `vk: rt emitters: flame census: program <key>: <n> draws in 600 frames (<r> a frame; <i> indexed, <x> indirect), instances <sum> in all and <max> at most, <v> vertices or indices at most; blend src <s> dst <d> (alpha <a> <b>), depth test 1 write 0; fragment <unlit with textures | lit (a lighting loop) | unlit but screen-dependent | without textures | not read yet>; storage blocks: vertex stage <n> (<bytes>), fragment stage <n> (<bytes>); the vertex stage's layout: <table ssbo.. -> records ssbo.. (<stride> B), reads +.. | not found: <why>>; record stride <n>, instance table stride <n>; the folded colour (textures as 1) <r g b> alpha <a>; the first draw's bounds at <x y z> radius <m> m`, then up to four lines `vk: rt emitters: flame census: program <key>: record <k>: instance <i> index <n> +<offset>=(x,y,z,w) ... all:ssbo<k>+<byte>=<the clock> place=<x,y,z> (<how>) words=<the record's words in hex, comma separated>`: the raw words beside the stage's own reading of each field it reads. The first draw of a program in an interval is the one read; the counts are all of the draws. A few lines an interval (at most 12 programs by 5), nothing while the word is 0.
- **What the next torch run must show** (with `flamecensus=1` live; stand where the torch's fire is on screen, then hold a burning stick): the program keys of the fire (the ones whose draws a frame match the 5 to 9; the smoke and dust ones are lit and have a different blend), their blend (additive: dst 1), their instance counts (one batch or many), whether `the vertex stage's layout` is found and the strides, the folded colour (a warm colour above 1), and records whose words change from one interval to the next with a place near the torch (the game's lamp there says where the torch is: 10 game lamps in the room, a lamp within a metre of a record's place **confirms** it; the lamp is never the light). Then the fire's start and lifetime words are named from the raw words and the positions are decoded for that program: that is the next build (one proxy per emitter from the bounds of its live particles).
- **The routes if a layout cannot be read on the CPU, and their cost.** (a) *The CPU decode* above: cheap (a few records a frame, a bound over up to a few hundred particles), needs the layout and the live test of the one program; breaks when a program changes its layout. (b) *The vertex stage's own output*: #727's transform feedback run (`xfb_note`, VK_EXT_transform_feedback) writes the particles' clip-space or world positions from the stage itself, any layout: it costs a second run of the stage and a readback, and it is **off since 11-16: the device was lost in the Market on its first capture of two particle draws**, so it is not a route to turn on without a dump that clears it. (c) *A compute pass of our own over the same storage blocks* (the blocks are bound, the program is known): the bounds of the live particles written to a small buffer the passes read, no CPU readback; needs the layout as much as (a) and a pass. (d) *The picture*: the bright pixels of the sprites in the scene colour with the depth buffer, projected to the world: no layout, but a pass over the screen and a flame out of view is unseen. (e) *The game's lamp as a place* with the colour from the drawn sprite (the program's folded colour): the lamp only confirms where, but where there is no lamp there is no place, and the lamp is not the light, so this is allowed only as a confirmation of (a).

**What the first torch run's census said** (`play-1117-154616`: the Market, then a wall torch in the Deku Tree B1 for about twenty seconds, then a stick lit at it and a few steps; 72 program lines, 54 records). Read for what the programs are, not trusted from their draw counts:
- **The 24-index additive programs are Navi, not the torch.** `2b37a33d189014a8`, `763d007f5cfd92e2`, `402f575872a22079` and the alpha `0948a49a3c3068a8` and `a4a3398ee4462139` decode to **one place in every interval and it is the player's**: it is (-10.08, 80.09, -5.45), (-10.12, 80.06, -5.47), (-10.13, 80.06, -5.46) while the owner stood still, then (-10.61, 80.31, -6.80), (-11.92, 79.88, -6.29), (-16.14, 78.86, -2.36) as he walked, the same for all of them, and `2b37` has it in the Market's first interval too; its record is the same twelve words every time (a mesh's pose). A thing that stands still while Link stands and goes with him is Navi, who is in the picture beside him; the torch is 5.7 m away.
- **The torch is `a2debe06673a442c`** (plus the embers `f3d0fe92d13a5590`): one record (index 0 of a 17,408-byte block of 272-byte records), its matrix the identity with the translation **(-12.875, 80.5, -10.452)** in 10 of the 13 intervals, **the same while Link walked from -10 to -16**, a vec4 at +208 of (0.5, 1.1, 1.0, ...) that reads as the mesh's scale (0.5 wide, 1.1 tall), drawn once a frame with 90 indices (30 triangles: a flame with tongues, not a dot), **alpha-blended** (src alpha, dst one minus src alpha), **unlit**, the fragment stage depending on the screen (a soft particle's depth fade). The embers `f3d0` (288-byte records: a 4x3 matrix at +16 +32 +48 with the translation in the fourth words, a local position at +128) have the translation (-12.87, 80.75, -10.45): a quarter of a metre above the body, 0.65 draws a frame, up to 6 instances.
- **The stick** is most likely `f237d57dcbf8a629` (additive, up to 319 instances a draw, 4-vertex quads, 183,115 instances in 600 frames, records with a 4x3 matrix and a local position at +128, a scale of 4 to 6 cm, translations (-16.35, 79.44, -1.81), (-12.33, 81.18, -5.25), (-13.66, 80.54, -6.10): a trail from where Link lit it to where he stood, the embers of the burning stick left in the world as he moved) and **its fragment program has a lighting loop**: by the analysis it is the world's light on a particle, no emission to take; with the 5 to 6 cm size and the spread of 5 m it is not a flame by the rules below either. **The stick's own flame was not found among the programs of this log** (it may be drawn by a program with no storage block that the first recogniser's rules refused, or by the character's model): the next run, with `flames=0` and the census, tells.
- **The alpha-blended programs with a lighting loop** are lit surfaces and not particles that emit: `6c7aac9866d4e203` (4.1 draws a frame, 234 indices, a 5.77 MB block in the vertex stage, bounds radius 1.9 m at a fixed place, -20.5 82.6 -8.2) and `c97bdb765ceeb128` (219 indices, radius 9.6 m) and `701ae221d88b2908` (6.9 draws a frame, up to 2,814 indices) are meshes read from a large vertex block (skinned or streamed) and blended by alpha: webs, foliage, vines and the like of the Deku Tree. **None of them is the flame**: the flame is lit by nothing, and a mesh of 78 to 940 triangles with a lighting loop is a surface. The flame the owner sees (a tall, bright, detailed shape) is the 30-triangle unlit `a2debe06`, not the 24-index additive sprites (those are Navi's).
- **The verdict that changes** ("not read yet" then "lit" or "unlit but screen-dependent") was the census reading a program once an interval at its first draw, when the program had not been read yet (three programs are read a frame): fixed, the first draw that finds it read is the one told. **`lit (a lighting loop)` for `763d007f5cfd92e2` is right by construction** (the analysis found the loop over the light block in its code) **and says what its colour is**: lit by the world, not a value to take as emission; the program is Navi's glow and not a flame, so nothing is lost.

**The particle flame** (`make_particle_flame`, `emit::particle_places`, `particle_flame_draw`; behind `flames=1|2`, as the others). A blended draw that tests depth and does not write it, whose program reads storage blocks, is read for its live particles (up to 8 instances spread over the draw, the instance table's word read at the layout's offset and stride, the record read from the game's memory, `rt_emit_records::place_of` giving the world place, now also for the layout whose rows hold the translation in their fourth words; a slot the game filled with `6f6f6f6f` or a place beyond 100 km is not live) and is one flame, or why not, by these rules in order (each refusal is a verdict in the table): (1) it blends and tests depth without writing; (2) the program is **unlit** (a lighting loop is the world's light on a particle: smoke, dust, Navi's glow and the stick's embers are refused as `flame: a lit program`); (3) the vertex stage's records were found, and a live particle was read; (4) the live particles lie **within 1.5 m of their centre** (a trail of embers, a dust cloud or footsteps' dust is wider: `flame: spread wider than a flame`); (5) the blend is additive or alpha (src alpha, dst one minus src alpha), the radius 3 cm to 0.8 m and the colour not dim; (6) with `flames=1` the tint is not clearly cold (the hue of a sprite lives in its texture, taken as 1, so a flame's tint is often white: only blue over red by a quarter is refused; `flames=2` takes any); and, where the lights are made, (7) **a system whose place is within 0.5 m of a game lamp of the fairy's type is Navi's** and is left out (`rank`, counted with the lamps): that is the only thing that tells her unlit sprites from a flame, since both are unlit sprites by the same programs' make; the game's lamp list is used only to leave her out and never as a light. A flame's place is the live particles' centre, its radius the spread and **a quarter of the scale the record gives** (the largest component of a vec4 at +192 or +208 between a millimetre and 8: `a2debe06`'s 1.1 gives 0.275 m: a proxy 0.55 m tall and 0.27 m wide), its emission the program's folded colour (**texture and screen factors taken as 1: an upper bound; for `a2debe06` the census prints it**) times the blend's alpha times the coverage 0.3, with the proxy gain, as any flame. **It is re-read every frame**, and a flame that moves is followed by its key (the same program within 0.75 m), so a stick's flame in the hand moves its proxy; sprites of one torch within 0.4 m (the body and the embers) are one light, the power kept. The start and lifetime words of these records were **not** named: the live test is the slot's fill, so a particle that has died and left its old record is read as live until the game overwrites the slot (a torch's flame record never dies; for the sparks it is the cost of the spread rule). The place is the origin of the record's matrix: **whether that is the base of the flame or its middle is not known** (the proxy is centred on it).
- **The particle flame table** (each program of the run, what it is taken for, and the verdict; `tests/test_rt_emitters.cpp` runs these cases): `a2debe06673a442c` the torch's flame body: **taken**; `f3d0fe92d13a5590` the torch's embers: **taken, merged into the body** (0.25 m apart); `0948a49a3c3068a8` Navi's trail (alpha, unlit): passes the rules and is **left out by the fairy's lamp** (rule 7); `402f575872a22079` Navi's sparkle (additive, unlit): the same; `2b37a33d189014a8` and `763d007f5cfd92e2` Navi's body and glow (additive, lit): **refused, lit**; `f237d57dcbf8a629` the stick's embers (additive, lit, 300 instances): **refused, lit** (and spread); `3cc8ae83f4c5331d`, `a06207df05b5b5e4`, `db7cbe0416ecc50e`, `ec2bff89cdff3f69`, `2e1e17eac32c436b`, `469fcd32d37d89c4`, `635d9faa12abe702`, `b95d876ee098254a`, `cc7c03ace7efce30`, `fef96d3bf25ad91a`, `76e3a6b6bae283d4` dust and smoke particles (lit): **refused, lit**; `6c7aac9866d4e203`, `c97bdb765ceeb128`, `701ae221d88b2908`, `9a8d61863f52feb9`, `1447d39ef10cc117`, `6aec94b96e0e8953`, `07d518ebd4e387f6`, `102c370e9debfeff`, `8c59999a4bce342b`, `9f3a6137bee67bb1`: lit alpha meshes: **refused, lit**; `e31ca431fb51e73b`, `a2debe...`'s siblings with two instance tables (`556b81261bcecf9b`, `aa7c900cbdc0e67b`, `fd8eade01ca55d1f`, `b2f09410effd3198`): unlit or not read, **no layout found** (two instance tables: the reader finds one): refused or pending; `8fe5591da551b78a` footsteps' dust (unlit, spread 3.7 m): **refused, spread**; `042fa7fe5b176dc8` (additive, the sparks round Navi and the stick; not read the first time): pending, then as unlit it is within 0.5 m of Navi at its centre and is left out by the fairy's lamp. **What is not settled by the log**: the stick's flame (above), the folded colour of `a2debe06`, and whether the fairy's lamp is within 0.5 m of Navi's system (the lamp is where her light is; the record is her pose): the next run's `flames=1` status tells how many were left out as a fairy's.
- **Status line to look for** (every 600 frames): `vk: rt emitters: flames (flames=1, ...): <n> held, <m> moved ...; by program: a2debe06673a442c: 1 (0 moving) power <P>`, and in the verdict counts `flame: a lit program`, `flame: the live particles are spread wider than a flame`, and the lamps count (`n with a game lamp of their own` in the grid line) for Navi. With `flames=0` the candidates are told in full: `flame candidate n (flames=0, not a light) of program <key>, a particle system: <live> of <read> instances read live, centre x y z, spread, size, folded colour ...`.
- **What the owner must see at the torch with `flames=1`**: one held flame (the body and embers merged) at (-12.875, 80.5..80.75, -10.452) that stays put while he walks; the wall and pillar round it lit in the path mode; no light at Navi (or one, if the fairy's lamp is farther than 0.5 m from her: the count says). **With the stick**: after lighting it, the stick's flame is a held flame that moves with the hand if its program passes the rules (the census says which program it is if it does not: the `flame candidate` lines and the verdict counts in the interval after the stick is lit); if it does not appear, the stick's flame is not a storage particle program or is a lit one, and the line `flame census: program ...` of its program is what to read.

**No false emitters (the independent review `emission-review.md`, F4 and F7).** Link's gear and a few other draws carried a glow-family block that was no glow, and stood as a grey light. Checked against the code (the review's text is of commit 7c63b005): **still held** were the equality of five words that let a block of intensity 1, power 1, colour 1 1 1 and a radius word that was not exactly 1 pass (the radius used and printed was the clamped 0.01..1), the computation of the falloff with the clamped radius (a raw word of 0 or under 0.01 became `1 x 1 / 0.0001 x ...`), the emitters' copy of the family test with no rule at all, the unskinned triangles of a skinned draw read through the object block's matrix (at the actor's origin), and the slot's owner set before a record was written. What a1273c4a changed (alpha 2 ignored, the eye ray's mask) does not touch them. Now (`emission_note`, `emit::glow_family_of`, marked `ours, not #727's` where in #727's file): (1) **a block of intensity 1, power 1, colour 1 1 1 is a default block whatever its radius word**; (2) **a raw radius word of 0.01 or less is no glow**; (3) **the falloff and the scale use the raw radius word**, no clamp; (4) the emitters' family test has the same three rules; (5) **no light comes of a skinned draw** (`emitters::draw` is told by the scene whether the draw is skinned: the hook line's argument; the characters' vertices are in the model's frame, placed by the bones); (6) **the slot's owner is set once a record is written** (a geometry that returns before it, no mask texture or a screen buffer, owns nothing, and the emitters no longer say a record exists that is 0). **The raw words are told once per program**: `vk: rt scene: glow family program <key>: raw words radius r, intensity i, power p, colour j = x y z, mask k`: the five grey records of radius 0.01 the review names (slots 521, 398, 374, 387, 347) are settled by their lines in the next run.

**One emission value a surface (the review's F1, F2, F3).** Checked against the code before acting: **still held** were that a surface had up to four emission values by reader (the pixel's, a hit's, the sampler's, the list's own), the list's own value being `Emitter::colour`, the stand-in light's (a window's folded bound times the share, a glass's `L A / (4 R^2)` which is no radiance, a bulb's drawn colour capped at 100 with the stand-in's radius and the list's ball at the drawn radius: a bulb drawn at 691 radiated 6.9 times too little); that a lantern's glass (class `pixel/view`, a draw refused as a window because it also gave a lantern's glass) had no record; and the measurement's truncation and fallback (the shader's, not changed here). What a1273c4a and 67dfd5bf changed (the measured mean does not age; the bulb row carries the glass's triangles) does not remove them. Now:
- **Every surface the emitters hold has one stored record in the materials' emission rows, a property of the material and not of the camera's view of it**: a window, a glass and a pane each get a slot of their own (a slot is an albedo texture's: a wall that shares it must not glow) and the record `(value, alpha 3)` while the emitters say the surface is on, 0 when it is off (`window_emission`, now for every class, asked right after the draw: `emitters::window_state` is the draw's surface state: a surface light in it, no glow family's). The glow family keeps #727's record `(draw's words x the mean of the mask texture, alpha 1)`. **Which of the two it is, per class**: the glow family: the draw's words times **a texture's mean** (the GPU job's); a window, a glass, a pane: **the fold times the share, an estimate** (the folded colour with the texture and the view factor taken as 1, an upper bound, times `pane_share` 0.5): **no texture's mean is read for these classes in this build**, so alpha 3 is the estimate's mark and the status counts them. The window's view term is gone from the value (the fold is the head-on value), so a window's light no longer changes as the camera turns.
- **A lantern is one emitter**: its glass or card. A glass with a bulb inside it (a held bulb within the glass's bounds and the slack) has the bulb's power in its record: **the bulb's drawn colour, not capped, times the ball's area over the glass's, at most 1** (`emitters pane_draw`), so the pixel, a hit and the sampler agree and no ray has to reach a bulb inside a housing. The list's entry for that lantern is the glass's triangles by the glass's slot (`merge_glass` copies the glass's slot and its record onto the bulb's row); the ball is not also listed. A glass with no record is not in the list.
- **The list has no value of its own**: an entry radiates what its slot's record says, a surface with no record is not in the list (no triangles), and the fallback to the folded colour, the `Guess` flag and the glass's `L A / (4 R^2)` are gone from it (the stand-in light still has its own colour, for the lantern light mode; the list never reads it). The flag bit 4 is now `kEstimate`: the record is an estimate. A **bulb** radiates its drawn colour whole (`Emitter::radiance`: the stand-in's cap of 100 with its grown radius is the stand-in's), a **flame** its estimate with the proxy's gain, flagged `kEstimate`. A window's two layers (the glass and the inner one: two draws a half metre apart) and any two panes or windows of one kind within a quarter of the larger's bounds are one light, the stronger standing (`merge_glass`'s rule, as it was for glass).
- **What an emitter's own pixel shows is a look decision**: it may stay **the game's colour bounded by the record** (the game's colour has the game's lighting in it, and the record is the glow only): the pixel is not meant to equal the record, it is meant not to exceed it. **The measurement stays as a status line only** (the record against the colour the game shows for the slots on screen); its truncation (a pixel adds `uint(colour * 16)`: most of a dim pane adds 0) is fixed by a scale of 256 with a clamp of 16 (a 32-bit sum fits a full screen) in `pixel_emission` and the slots' pass.
- **Status** (the emissive list's line, every 600 frames): `<n> with a material slot (<a> by a record that is a texture's mean, <b> by an estimate: the folded colour times the pane share), <c> bulbs by their drawn colour, <d> flames, <e> surfaces with no record (not in the list)`.

**The sampler's inputs (the review's F6).** Checked against the code before acting: **still held** were that a cell's candidates were the grid's stand-in lists (a light is in a cell only within its stand-in range: 0.3 to 0.8 m for most glass and bulbs, so a lantern was listed in the cell it stands in) and, past 24 lights, chosen by the stand-in's irradiance at the cell's centre; the target's cosines taken at the light's centre (a window group of 12.8 m2 and more, half behind the receiver's horizon, got target 0); a closed emitter's cosine taken as an absolute value (a closed glass's far side passed the test and its ray had to cross the object); "sampled directly" a single bit a slot for the whole scene; a window's two layers as two lights. What 959a47c3 and 67dfd5bf changed (a cell's own list of at most 8, taken whole) did not remove them: the list's membership still came from the stand-in lists. Now:
- **A cell's candidates are all the emissive lights, ranked by what each weighs there**: the record's power times the area over the squared distance (plus the area) to the cell's nearest point, `rt_emissive::append_cells` (the grid's stand-in lists give only where a cell's segment is; the grid pads every segment to 8 words so that a list fits). A light under `kListCut` = 0.02 there (the cutoff the stand-in lights have too) is no candidate; no stand-in range, no cap by the stand-in's irradiance. **The cap is 8 by that measure and what it cuts is counted** (the cells line: `<n> candidates left out by the cap`). **In the path mode a light is listed where its record's power reaches** (`Book::set_path_reach`, set by `emitters::set_path_mode`): its grid range is at least sqrt(power x area / 0.02 - area), at most the range maximum, so that a lantern or a window is listed in the cells it matters to and not only the one it stands in. The cost: the lists are made for every cell of the grid against every light when the list is made again (a light that moved, a record that changed), a few million cheap tests.
- **The target's cosines are bounded over the light's extent** (`rt_emissive_target`, `rt_emissive_cos_bound`): the largest cosine to any point of the light's bounding sphere, at the receiver and, for a one-sided pane, at the emitter, so a large window half behind the receiver's horizon still counts for the part that does not.
- **A closed emitter's back face is refused before the ray** (`rt_emissive_cos_e`: the cosine at the emitter by its sign, for a closed object as for a pane); **a diffuse hit on a surface that is sampled directly adds nothing only where the vertex before could have sampled that light** (`rt_emissive_cell_samples_slot(cell of the vertex before, slot)`: the slot's light is among that cell's candidates); else the hit counts. These two are one line each in the sampler of `rt_pt.comp`, which the emission part is not to change: **the lines are in `work/rt/patches/emission-sampler-lines.patch` and are not applied**.
- **The three readers** (`pixel_emission`, `hit_emission`, `emitter_emission`): the hit and the sampler read the record flat, alpha 1 (a texture's mean) or alpha 3 (an estimate), the measured mean is read by neither; the sampler's `kind` is 0 for a record and 1 for an estimate (the status line's "guesses" counter is the estimates' now and its label, in `vk_rt_path.cpp`, is the path part's to rename; the "no measured mean" counter stays 0); the pixel keeps showing the game's colour bounded by the record (a look decision). The measurement's truncation (a scale of 256 with a clamp of 16) needs the slots' pass (`rt_pt_slots.comp`) to divide by 256: not done here.
- **A window's two layers and a lantern's bulb and glass are one light each**: the two layers by the same-kind rule within a quarter of the larger's bounds (above), the bulb and glass by the lantern being the glass's record with the bulb's power in it and the bulb not listed apart.

**The second torch run (`play-1117-182613`: `flames=1` live at the torch, then a burning stick) and what it changed.** It worked in principle (the cave lit from the torch, the stick "works"); what was wrong, and what is done:
- **The flame body was not taken** (`a2debe06673a442c`): its fold gives **alpha 0**. The program reads no storage block in its fragment stage; its alpha is a varying the vertex stage computes from the record (+236 0.4808, +240 0.0829, +244 0.0387 are the words it reads; +224.w is 0.4808 again), which the fold does not know and takes as 0, so colour x alpha x coverage was nothing and the dim rule refused it. **Now an alpha of 0 is taken as 1**, the same upper bound as the texture's (`particle_flame_draw`); the layout of that varying is not decoded.
- **Every ember was a light of its own** (5 to 32 held, "222 moves followed"; the room's light would jump with sparks born, climbing a metre and dying). **How embers are tied to their body: by the emitter's origin.** A record's own matrix puts a particle at its local origin at the **emitter's origin** (`place_of`'s new `origin`: the translation of the record's rows, or of the matrix block); a body's particle is AT it, an ember is displaced from it (the torch's embers `f3d0fe92d13a5590` all have the origin (-12.87, 80.75, -10.45) with local positions a metre round it; the body's origin is (-12.875, 80.5, -10.452)). **A flame stands at its emitter's origin, not at a particle**, so a rising spark does not move the light; a draw with a particle off its origin is marked an **ember system**; at the grid, flames within 0.4 m of each other (the body and its embers: 0.25 m) are one light, **a body stands before embers, and the embers add nothing of their own**: they are drawn some frames and not others (0.18 draws a frame) and their power would flicker the light. Embers with no body held (a stick whose flame is such a system) stand alone, at their origin; two ember systems of one emitter are one light.
- **The light was grey** (the texture taken as 1). **A flame's hue is in its sprite's texture: now read.** The scene (`flame_texture_note`, called after `emitters::draw`, marked `ours, not #727's`) gives the draw's fragment texture (**the first colour texture** of its fragment stage: the log names its handle and how many there are) a job of the glow family's kind, `rt_scene_emission.comp` in its colour mode (the mean colour of the texture, all three channels, times a tint = the program's folded colour x its alpha x the proxy's gain), into a material slot of the program's own that no instance has; the emitters are told the slot and the flame's list entry has it (`kHasSlot` with the bulb flag), and the sampler's `emitter_emission` reads the record (alpha 2: a flame's entry takes it, a tinted record elsewhere is still no emission). The mean ignores the texture's alpha channel (a mostly transparent sprite's rgb may be bright where it is clear): an estimate, counted among the flames. The job runs a frame after the draw: a new flame is dark for that frame.
- **A flame's light stayed after its draw stopped** (the stick burned out: "bc37351dfb65b070: 2 (2 moving) power 3.62" and five others still held). **A flame exists only while its draw is made**: not drawn for `kFlameGrace` = 3 frames (a draw skipped for a frame or two, a partly culled torch, must not blink the light) it **fades over `kFlameFade` = 6 more and is let go**, 9 frames after its last draw (about 0.2 s at 43 fps), counted in the status (`<n> let go because their draw stopped`). **A game lamp (not the fairy's) within a metre confirms a flame stands where it was seen** (a wall torch is not drawn while it is behind the camera; its lamp is in the list all the same) and it is kept, whole: the lamp only confirms, it is never the light. A burned-out stick has no lamp: it goes. Never two lights for one emitter: the same program within 0.75 m of where a flame was is that flame moved (a draw that skipped frames while the hand moved is still one light), and the bodies and embers are merged as above.
- **`flames` defaults to 1 in the path-traced mode** (a dungeon is black without its torches), 0 outside it; the control file's `flames=0|1|2` overrides either way (the status line says the value in force).
- **The programs of the run** (what each is, from the census and the records; `bc37351d`'s own census line was not in the log (12 programs an interval), so its layout is not known): `a2debe06673a442c` the torch's flame body (now taken); `f3d0fe92d13a5590` the torch's embers (an ember system: add nothing; one record's origin (-12.87, 80.75, -10.45)); `dae857fbef2fae90` (5 instances, spread 0.05 m, at the torch (-12.89, 80.76, -10.40) while the owner lit the stick and again at (-13.12, 80.93, -10.41)), `763b8ffdf77e1b4f` (1 instance, scale 4.0, at (-12.86, 80.78, -10.86) and (-13.13, 80.88, -10.43)) and `6c75c0e196223cd5` (1 instance, (-12.90, 80.93, -10.20)): **the torch's other layers or sparks that appear when the stick is lit at it** (their places are the torch's, all within a metre of its origin, and they are present only in the intervals of the lighting); `a318afb9f96c6c80` (1 instance, scale 1.0): at the torch in one interval ((-12.45, 80.12, -10.42), (-12.83, 80.19, -10.20)) and at (-8.00, 79.63, -4.63) in another, which is within a metre of Navi's place a moment later ((-7.27, 79.77, -3.87)): **Navi's, or a spark at the torch**; **`bc37351dfb65b070` is the stick's flame**: 8 of 8 instances live with a spread of 0.80 and 0.67 m, at (-7.76, 80.10, -4.88) as the owner walked away from the torch and at **(-4.94, 80.53, 7.95)** later, 0.8 m from where Navi's records put the player ((-5.71, 80.48, 8.16), (-5.72, 80.52, 8.16)): it moves with the player's hand, and its two lights at the end are two intervals' places of one flame, which the aging now lets go. Whether its particles are displaced from their origin (an ember system) is not known; if they are, it stands alone at its origin, as above.

**The flame programs, read from their SPIR-V (step 1 of "the flame as drawn this frame"; `work/rt/shaders/<key>/`, extracted by `work/rt/tools/progcache.py extract`, read with `spvexpr.py`).** Both are one vertex and one fragment stage; what they do, word by word as far as it was read (the vertex stages are pure arithmetic on the record, the vertex stream and two constant blocks; the fragment stages are long and mix the flame with the scene):
- **`a2debe06673a442c`, the torch's body (vertex 34 KB, fragment 61 KB).** *Vertex:* one record of 272 bytes by the instance table (`ssbo2.u[(instance - base) * 16]`), read with the clock word `ssbo0.u[c0.v2[56].x + 124]` (the same word every instance reads). the system's time is `t = clock - c14.f[83]` (the block's own time origin) and **`age = t - rec.f[+252]`** (the particle's start), the particle is culled (clip z past the far plane) when `rec.f[+252] < 0` (unused), `age < 0` (not yet born) or `age > rec.s[+260]` (its lifetime, an integer); it is **a mesh of 30 triangles (90 indices) drawn by one instance**, not a sprite: the vertex stream's attributes are 1 (a vec4), 2 (a normal), 3 (a vec3 offset from the mesh's centre, scaled), 5 (the texture coordinates). The mesh's centre is `c14 matrix x rec.xyz[+128] + c14.t` (the instance's own matrix block c14, words 0..2, 4..6, 8..10 the columns, 12..14 the translation: the world place `place_of` reads); **the offset is rotated by three Euler angles from `rec.xyz[+224]`** (sines and cosines of `angle x +-1 / 2 pi`: the record turns the mesh), scaled by `rec.xyz[+208]` (0.5, 1.1, 1.0: the width, height, depth in the matrix's own scale, c14.f[80..82, 88..90]) and the view-dependent part `v1096 = min(distance to camera, 1) / (the offset's length x 1/|..|)`: **the mesh collapses towards its centre when the camera is within a metre**; a **normal inflation** `in_attr2 x v1063` with `v1063 = (2 s^2 - 1) x 0.25 x (dot of the model's axis and the camera's axis)` and `s = clamp(uv.y - 0.15, 0, 1)`: a rim thicker or thinner with the view; two **noise coordinate pairs** (`out_attr20`, `out_attr23`) are scrolled by the age (`age x -0.03` and `-0.025`) and offset by hashes of `rec.f[+236]` and `rec.f[+240]` (`sin(seed x 333.333 x 2 pi) x 111.11 ...` fractions: a pseudo-random phase from the record's two seeds, 0.4808 and 0.0829 in the torch's record); `rec.f[+244]` is a third seed; the fragment's varyings: `out_attr0.x = (hash fraction) & 3` (a flip-book index 0 to 3), `out_attr5 = age`, `out_attr12 = the vertex's world place`, `out_attr10 = clip position`, `out_attr19.w = c14.f[95] x 0.8` (the instance's alpha). The world place of a vertex is **not** a function of the record alone: it needs the vertex stream's attributes 2, 3 and 5 and the camera (c13: the view's columns and place). *Fragment:* **it is a refraction (heat haze) shader, not an emitter**: it samples the **scene's colour copy** (`fs_tex2_40`, an array texture of the frame so far) at the pixel's screen position **displaced by two noise textures** (`fs_tex2_48`, `fs_tex2_50` read at the scrolled coordinates, a third `fs_tex2_58`, a mask `fs_tex2_a8` at the screen position), times the draw's tint and alpha, then the **fog and the light probe** (`fs_tex2_90`, `_98`: 3D/cube lookups with the pixel's view distance, `fs_tex2_d8`, `fs_tex2_80`: ramps, the lights of `c15`) and the output `frag_color0 = fog(lit(...))` with alpha `v716`. **Its colour is a function of the scene behind it, so it has no emission term of its own that a point on the mesh can be asked for**: the folded alpha 0 was the vertex stage's `out_attr19.w` and the noise's.
- **`bc37351dfb65b070`, the stick's flame (vertex 50 KB, fragment 34 KB).** *Vertex:* records of 288 bytes (four 16-byte rows at +16, +32, +48 the particle's own matrix with its translation in the fourth words, +128 a local place, +160 a vec4, +224 a vec2, +240 a vec4, +252 +256 +260 +268 +280 scalars: the layout the census named), the camera-facing quad (4 vertices, a triangle strip) placed at `rows x +128` through the same camera arithmetic, sized from the record; its varyings: `out_attr1.x` the flip-book frame number, `out_attr4` and `out_attr5` two colours (`(rec colour) x 10 x c14.f[94]`, `c14.f[92]`), `out_attr9.x` an opacity, `out_attr10` the screen position and a noise-offset pair (scrolled by the age: `age x 0.05` and `-0.01`), `out_attr11` a second coordinate pair, `out_attr12` the colour weights (1 1 1 in the stick's case, a record word for others), `out_attr13` more weights, `out_attr15` the world place. *Fragment (224 lines):* **a flip-book sprite with a screen-space distortion**: `d = tex(fs_tex2_40, screen uv)` (a distortion buffer: its x and y give `(d.x^2 x 0.3 - 0.15, -(d.y^2 x 0.2 - 0.1))`), the sprite `t = tex(fs_tex2_48 (an array texture), (uv + that offset, layer = the flip-book frame))`, the opacity `a = clamp(in_attr4.w x t.w x in_attr12.w, 0, 1) x in_attr9.x`, discard when `a <= 0`, the colour of each channel `c = mix(in_attr5.c, in_attr4.c, t.c^2) x in_attr12.c`, then **the fog and the lights** (`fs_tex2_d8`, `_80`, `_90`, `_98` and the lights of c15) as the body's. The sprite's colour `c` is the glow: evaluable at a point of the sprite from its texture, **but only through the screen buffer's distortion (`fs_tex2_40` at the screen position) and the frame's flip-book layer, which the vertex stage computes from the record and the clock**.
- **What this means for "the light is what the fragment stage would show at a point"**: neither fragment stage has a term of its own that is a function of the point's coordinates, the record and the clock alone. The body reads **the scene's colour behind it** (a refraction: its colour is the scene's, bent), the stick's sprite reads **a distortion buffer at the screen position** to offset its texture coordinates, and both end in the **fog and the light probe** of the place. What can be evaluated at a point: the vertex stage's world place (given the vertex stream and the camera), the texture coordinates, the flip-book layer, the colour ramp `mix(in_attr5, in_attr4, t^2)`. What cannot: the distortion (screen), the scene behind (screen), and the fog and probe lighting folded into the output colour. **The term the drawn pixels give directly is the radiance the draw added to the picture** (the colour after the draw minus the colour before it, over the draw's pixels), which is the flame's own light towards the camera, this frame, whatever the program computes: a measurement of the draw, not a stand-in, and it is the fallback the brief allows.

**The flame programs, classified by their fragment stages (corrects what the pages above call the torch's "body" and "embers").** The fragment stages of the particle programs of the torch run were read (`work/rt/shaders/<key>/`, `spvexpr.py`) and compared word for word:
- **The flip-book flame family** (one fragment stage, FNV-1a of its words `8a601bfcc63d8730`, `rt_emitters::kFlipbookHash`): `bc37351dfb65b070` (the stick's flame), `f3d0fe92d13a5590`, `dae857fbef2fae90` and `6c75c0e196223cd5` (the torch's, with three vertex stages of their own: 288-byte records with a matrix in rows and a local place). **Their fragment stage is identical**: a texture **array** read by the **flip-book layer** `floor(in_attr1.x + 0.5)` (clamped to the array's size) at the coordinates `in_attr11.xy` offset by a small distortion from a screen buffer; the opacity `a = clamp(in_attr4.w x t.w x in_attr12.w, 0, 1) x in_attr9.x` (discarded when 0); the colour of each channel `c = mix(in_attr5.c, in_attr4.c, t.c^2) x in_attr12.c`; then the fog and the lights of the place. **These are the flame**: rising flip-book puffs, the bright detailed flame the owner sees at the torch. The pages above that call `f3d0fe92d13a5590` "embers" and `a2debe06673a442c` the "body" were wrong.
- **Refractions, no emission** (they show the scene behind them, bent, and end in the fog and the lights): `a2debe06673a442c` (the torch's heat haze: the scene's colour copy read at the pixel displaced by two noise textures), `763b8ffdf77e1b4f` (a screen-buffer lookup at its own position: a shockwave or haze sphere), `a318afb9f96c6c80` (noise-offset reads of the screen buffer, an opacity by a view-angle term). **They are not flames and not lights**: `make_particle_flame` refuses any program whose fragment stage is not the family's (`flame: a program that shows the scene behind it`).
- **Sparks** (a quad of a few centimetres, a few pixels): a flip-book sprite whose quad is smaller than `kSparkSize` = 4 cm on every side is **not a light** (`flame: a spark`); the size is the vertex stage's own, below.
- **The vertex stage is run, not decoded** (`rt_spv_vm.h`, `emit::flip_sprites`): a small interpreter of the stage's SPIR-V (branches with phi, 32-bit integer and float arithmetic, the GLSL functions the stages use, loads from the vertex attributes, the constant blocks and the storage blocks by the draw's own words) gives the stage's outputs for one vertex of one instance exactly as the GPU makes them, for any program: **the world place (location 15) and the texture coordinates (location 11) of a sprite's four corners, the flip-book layer (location 1), the colour pair (locations 4 and 5), the weights (12) and the opacity (9)**. A particle the stage culls leaves its world place at 0 and is not alive. The interpreter is tested on a module built in the test (`tests/test_rt_spv_vm.cpp`) and was run offline on the cached vertex stages of the four family programs and `a2debe06` (no instruction it does not know, every output location present). **What it has not been run on is a real draw's words: the next run's census prints the sprites** (`flamecensus=1`): `vk: rt emitters: flame census: program <key>: sprite <k> (instance <i>): quad (x y z uv u v) x4; size <m>, flip-book layer <l>, colour pair in4 ... in5 ..., weights in12 ..., opacity <a>`, with the fragment stage's code hash on the program line (`(code 8a601bfcc63d8730)` for the family).
- **The hue** (until the emission is evaluated): the flame's colour texture job took the first 2D colour texture of the fragment stage, which in this family is the **screen distortion buffer** (`fs_tex2_40`), not the flame's colour. It now takes the **texture array** (`fs_tex2_48`: layer 0, its mean colour times the tint): the mean of one frame of the flip-book, still a constant, kept only until step 3 below.
- **What is not built yet: the flame as drawn this frame.** The plan, from this reading: (1) per frame, for every live sprite of a family draw, the quad above (two triangles, world space) goes into the emitter's list entry; (2) its emission is evaluated by a compute job per sprite (`texture array at the sprite's layer, coordinates over the quad's uv range, c x a` as above, the screen distortion and the fog and probe terms left out: the distortion only wobbles the coordinates, the fog is the air between the flame and the eye, which the mode has its own of), the mean over the quad written to the sprite's record, so the power of the flame changes every frame by the game's own animation; the pixel measured against the copy before the draw is the check, printed beside the evaluated value; (3) direction: **both sides radiate with no cosine at the emitter**, the radiance as the sprite shows it face on (a thin sheet that stands for a volume is seen from the side as the volume's silhouette, not as a flat panel: a cosine would make the flame light the room when facing the camera and not when edge on, which a volume does not do), one function (`rt_emissive_cos_e`); (4) overlap: the game blends the sprites with **src alpha, dst one minus src alpha** (blend 5 6, as the census says): a nearer sprite hides what is behind it by its opacity, so a stack's emission toward the camera is the sum of each sprite's `c a` times the product of `(1 - a)` of the sprites drawn after it that overlap it on the screen, not the plain sum; the rule is applied to the sprites of one flame with the overlap taken in the camera's image plane.

**The flame as drawn this frame (built; the first look at the torch is the check).** What replaces the stand-in light of the flames (the ball and ellipsoid proxy, the ember merge, the eased colour, the texture's mean: all removed) for the flip-book family (fragment code `8a601bfcc63d8730`: `bc37351dfb65b070`, `f3d0fe92d13a5590`, `dae857fbef2fae90`, `6c75c0e196223cd5`):
- **Geometry, on the CPU, every frame.** `emit::flip_sprites` runs the program's vertex stage with the draw's own words (`rt_spv_vm.h`, above) for each live instance (up to 16 a draw) and each of its four vertices: the quad's world corners (location 15), texture coordinates (11), flip-book layer (1), colour pair and weights (4, 5, 12), opacity (9). Each quad is two triangles (the strip's corners 0 1 2 and 2 1 3) in the emitter's list entry, **a light of its own** with its own record.
- **Emission, evaluated on the GPU every frame** (`shaders/rt_flame_emit.comp`, one job a sprite, `flame_sprite_note` in `vk_rt_scene.cpp`, marked `ours, not #727's`): the flame's **texture array** (the fragment stage's texture at constant block 2, offset 0x48) is read at the sprite's layer over an 8 x 8 grid of the quad's texture coordinates through the fragment stage's own terms, **`c = mix(in5, in4, t^2) x in12`, `a = clamp(in4.w x t.w x in12.w, 0, 1) x in9.x`**, and the mean of `c a` times the stack's transmittance (below) is written as the sprite's emission record (alpha 1, a slot of its own from a pool of 192 reserved once). **Left out, and why**: the screen distortion of the coordinates (it only wobbles them by a few hundredths) and the fog and the light probe of the place (the air between the flame and the eye, and the room's light on it: the mode has its own). **Not at a point**: the sampler's reader (`emitter_emission`) is given the light, not the sampled point, so the record is the **mean over the quad**: a sprite's power is exact and moves with the game's animation frame by frame (layer, colours, opacity, position), the distribution of light within one sprite is uniform; a finer resolution would be a record per cell of the quad, or the point passed to the reader (the sampler's file). **No easing anywhere**: the path agent's history follows a light whose emission changes.
- **Direction: both sides, no cosine at the emitter** (`rt_emissive_cos_emit`, one function, flag `kTwoSided` of the region's records; the target's bounded cosine takes 1 for it too). A thin sheet that stands for a volume is seen from the side as the volume's silhouette, not as a flat panel: a cosine would make the flame light the room when its sprite faces the camera and not when it is edge on, which a volume does not do; the radiance is what the sprite shows face on (`c a`), so the intensity towards the camera is what the game draws, and the same towards every other direction. The sampler's `cos_e` line takes it from the function (one line of `rt_pt.comp`, marked).
- **The alpha-blended stack** (blend source alpha, destination one minus source alpha, the census says 5 6): a sprite drawn after another hides what is behind it by its opacity, so the light a stack gives towards the camera is **the sum of each sprite's `c a` times, for each, the product of `(1 - a)` of the sprites nearer to the eye that overlap it on the screen**, not the plain sum (`rt_flame_sprite::transmittance`: the sprites' angular discs seen from the eye, the covered share linear in the overlap from 0 where the discs touch to 1 where the smaller lies within the other, the hiding opacity the weights' and the opacity's bound with the texture's alpha taken as 1, an overestimate: the factor is a lower bound). It is the job's `gain`.
- **Guards, because the interpreter had never run on a real draw** (`rt_flame_sprite::check`; every refusal counted by reason in the status): corners and coordinates finite; the quad's centre within **3 m of its record's own origin** (the torch's puffs rise 1.2 m and spread 0.6 m from it: three metres is twice that, and a reading that puts a quad further is wrong, not a larger flame); a size from **4 cm (a spark: a few pixels, no light) to 5 m**; the flip-book layer between 0 and 4096 (the job clamps it to the array's depth again); colours, weights and opacity finite and in range (1000, 8); coordinates within 8. The job's loops are fixed (8 x 8), its layer is clamped, its slot is clamped to the record's block and its result is made finite and held to 0 to 1000: it cannot read outside the texture, write outside its record or loop. A flame whose texture cannot be found queues nothing and its lanes stay 0: dark, never undefined. The haze programs (`a2debe06673a442c`, `763b8ffdf77e1b4f`, `a318afb9f96c6c80`) and sparks are not lights; `flames=0` makes none of it, live.
- **Lanes: a light that moves every frame costs no rebuild of the cells.** A flame is one anchor (the mean of its sprites' record origins, on half a metre) with eight **lanes**; a sprite takes the lane of its record's number modulo 8 (two in a lane: the larger stands), and a lane's entry lives as long as the flame, so **the set of lights, their numbers, ranges and places do not change while the quads move**: only the triangles (and the alias tables of the region) are made again each frame and the cell lists are **kept** (`Book::make_emissive(true)`). Measured in `tests/test_rt_flame_sprite.cpp` (a synthetic Market: 600 static windows, 1,200 cells, eight lanes moving every frame): **0.39 ms a frame for the update that keeps the cells, 2.9 ms for a full make of the grid, the region and the cells** (the full make grows with the cells and the lights: tens of ms in a street); a sprite born or dead changes no light's number. A lane that is not drawn for 3 frames is dark (its triangles are dropped) and the flame is let go after 9 as before; a game lamp within a metre keeps a flame the game does not draw (behind the camera) with its **last quads, frozen**: whether the game still issues the draw of a torch behind the camera is not known from the logs (the torch run never turned away); the status line's sprite count says.
- **Status** (every 600 frames): `vk: rt emitters: flame sprites (...): <n> flame draws, <m> sprites read, <q> quads made lights (at most <k> in a frame); refused: <reason> <n>, ...; the flames' power by the sprites' upper bound (...) over <f> frames: least, mean, greatest; ...`, the emissive list's line (`<n> flame quads (evaluated every frame)`), and the census's sprite lines. **Not built, said plainly: the evaluated value is on the GPU and is not read back, and the measured radiance of the drawn pixels (the picture after the draw minus before) needs copies of the scene's colour round each draw that the replay does not make**: the power in the status is the sprites' upper bound (the texture taken as 1), not the evaluated value, and the check that the units agree is the owner's first look at the torch.

**Window frames that glowed by day (the check run `play-1117-213723`).** The white frames of a window were blown out by day while the panes were not. Cause: a glow-family record of 1.3 grey (slot 236) on their material. The raw words (logged once per program): **intensity 0.8, power 1, radius 0.4, colour entry 1 = 1 1 1, mask 1** (programs `48327a9239517132`, `0fbd437bad825849`; four more with intensity 1, power 0.85, radius 0.4, mask 0.14: slots 245, 315 and their kind, records of 0.0635 grey). It is no default block by the old rule (intensity 1, power 1, colour 1 1 1) because its intensity is 0.8 or its power 0.85, so it passed. **What distinguishes a frame in the game's data: the colour the block chooses is exactly white (1 1 1), the colour table's neutral entry: it has no glow colour.** A lantern's, a torch's, a window's glow has a hue (0.62 0.019 0.030, 0.97 0.77 0.058 in the logs); the grey records of every run (Link's gear 0.49, 0.62, 0.5, the frames 1.3, the 0.06 greys) are all exactly white. **The rule is now that: a block whose chosen colour is exactly (1, 1, 1) is no glow, whatever its intensity, power, radius and mask** (`emission_note`, `glow_family_of`; `RX_VK_RT_EMISSION_DEFAULTS=1` takes them as before). The records of the glow family by night are unchanged (the hued ones). **The windows' own records follow the game's switch**: the fold takes the draw's words that gate the glow (`c5[106]`, `c5[74]`, the product with the frame's emission scale `c6[225]`); by day the window's record is 0.033 against about 2.4 by night (slot 1044: record 0.0331 0.0168 0.0029, the game's colour 0.0193 0.0213 0.0248, ratio 1.09): it is on because the folded value (0.066) is above the floor of a lit pane (`kPaneMin` 0.02), and it radiates 1.4 % of its night value, which is the game's own noon value; it is not the white frames, and the list's 128 window lights by day give next to no light.

**The flame is not found yet: what the check run said, and the preparation (`play-1117-213723`).** The interpreter ran on real draws and works at the torch: 441 flame draws, 790 sprites read, 147 quads made lights, refused 595 as sparks and 48 for no origin. **The sprites of `f3d0fe92d13a5590` are 1.7 to 5.1 cm** (`quad ... size 0.024 m, flip-book layer 2, texture handle 679, 3 layers of 32 x 32`): the torch's sparks, as first said; they made 147 lights of power 0.002 to 0.014. **They are not lights for good now**: the spark limit is **10 cm** (a flip-book sprite smaller than that on its longest side is refused, `rt_flame_sprite::kSparkSize`), and a puff of the flame is 30 cm or more. The tall bright flame the owner sees, and the stick's (`bc37351dfb65b070` does not appear in the census of this run at all), are other draws: **the next check run's pixel history (`pixhist=x,y`) names them**. Until then:
- **`a2debe06673a442c` again, with the question whether it adds an emissive colour of its own to the bent scene copy**: read the fragment stage's data flow. Its flame-frame texture (`fs_tex2_40`, an ARRAY read by the flip-book layer `floor(in_attr0.x + 0.5)` at coordinates offset by two noise textures) is used **only for a density**: `v710 = (v558.x x (0.5 + 0.5 v558.w))^3 x in_attr19.w x v706 x tex58.w`, which becomes the output's alpha (`v716`) and a fade (`v735`); **`v558`'s colour channels are not used anywhere else, and no vertex colour is read** (the varyings are texture coordinates, a flip-book index and scalars). The rgb the stage writes is the lit and fogged tail (the lights of `c15`, the probe and the fog LUT), the room's light on a billowing shape: **it has no emissive term of its own**, so it is not what the owner sees as bright with detail; the bright detailed flame is another draw (a flip-book sprite of the other kind, or a mesh of another program). I stand by "heat or smoke volume, not an emitter" for this one and no longer call it haze: it is an alpha-blended lit volume shaped by a flame texture.
- **What the machinery takes now**: a camera-facing flip-book sprite of the family at flame size (as built), and **any program named by the control file's `flameprog=<key>`** (live, up to four, 16 hex digits, printed in the live words line): it is treated as the family (the vertex stage run, its locations 15, 11, 1, 4, 5, 12, 9 read, the flame texture the first texture ARRAY of its fragment stage at block 2, offset 0x48 first). A program whose vertex stage has other locations is refused by the sprite checks (`no world place (location 15)...`), which says what to change. A **mesh** (the 30 triangles) is not built: it needs the fragment stage's emission, which only the probe's lines can settle.
- **What the pixel history's lines must say to wire a program in within one step**: for each draw that changed a pixel of the flame: **the program key (16 hex), the blend state (source and destination factors), the depth test and write, the instance and vertex or index counts, and the colour before and after (so after - before is the radiance the draw added)**. With the key I run the census on it (`flamecensus=1` prints its fragment code hash, its vertex layout, its first records and its sprites): if its fragment hash is the family's or it reads the same locations, `flameprog=<key>` makes it a light at once; if not, I read its fragment stage for the term that adds colour and give the evaluation of that program (one more compute job variant). The added colour is also the check of the units.

**The emission record** (`materials.m[4096 + record]`, `docs` Materials and hit normals; `emission_note` in `vk_rt_scene.cpp`): it was written only while the glow was on; when the game turned the glow words to 0 (the time of day) the function returned and the night's value stayed. It now
**writes zero**, once no draw of the slot's geometry has said the glow is on for 120 frames (a geometry is drawn more than once a frame, a lantern out beside lit ones from one buffer: zeroing at the first off draw left every lantern dark, the first GPU run), with the slot's own texture (`S.emission_job_last`: a job with scale 0; #727's shader and header are not touched; the record's alpha stays 1, rgb 0 is no glow) when the intensity or power is 0, the colour is 0, the block holds its default words or the falloff is 0, for the geometry that owns the
slot and only once. It follows the time of day while the glow stays positive (a change of a tenth, 8 frames apart). A geometry that is not drawn is not updated. **What writes it, and what should**: only #727's glow family and the rupees' sheen (a texture's mean times draw words). Our window and bulb classes write
nothing: a bulb is an unlit blended draw, in no instance; a window of class `solid` with an exact colour (no texture taken as 1) could write its folded colour, but the Market's windows have a texture taken as 1 (the log's "colour texture taken as 1"), whose mean needs the emission tree's own texture
descriptor, which the analysis counts but does not name; that, and only class `solid` or the family (never the upper-bound folds of class `pixel/view`, the 7b79f case), is what the path pass's hits (step 2b) should be given. Nothing reads the record in the path mode yet.

## Look settings

What the ray tracing looks like is a player's to tune by eye, so these settings are rows of the Graphics tab, saved in the options file and live: a change is at once in the picture, with no restart and no
relight. They are defined once, in `gpu/vk/rt_look.h` (`kSettings`: the name, the options file's key, the switch, the steps, the default and where it applies); the rows, the keys, the on-screen line, the
log, the options file's keys and this table come from it, and `tests/test_rt_look.py` pins them against each other. In the menu they are under one row of the Ray tracing section, **Ray tracing: look
settings** (Enter opens or closes them, as does Esc from one of them; closed at every start). The menu has no sub menu apart from the Motion page of the Controls tab, which is a page of its own with
its own tab bookkeeping; a collapsible group is what its rows already do (`row_shown` hides rows, the selection is a place on the tab), so the look rows are that, one `row_shown` condition, and no tab,
page or scroll slot is added. The Ray tracing section itself keeps the rows that switch parts on and off, **Ray tracing: show** and **view**, and that entry.

**Keys.** <kbd>F4</kbd> chooses the next setting (the Lantern light at the start), <kbd>F5</kbd> steps the chosen one down and <kbd>F6</kbd> up, whether or not the menu or its look rows are open, any time the
game has the focus and a ray tracing part is on (Alt+F4 stays the window's). The setting's name and value are drawn at the bottom of the screen for 2.5 seconds, as the FPS counter draws its text (`draw_look_notice`
in `vk_menu.cpp`, in the same Dear ImGui pass), and logged: `vk: rt look: <name> now <value>` (each setting once at the start too). The row the keys last chose is the one highlighted when the look rows are
opened next. The three keys cannot be bound to a game button. The control bridge (`option get` and `option set`, by the row's key) lists and sets the look rows whether or not the group is open: the group is what the menu shows, not what exists.

**Saved.** Each setting is saved under its key (the row's name in lower case with underscores, as every row's, so it does not depend on where the row sits) as its step number; an environment switch sets it for one run
without being saved (the options file keeps the player's own value until the row is changed in the menu).

**Over #727's own tune.** The settings that reach #727's tune (Sun shadow softness and smoothing, Ambient occlusion strength and Bounce light strength) are its lowest layer: its own switches and files name the same thing win over a row, and a row at its default changes nothing of
its values. The mask part's tune is made from #727's defaults, then the rows, then `RX_VK_RT_*` and `RX_VK_RT_TUNE`'s file (made again when a row changes); global illumination's strength is the row's unless
`RX_VK_RT_GI_STRENGTH` or the control file's `strength=` names it.

| Row | Switch | Steps and default | What it does |
|---|---|---|---|
| Lantern light | `RX_VK_RT_EMITTER_GAIN` | x0.018 to x55.5, a factor 1.25 a step, x1 the middle; **x0.328** (step 13, 1.25^-5: chosen by the owner by eye on 2026-11-16 in the final picture with the deferred lantern light and its highlights, in the Market, Kakariko and Hyrule Field by night and day; not a measured value; it replaced x0.21, chosen before the highlights and the normal maps were in the light) | the colour of the lights of kinds bulb, glass and pane; never a range |
| Window light | `RX_VK_RT_LOOK_WINDOW` | x0.107 to x1008, a factor 1.25 a step; **x2.44** (step 14, 1.25^4: chosen by the owner by eye on 2026-11-16 in the final picture with the deferred lantern light and its highlights, in the Market, Kakariko and Hyrule Field by night and day; not a measured value) | the colour of the lights of kind window, times the Lantern light; and their **range** (below) |
| Light reach | `RX_VK_RT_LOOK_REACH` | x0.25 to x4, a factor 2^(1/3) a step (three double it); x1 | every light's range, not under its radius |
| Light warmth | `RX_VK_RT_LOOK_WARMTH` (steps from 0) | 8 steps either side, 12 mired a step; Neutral | every light's colour along a blackbody, its luminance kept (below) |
| Sun shadow softness | `RX_VK_RT_SUN_SOFT` | 0, 0.1, 0.25, 0.5, 0.75, 1, 1.5, 2 degrees; 0.5 (#727's `SUN_SOFT`) | the sun's angular radius: the penumbra's width |
| Sun shadow smoothing | none (`RX_VK_RT_FILTER`, `RX_VK_RT_HISTORY` win) | Off (`FILTER` 0, `HISTORY` 1), Light (1, 6), Normal (2, 12: #727's), Strong (3, 24); Normal | the a-trous filter's steps and the frames joined: both of the mask part's smoothing in one row |
| Ambient occlusion strength | `RX_VK_RT_AO_STRENGTH` | x0, 0.25, 0.5, 0.75, 1, 1.25, 1.5, 2, 3; x1 (#727's `AO_STRENGTH`) | how dark the traced occlusion is |
| Bounce light strength | `RX_VK_RT_GI_STRENGTH` | x0, 0.25, 0.5, 0.75, 1, 1.5, 2, 3, 4; x1 (GI's `strength`) | how strong the bounce light is |
| Highlights | `RX_VK_RT_DI_SPECULAR` | x0.107 to x9.3, a factor 1.25 a step; x1 | the lantern lights' specular strength against the diffuse term's: the deferred pass (`vk_rt_di.cpp`) asks `mkwvk::rt::look::highlights()` (`vk_rt_look.h`) every frame, the control file's `dispec=` over it while set |

**The window's range follows its strength.** A window's own colour is weak (about 0.46 where a lantern's is 100), and its range is made from it (`make_pane`: where the unwindowed `E = L A / (d^2 + A)` has
fallen to the cutoff, 4 to 5 m). With the Window light at `w` the range is the same rule for the colour `w` times as strong (`flat_range`, `apply_range`), at most `RX_VK_RT_EMITTER_RANGE` (30 m) and at least two
radii: a window at x100 reaches about 10 times as far, up to the cap, one at x0.1 about a third; x1 is the range as made. It is a function of the setting, so nothing pops: the grid is rebuilt when the Window
light or the Light reach changes (`Book::update` takes the look values and compares the ranges), a rebuild on a key press being a few milliseconds, and the lights' words are made again. The Lantern light
never changes a range (a lower gain makes every light dimmer by the same factor and nothing else); the reach scales every range after the window rule.

**The warmth's curve.** A step moves the light's colour temperature along the blackbody locus by 12 mired (a mired is 1,000,000 / kelvin): neutral is 6500 K (about 154 mired), so +8 steps is 250 mired (4000 K) and
-8 is 58 mired (17,300 K), kept between 1700 and 25,000 K. The colour is multiplied per channel by the blackbody's linear sRGB at that temperature over the one at 6500 K (Kim et al.'s Planckian locus in xy, Y = 1,
through the XYZ to linear sRGB matrix), then scaled so its luminance (0.2126 R + 0.7152 G + 0.0722 B) is what it was: a warmer light is as bright as before. Step 0 is the identity.

## Path-traced mode

`RX_VK_RT` bit **64** (ours; `RX_VK_RT=64`, or any bits with it: the gate `rt_di::gate` leaves it as it is; or the menu row below) is the first two stages of the path-traced mode designed in
`work/rt/research/design-path-traced-mode.md`. The code is `gpu/vk/vk_rt_path.cpp` (`vk_rt_path.h`), the rules without Vulkan `rt_pt_policy.h`, the shaders `shaders/rt_pt.comp` (three builds: plain, micromaps, the cut-outs' bits),
`rt_pt_median.comp` and `rt_pt_luma.comp` (`shaders/rt_pt_build.sh`, headers of its own), `tests/test_rt_pt.py`. Hooks outside those: one marked line in `vk_draw.cpp` (`pt_note_draw`, beside the lamp list's note: a lit
draw's light block and environment cube are read once a frame), the bit and two declarations in `vk_rt.h`, and in our `vk_rt_guides.cpp` the two calls (`path::at_fog`, `path::after_draw`) and the guides being on for it.

- **Where it runs.** At the fog's composite of the world (`1a7482c0ec9991ea`), over the guide buffers, **before** the game's fog, exposure and tone map and **before the lantern lights' deferred pass**, which adds its light
  on top of the picture (the path pass has no lamps yet: P2). The fog, the translucents and the water, the particles and the interface run on our colour. Needs the guides (they come on with the bit).
- **P0, `RX_VK_RT_PT=probe`: measurements, no picture.** One status line, every frame for the first `RX_VK_RT_PT_LOG` (60) frames the pass runs and then every 600: `vk: rt path:`. The share of **pixels** (not stages) that are sky,
  lit with no guide, normal and roughness only, or have every guide, and of those the four classes (F0 the constant with the channel order proven, the order a guess, a material's F0 read, a material's F0 not found).
  **The calibration**: for each pixel with every guide that the sun lights (N.L over 0.3 and a shadow ray to the sun that is not blocked: the cut-outs are tested as the other passes' are) the ratio of the game's lit colour's
  luminance to that of `albedo * sun colour * N.L / pi`, the game's own sun term in the light block's units; a histogram of its logarithm (96 bins of a quarter of a stop), one for each class, and the line gives p10, p25, p50, p75
  and p90 of all and of each class: **one number (a narrow histogram), one a frame, or one a program (a class off the rest)**. The ratio holds the ambient and the highlights too, so it is high; the factor the picture uses is the
  `calpct` quantile (25 %) of the ratios kept as a running average, in `rt_pt_median.comp` on the GPU, from the frames before (held until 2,000 pixels). **The fog**: the opaque world's mean luminance of the scene's colour just before
  the composite and just after it (the first draw into the scene after it): if the fog is in the lit shaders the two agree (ratio 1); if the composite hazes it they differ. **The environment cube**: the fragment stage's cube descriptor
  of a lit draw resolved through the game's handle (as the census does), its texture, size, faces, levels, format, whether the GPU renders it, and the decode `s`, `k` of the scene block; viewed as a cube for the pass, sampled with
  `(x, y, -z)` and decoded `rgb * pow(a, k) * s` as the lit programs do. The line says `cube found` or `not found` and why.
- **Views** (`RX_VK_RT_PT_VIEW` or the control file's `view=`; written over the scene's colour for the covered pixels, so the game's exposure and tone map run over them): `cover` (the guide coverage: sky dark, no guide magenta,
  normal and roughness only yellow, green, cyan, blue, purple for the four classes of full guides), `ratio` (the calibration's ratio of each lit pixel: grey 0.5 is 1, white 2^6, black not lit or shadowed), `albedosun` (the guide's albedo under
  the sun with no other light, in the picture's units with the factor: to be compared with the game's lit colour in the sun), `visible` (the sun's shadow ray), `sky` (the cube along the view rays).
- **P1, `RX_VK_RT_PT=sun` (the default with the bit): the picture.** For the covered pixels (every guide): the position from the depth, the guides' normal, roughness, albedo and F0; **the sun**, one shadow ray to a point of its disc
  (`cone` 0.27 degrees), `albedo * sun * N.L / pi` and the game's GGX highlight (`rt_di_def.comp`'s functions) times the factor (`factor=` where set: the knob; else the measured one) and `sungain`; **the sky**, one
  cosine-weighted ray from the surface which, if it escapes the top level, takes the environment cube's radiance (decoded, at level `skylevel` 2, times `sky`) or, with no cube, `skycolor` (the knob) else the game's hemisphere
  colour (which is about 0 in play: say so); a ray that meets a surface brings nothing (no bounce yet: P3), so shadowed ground is dark where the baked ambient made it bright. **The game's baked ambient is dropped.**
  The sum is **accumulated** in an RGBA32F running mean with its frame count (`cap` 1024 frames) and shown in the scene's colour for the covered pixels; every other pixel is left as the game drew it. Random numbers: the R2 sequence over
  the frames, each pixel at its own offset.
- **A still camera.** The accumulation restarts as a whole when the camera moves (the view matrix, the eye, the projection's scales, without the jitter), the sun's direction or colour changes, the size changes, or `reset` is asked
  for; and the picture shows only after the camera has stood `settle` (2) frames: while it moves the picture is the game's own with our other parts as today. **Moving things in a still view** are handled by the per-pixel reset (below). One path a pixel a frame at the scene's size; the frame rate while it accumulates is low.
- **What the status line counts for P1**: pixels written, rays (the sun's and the sky's), sky rays that met a surface, the frames accumulated, frames the picture was held back, the resets by cause.
- **Switches**: `RX_VK_RT_PT=probe|sun|off`, `RX_VK_RT_PT_VIEW`, `_SUNGAIN`, `_SKY`, `_FACTOR` (0: measured), `_CALPCT`, `_SKYLEVEL`, `_CONE`, `_CAP`, `_SETTLE`, `_LOG`, `_SKYCOLOR=r,g,b`; and the control file `RX_VK_RT_PT_CTL`
  (its words once a frame: `probe`, `sun`, `off`, `reset`, `view=`, `sungain=`, `sky=`, `factor=`, `calpct=`, `skylevel=`, `skycolor=`, `cone=`, `cap=`, `settle=`, `log=`, `movers=`, `movekeep=`, `moveluma=`, `movedist=`, `depth=`, `spec=`, `specrough=`, `rrmin=`, `motiondist=`, `ptscale=`, `ptjitter=`, `sunacc=`, and the denoiser's below). Profile spans (`RX_VK_PASS_TIMING=1`): `rt path: ...`.
- **P2: the lights** (`lights=1`, the default; `RX_VK_RT_PT_LIGHTS`, `_CANDS`, `_LIGHTGAIN`): the grid's lights of the cell a pixel's place is in (the lights we make from glowing materials: lanterns' glass, window panes) and the
  game's lamp list (up to 64: torches, the fairy) are the candidates of a **reservoir** (resampled importance sampling): `cands` (4) candidates are drawn uniformly from the cell's lights and the list, each weighed by its unshadowed
  contribution `luma(incident) * N.L * unit`, one is kept (weighted reservoir sampling, no reuse between frames: the accumulation does that), its shadow ray is traced (the Lamps picture's: its start, stop and mask), and its diffuse
  and highlight (the game's GGX lobe, `rt_di_def.comp`'s functions) are scaled by `total * mean target / target` (the estimator is unbiased). **One shadow ray for the lights a pixel a frame**, plus the sun's and the sky's: three rays a
  pixel without a bounce. Units: a light of ours is in the picture's units (`rt_di_policy.h kInjectScale`, the lantern pass's), a game's lamp in the light block's units like the sun's, times the calibrated factor; `lightgain` on both.
  **A pixel on an emitter's own surface keeps the game's colour** (a lantern's glass, a window pane: the glow is not in the guides): the pixel's place inside a sphere light's radius (x 1.15) or on a pane's plane within 8 cm
  and its extent. The emitters are lit by the reservoir only and never counted again as glowing surfaces (a bounce ray that meets one brings its albedo lit like any surface, no emission), so **a grid light is counted once**.
  The lantern lights' deferred pass **stands aside** on the frames the picture shows (it would add the same light on top); on the frames the picture is held back (the camera moves) it runs as before. The game's lamp list and the grid
  are read for bit 64 on its own (`rt_di_policy.h lamp_list_wanted`).
- **What the other rows do under the mode.** The mode overwrites the colour of the covered pixels, so everything that only changes the game's own lit colour there is overridden and nothing of it is counted twice: the AO and sun
  shadows (they write the light mask the lit programs read), global illumination (it changes the lit programs' ambient), the reflections (the specular lookup of the lit programs), the lamp shadows; they still act on the pixels the mode
  leaves (no guide, the water, glass, particles: **the reflections stay on for the water**) and on every frame the picture is held back. Global illumination's capture of the lit colour keeps whatever the scene's colour is
  at its time. The one that adds on top and must not is the **lantern lights' deferred pass**: it stands aside as above. The picture does not depend on bit 8, 4, 2, 1 or 16 being on or off.
- **The calibration's and the ambient's diagnostics** (the status line, from the day run's questions): the **game's own lit colour's mean luminance over the covered pixels** (it must not change when the mode changes: a change would mean the
  game's colour follows our output), the **ambient the game's colour implies** where the sun does not light a pixel (its lit luminance over the albedo's, p10 .. p90) against **what the cube gives a lit program's diffuse lookup along the
  normal** (the blurriest level, decoded) and the light block's hemisphere colours and ambient scale: the baked probe, not the cube, is the game's ambient where the sun does not reach, so the picture's shadows are dark until the bounce (P3)
  and the sky carry what the baked probe did; the **fog's two samples are both taken after our pass** (just before and just after the composite), so the composite's effect is measured on the same image; `over 0.999` and `0.9999`
  count the far pixels where the sky's own pixels may be though their depth is not 1.
- **P3: one bounce** (`bounce=1`, the default; `RX_VK_RT_PT_BOUNCE`, `_BOUNCEGAIN`, `_BOUNCEAMB`, `_HIT`): the cosine-weighted ray of the sky term, where it meets a surface, brings **that surface's own light**: its colour (with
  `RX_VK_RT_HIT=1` the game's own from the hit records: the program's residual, a mesh card's or the ground's texture, the one colour texture; else the instance's mean albedo, as the reflections' flat hits have it) lit by the sun (a ray to a
  point of its disc) and one reservoir light (a ray), plus `bounceamb` times the cube's diffuse light along its normal (0 by default); the primary's diffuse is its albedo times that. A ray that escapes still takes the sky. So shadowed
  ground is lit by what the sun lights. **Rays a pixel a frame: 5** (the sun's, one light's, the bounce ray, the hit's sun and the hit's light), plus the hit's colour's reads. A hit's radiance is held at 32 (a fire fly's cap). The hit
  path needs the records, the residuals and the bindless table: **every object is checked before it is taken**, and anything missing makes the bounce use the mean albedo (said once, again when the reason changes; the status line says
  which). `bounce=0` is P2's pass.
- **The per-pixel reset** (`movers=1`, the default; `RX_VK_RT_PT_MOVERS`, `_MOVEKEEP`, `_MOVELUMA`, `_MOVEDIST`): the accumulation image is three planes wide here (five with P5, below): the mean and its count, then at +width the surface the history
  belongs to (the distance to the eye, the normal's x and y, the albedo's luminance) and at +2 width a restart flag and the game's own lit luminance. A pixel whose distance changed by more than `movedist` (1 %), whose
  normal moved by more than 0.2 or whose albedo's luminance changed by more than 0.12 **restarts at once** (a hard reset: its history is of another surface, so keeping any of it would be the smear). That covers a mover's
  own pixels and the background it uncovers (the background's pixel changes its distance). Two softer cuts keep at most `movekeep` (8) frames: a pixel with a restart flag among its four neighbours three texels away
  from the frame before (the mover's edge, where its bounce light and soft contact shade fall), and a pixel whose **game colour's luminance** changed by more than `moveluma` (35 %, against at least 0.05): the game's own
  shadow of a mover moving over still ground. The cost is noise on those pixels for a few frames instead of a ghost; the still world keeps its accumulation. The status line counts the three: pixels restarted, cut short beside
  one, cut short by the game's colour. The neighbours' flags are read as the pass writes them (no ordering between pixels), which only moves a cut one frame.
- **The menu row** (Graphics tab, after the lantern lights): **Ray tracing: path-traced (preview)**, Off / On, saved like the others, **read once at the start** (a change applies after a restart, as the lamp shadows' row does;
  the preset leaves it alone). It sets RX_VK_RT's bit 64 where `vk_rt_scene.cpp`'s `mode()` composes the bits (one marked word there); `RX_VK_RT` itself, when set, wins over the rows as ever. The help says: the sun, the sky, the
  lamps and one bounce, added up while the camera stands still; the game's own picture while it moves; movers grainy for a moment, not smeared; left out: sky reflections in smooth surfaces, water, glass and particles, pixels
  with no guide, any noise filter; needs ray tracing; takes the lantern lights' place. The switches and the control file's words stay for tuning, live.
- **The hit records come on with the mode.** The bounce's colour from the game's textures needs the instances' records (`hrec::wanted()`): with bit 64 on and `RX_VK_RT_HIT` **unset** they are made (set `RX_VK_RT_HIT=0` to
  forbid them: the bounce then uses the instances' mean albedo, the status line says why). The cost is what `RX_VK_RT_HIT=1` costs on its own: the recipe analysis of each lit program the first time it is drawn (one hitch a
  program), a record per instance when its slot is written (one in 16 frames) and a look after each kept one every fourth frame, the game's textures held in the bindless table (slots kept in use, a texture the game
  would have let go of stays a little longer), and the record and residual buffers. The pass's own cost with the hit's colour is the `-DHIT` build's (about 2.5 ms more than without, at the reflection pass's measure).
  Nothing forbids it that we know of: the device must have the bindless limits (`rt_bindless`), else the status line says the bounce takes the mean albedo.
- **P4: further bounces and a specular ray** (`depth=3`, `spec=1`, `specrough=0.4`, `rrmin=0.1`; `RX_VK_RT_PT_DEPTH`, `_SPEC`, `_SPECROUGH`, `_RRMIN`). `depth=1` is P3's one bounce exactly. The sky term's ray, where it
  meets a surface, brings that surface's light (P3); from that surface a path goes on with a cosine ray, up to `depth` bounces. **Russian roulette**: before each further ray the path survives with the chance
  `clamp(the largest part of the product of the albedos met, rrmin, 1)` and what survives is divided by it, so the mean is the same and the dim paths (a dark surface after a dark surface) end early; a ray that meets
  nothing adds the sky at the path's weight, a surface it meets adds its light (the sun and one reservoir light, as the first hit has them) at the path's weight, capped as the first's is. The status line counts the second
  bounce's hits, the roulette's kills and survivors, and says the rays a covered pixel took. A hit's normal is the triangle's where the build has position fetch (the micromap and cut-out builds), else the ray's facing
  (`-dir`): the cosine ray from such a hit is about right on walls facing the pixel and wrong on a floor seen edge-on; the status line's `hits by` text says which builds are in use. **The specular ray**: a
  surface whose roughness is below `specrough` and that has full guides gets **one more ray**, in a GGX-sampled mirror direction (the half vector drawn from the distribution; the weight `F G v.h / (n.v n.h)`, at most 4):
  the sky where it escapes, a hit surface's light where it meets one; the sun's and the lamps' own highlights stay analytic (the reservoir), so a mirror ray that meets only the sky is the smooth surface's sky
  reflection, and one that meets a wall is its lit colour. **The reflection buffer's pass stands as it is** under the mode: the path pass writes the whole colour of every pixel it covers (full guides, the sky's and
  the emitters' excepted), so what the buffer gave those pixels is overwritten, not added to (no double count), while water, glass, particles and the pixels without guides, which the path pass leaves as the game drew
  them, still take the buffer's reflections. It costs its own time under the mode and there is no per-pixel way to skip it; the specular ray is the path-traced mode's answer where the pixels are ours.
  **Rays a covered pixel a frame**: the sun 1 (where it faces the sun), the reservoir light 1, the sky term's 1, the hit's sun and light 2 = about 5 with one bounce; each further bounce is a ray and its two shadow
  rays, taken with the chance the roulette gives (about 0.3 to 0.5 on ordinary albedos): at `depth=3` about 5 + 3 x 0.4 + 3 x 0.4 x 0.4 = 6.7; the specular ray adds 1 (a sky escape) or 3 (a hit) on the smooth
  pixels only. The first and second bounce rays of a pixel are the cost; the pass was 18.1 ms in the day run (24.7 fps) and 8.2 ms at night with one bounce: the estimate for `depth=3` is about 1.3 times that, 20 to 25 ms
  and 10 to 11 ms, with the smooth surfaces' ray on top; **not measured** (`depth=1 spec=0` is P3 and the A/B).
- **P5: the diffuse and the specular signals apart, in a denoiser's shape.** The pass keeps, besides the picture's running mean, **this frame's own samples** (not accumulated: a denoiser does its own history) in two planes
  of the accumulation image (it is six planes of the scene's width side by side, `rt_pt_policy.h kPlanes`: the mean and its count, the surface the history belongs to, the restart flags, the diffuse signal, the
  specular signal): **plane 3: the diffuse irradiance with the albedo taken out** (the sun's, the lights', the sky's and the bounces' light; `radiance = albedo x it`, the albedo being the guides') **and the diffuse ray's hit
  distance** in the alpha; **plane 4: the specular light divided by the specular albedo** (the split-sum fit of the BRDF's integral, `F0 A + B`, Karis; the highlights of the sun and the lamps and the specular ray) **and
  the specular ray's hit distance** in the alpha. A hit distance is in metres, 1000 where the ray met nothing or the pixel had no ray of that kind (a rough surface has no specular ray). The picture is
  `albedo x diffuse + specular`, as before: the same sum, now kept apart. With the guides' normal and roughness, the albedo, the depth and the specular albedo (the view below) they are what NRD, DLSS Ray
  Reconstruction and FSR Ray Regeneration take; **nothing is bound to a denoiser yet** (motion vectors, which they also need, are the game's TAA's and are not tied in), and the views show the signals as they are.
  **Views** (`view=` live, `RX_VK_RT_PT_VIEW`; shown on the covered pixels while the picture shows, the rest the game's): `diffuse` (the irradiance, Reinhard), `specular` (the demodulated specular, Reinhard),
  `distance` (red: the diffuse ray's `1 / (1 + t)`, green: the specular's; 1 is a hit at once, 0 none), `specalbedo`, `diffalbedo`. The status line gives the mean hit distances.
- **D0: motion vectors for the covered pixels.** The pass finds where each covered pixel's surface was in the frame before: its world place (the depth and this frame's `inv_view_proj`) through the **game's own previous
  view-projection** (`View::prev_view_proj`, as drawn, jitter included: the same matrices the upscalers' motion is made of), and the previous eye. This is the right source here; the unmerged `rt::guides()` of
  `feat/rt-gi-denoise` (`vk_rt_guides.cpp`, `rt_guides.comp`) makes the same arithmetic into a texture before the first lit draw for GI, which this pass does not need (it runs at the fog's composite, with the depth
  and the matrices at hand, and takes the motion in the pass that uses it), and its file would clash by name with our guide buffers' `vk_rt_guides.cpp`. **Movers**: an actor's own motion is drawn by the upscalers' chain after the
  lit draws, so it does not exist at the fog's composite; a mover's pixel reprojects as if it were still, lands on a surface that is not its own, and the validity tests below throw it out (it starts again, as the per-pixel
  reset has it). The surface stamps (distance, normal x y, albedo's luminance) are kept for the frame before and this frame in two planes by the frame's parity, so a pixel is tested against what the frame before had
  at the place it came from: the distance to the previous eye within `motiondist` (3 %: a slanted surface changes within a texel), the normal within 0.2 and the albedo's luminance within 0.12. The status line counts, with the camera
  still or moved: covered pixels with their place on the screen before, those with the same surface there, those that moved by over half a texel, and their mean shift. The view `motion` shows red and green as the shift (grey:
  none, 32 texels a full step) and blue where the surface there is the same. The accumulation image is six planes wide now (the mean, two stamp planes, the flags, the two signals: 96 bytes a texel, 157 MB at 1707 x 960).
- **D1: the mode's own denoiser, on the two signals** (`denoise=1`, the default; `RX_VK_RT_PT_DENOISE`, `_DNPASSES`, `_DNCAP`, `_DNKEEP`, `_DNFADE`, `_DNCLAMP`, `_DNSIGL`, `_DNSIGZ`, `_DNSIGN`, `_DNVIRTUAL`,
  `_DNVIRTUALROUGH`; live words `denoise=`, `dnpasses=`, `dncap=`, `dnkeep=`, `dnfade=`, `dnclamp=`, `dnsigl=`, `dnsigz=`, `dnsign=`, `dnvirtual=`, `dnvirtualrough=`). Files: `rt_pd_policy.h` (the rules),
  `shaders/rt_pd.comp` (three builds, `rt_pd_build.sh`), the passes in `vk_rt_path.cpp` after the trace pass. **With it the row shows the mode's picture while the camera moves**; `denoise=0` is the old behaviour (the game's picture
  while the camera moves, the mean restarting when it stops, the picture after `settle` frames). Per frame, in this order:
  1. **Temporal pass** (`rt path denoiser: the temporal pass`). The trace pass's two signals of this frame are blended into their history. A pixel's place in the frame before is its world place (the guides' distance along
     the view ray) through the game's previous view-projection (D0). The history is **four bilinear taps around that place, each kept only where the surface there is the pixel's own**: the stamp of the frame before has
     a distance within `motiondist` (3 %) of the distance to the previous eye, a normal within 0.2 and an albedo luminance within 0.12; the weights of the taps kept are renormalised, and a pixel with less than 5 % of a
     texel's weight kept starts again. **What it rejects**: a mover's pixels (their place in the frame before is another surface or the background), an uncovered surface, a disocclusion (the background a mover leaves),
     a surface whose albedo changed, anything off the screen. **What it keeps** for each signal: a running mean of at most `cap` frames (`dncap` 8 while the camera moves, `cap` (1024) while it stands) with its length per
     pixel, and the luminance's first two moments (they give the variance). **The specular history** of a surface rougher than `dnvirtualrough` (0.4) is looked for at the **virtual place**: the view ray as far as the surface
     plus the reflected ray's hit distance (the point where the reflection seems to be, behind the mirror), reprojected; there the tests are the normal (0.1) and the albedo only, since the mirror pixel the reflection was
     seen through is a different texel of the same plane; where that finds nothing the surface's own place is tried. **The firefly clamp** (`dnclamp` 4): once a history is 4 frames long a sample whose luminance is above
     its mean plus `dnclamp` standard deviations (and a tenth, and 0.02) is scaled down to that: the night picture's lone bright samples (the reservoir's strong picks, a ray that met a lamp's glass). Before 4 frames the
     filter has them. The variance the filter reads is the history's (over the frames it has) from 4 frames on, else the 3 x 3 neighbours' raw luminance's.
  2. **Filter** (`dnpasses` 3 steps, `rt path denoiser: the filter` each): an a-trous wavelet on both signals, 5 x 5 taps 1, 2, 4 texels apart (the B3 spline), each tap weighted by the distance (`dnsigz` 2 % of the
     distance, growing with the offset in texels, so a slanted surface passes), the normal (`dnsign`: the cosine to the 64th power) and the signal's luminance in the signal's own standard deviation (`dnsigl` 4, plus 2 % of
     the luminance); the variance is filtered with the squared weights. The specular filter also takes the roughness difference and is faded out below roughness 0.35 (a smooth surface's reflection is not blurred).
     **It is stronger where the history is short** because the variance of a short history's mean is large and the luminance edge widens with it.
  3. **Composition** (`rt path denoiser: the composition`): the filter's share falls away as the history grows, from all of it up to a quarter of `dnfade` (64) frames to none at `dnfade`, a smooth step
     (`rt_pd_policy.h filter_share`); then **the albedos are put back**: `albedo x diffuse + specular x the specular albedo`, into the scene's colour of the covered pixels (the others are the game's).
  **How a moving picture and a still one meet.** The history is the same running mean as before; only its cap changes with the camera. While it moves the cap is 8 frames, so the picture follows it. On the **first
  frame it stands** the histories are cut to `dnkeep` (2) frames (what they carried was resampled, so blurred), then the mean goes on with weights 1/3, 1/4, ... up to 1/1024: the carried part is 2/(2 + n) of it after n frames,
  under 1 % at 200 frames, and nothing is restarted, so there is **no jump**. The filter's share is what the history length leaves it (all of it at 16 frames, none at 64), so the long still picture is the mean of the
  signals times the albedos, which is what the mode showed before D1 (the sum is the same). A sun, size, lights or asked reset restarts the histories (`reset`: they are not read); the camera moving no longer does.
  **Views** (`view=`): `history` (red: the diffuse history's length, green: the specular's, 64 frames a full step), `valid` (red: the diffuse history's kept weight, green: the specular's, blue: the pixel's place is on
  the screen; made by the temporal pass), `fdiffuse`, `fspecular` (the filtered signals, Reinhard). The status line gives the share of pixels whose diffuse history was carried, their mean length, the specular found at
  the virtual place and at the surface's own, none, and the samples cut. **Memory**: besides the six planes of the trace pass's image, the history (RGBA32F, 4 layers, 64 bytes a texel), the moments (RGBA16F, 2 layers) and the
  filter's signals (RGBA16F, 4 layers): about 180 MB more at 1707 x 960 (and the six planes are 157 MB) (`rt path denoiser` cannot run, and the mode shows only while the camera stands, if they are not made). **Cost** (estimate, not measured): the
  temporal pass is 4 + 4 history taps and about 30 image reads a pixel, each filter step 25 taps of two signals, so the four to five passes are a few milliseconds together at 1707 x 960 on a PC GPU (the trace pass is 13 to
  30 ms); the passes' spans are in `RX_VK_PASS_TIMING=1`'s names above.
- **The Ray tracing: show row and its key (F8) hide the mode.** With the row Off the pass stands aside as the other parts do (`rt_toggle.h hidden(mode(), opts.rt_shown)`): at the top of `at_fog`, before anything is
  written, so the game's own lighting is the picture (the other parts hide as they already do), the lantern lights' pass does not stand aside (no picture of ours has the lights), and the top level, which the scene builds
  whatever this does, is there for showing again at once. **The accumulation and the denoiser's histories are kept**: nothing is cleared or written while it is hidden; the stamps' parity and the history's follow the pass's own
  runs (`k.runs`), not the game's frame number, so the last run is the previous one however many frames were hidden. Showing again with the camera where it was goes on from the same history; with the camera moved while hidden
  the accumulation restarts as it does for a camera that moved, and the denoiser's histories are not read once.
- **The status is several lines.** The log cuts a line at about 1,030 characters, so the status (`rt_pt_policy.h status_lines`) is written as a line for each group, each under 900 characters and each starting with `vk: rt path:`:
  the coverage and the light block; the calibration; the game's own colour, the ambient and the fog; the picture and the resets by reason; the lights; the lantern pass and the bounce; the per-pixel reset; the paths and
  the hit distances; the motion; the memory of the accumulation (drift); the denoiser. The test builds the worst case and counts the characters.
- **A light that moves is no restart.** The game's clock moves the sun all the time (its colour changed in the fourth digit a minute: 8.131, 8.122, 8.119), and the first rule (a relative 1e-4 of the direction, 1e-3 of the
  colour) sent the whole picture back to one sample every few minutes. Now (`rt_pt_policy.h`, `reset_between`, `drift_update`, `drift_cap`, `lights_change`): **a jump restarts**: the direction by more than **3 degrees**
  (`kSunJump`; a time skip) or a colour component by more than **a third of itself** (`kColourJump`, a factor of 1.5), the sun known and not known, an area change of the lights (a switch of the lights or the bounce,
  a list or a grid that appears or goes, a count that moves by more than a quarter), a size change, an asked reset. **A slow change shortens the memory instead**: the change of the sun a frame is smoothed over about ten
  frames, and the accumulation (and the denoiser's histories) may remember no more frames than those in which the light moves **0.1 degree** (`kSunTol`) or **a hundredth of its colour** (`kColourTol`), at least 16 (`kDriftFloor`)
  and at most `cap`; at 1e-5 radians a frame that is about 170 frames, and the game's clock (a minute for 0.1 % of the colour) leaves all 1,024. **A small change of the lights** (a count by at most a quarter, at least two)
  cuts the history to **32 frames** once (`kLightsKeep`), so the new light blends in over about a second. The status line's `memory:` line counts: the smoothed drift, the memory now, the frames it was held below the cap,
  the frames the sun changed without a restart, the cuts for the lights, and the restarts for a jump of the sun and for the lights.
- **N1: the denoiser plug-in** (`denoise=2`; `RX_VK_RT_PT_DENOISE=2` at the start, `denoise=2` live; `RX_VK_RT_NRD_DLL=<path>`). A production denoiser (NVIDIA's Real-Time Denoisers, ReBLUR on the diffuse and the specular
  signal) in place of D1, **from a DLL that is not part of the game**. Files: `rt_nrd_shim.h` (the plain C interface of the DLL, ours), `rt_nrd_policy.h` (the rules: the checks of what the DLL describes, the camera's
  matrices as it takes them, the encodings, the words), `vk_rt_nrd.h` and `vk_rt_nrd.cpp` (the loader and everything Vulkan), `shaders/rt_nrd_front.comp` and `rt_nrd_back.comp` (built by `rt_nrd_build.sh`), a few lines
  in `vk_rt_path.cpp` that hand over. **The licence.** The library is under NVIDIA's RTX SDKs licence, which says an application may not use it "in any manner that would cause it to become subject to an open source
  software license" and may not "copy, sell, rent, sublicense, transfer, distribute, modify, or create derivative works of any portion of the SDK" except as the licence grants (object code, in an application with
  material additional functionality of its own). This tree is GPL-3.0-or-later, so **nothing of the library is in it: no source, header, binary or shader** (`tests/test_rt_nrd.py` checks the files of ours for its headers,
  its namespace, its notice and its function names). The library lives outside, with a small shim DLL beside the game that links it and speaks `rt_nrd_shim.h`: the DLL says what the denoiser is made of (its compute
  shaders as SPIR-V, the images it keeps, its two samplers, its constant block) and gives each frame's dispatches; **this tree makes the Vulkan pipelines, images and descriptor writes from that and records them**. The shim's
  source is not here either (it includes the library's headers); a player who wants the plug-in gets the library from its public repository, builds it with the shim (Visual Studio 2022, CMake 3.30 and Ninja; the
  library's own build fetches its shader compiler; the library's default encodings, a static CRT so the DLL needs no runtime beside it) and puts `longshot_nrd.dll` beside the game's `longshot.exe`, or names it with
  `RX_VK_RT_NRD_DLL`. Whoever distributes that DLL does so under the licence's terms (its notice, its credit, its limits), not this tree's. **Without the DLL, or when it does not match, or fails, the mode says so once
  in the log (`vk: rt nrd:` and `vk: rt path: denoise=2 (the plug-in) cannot run`) and `denoise=1` runs, as before.**
  **A frame**, in `at_fog` after the trace pass: `rt path nrd: the front pass (the inputs)` writes the plug-in's inputs, the plug-in's dispatches follow (about 7 in the steady state, 31 on the first frame after a restart,
  each named in the profiler by the plug-in's own name, a full barrier after each), `rt path nrd: the back pass (the albedos, the picture)` puts the albedos back and writes the scene's colour for the covered pixels. The
  front pass needs the surface stamps (`movers`, on by default), like D1. **What is mapped to each input:**
  | the plug-in's input | image (ours) | from |
  |---|---|---|
  | motion, 2.5 dimensional | RGBA16F | the surface's world place (the depth, `inv_view_proj`) through this frame's and the frame before's view-projections without the upscaler's jitter (the frame before's are what this module kept of its last run; a gap of more than two frames, or none, restarts the history); xy: uv before minus uv now, z: view depth before minus now |
  | normal and roughness | R32_UINT, read as 10-10-10-2 | the guides' normal and roughness, packed as the library's encoding 2 (the shim reports the encoding it was built with: the host refuses any other) |
  | view depth | R32F | the world place through the view matrix: negative (the camera looks down -z); 1e7 where there is no guide (past the denoising range: not denoised, not written) |
  | diffuse signal | RGBA16F | the trace pass's diffuse irradiance (albedo out) as Y, Co, Cg, the hit distance normalized as `(a + view depth * b) * lerp(c, 1, curve(roughness 1))` (a, b, c: the plug-in's defaults 3, 0.1, 20, or `nrdhita`, `nrdhitb`, `nrdhitc`; the same three numbers go to the plug-in) |
  | specular signal | RGBA16F | the specular light (specular albedo out) likewise, the surface's roughness in the curve |
  | the plug-in's two outputs | B10G11R11 (both) | read by the back pass: Y, Co, Cg to linear, then albedo * diffuse + specular * specular albedo (rt_pd.comp's composition) |
  **Where an input is weaker than the library wants**: a character the game moves has **no motion of its own** (the trace pass has no per-object motion; the game's actor motion is the upscaler's chain's): its pixels are looked
  for where a static surface would have been, so they restart often and the 2.5 dimensional depth delta, which the library uses to tell such a pixel, is only the camera's; a ray that leaves the scene has the
  hit distance 1000 (`kNoHit`), normalized to 1, which is right for the sky and wrong for an enclosed room's ray that met nothing within the ray's reach; the hit distance is that of the **first bounce** (the library
  asks for exactly that, and for the in-lobe distance, which a cosine-sampled diffuse ray and an unsampled specular one are only roughly); the second diffuse bounce's light is in the signal but its distance is not; every
  pixel has one diffuse and one specular sample and no probabilistic lobe choice, so the hit distance reconstruction (`nrdreconstruct`) is off; there is no history confidence input and no material id (the two bits of
  the normal's last channel are 0). **Switches** (live in `RX_VK_RT_PT_CTL`; at the start `RX_VK_RT_PT_NRD_<NAME>`): `nrdaccum` (frames of the longest memory, the plug-in's 30), `nrdfast` (6), `nrdstab` (63: the
  stabilized memory), `nrdfix` (3), `nrdfirefly` (1), `nrdreconstruct` (0), `nrdprepassd` and `nrdprepasss` (the pre-pass's radius in pixels, 30 and 50; 0 off), `nrdblurmin` (1) and `nrdblurmax` (30), `nrdhita`, `nrdhitb`,
  `nrdhitc`, `nrdresponsive`, `nrdlobe`, `nrdrough`, `nrdplane` (the plug-in's own names for them are in its defaults), `nrdretry=1` (once: lets the plug-in's objects go, forgets a refusal and tries again, looking for the DLL again if it was not found; a failure is otherwise for the life of the process), and `nrdvalidate=1` (the library's debug layer, an RGBA8 image made when first asked for, over the
  covered pixels: the view shows where the history is long (violet) and where it was rejected). The views `fdiffuse` and `fspecular` (14, 15) show the denoised signals as D1's do; the trace pass's own views and `valid`,
  `history` (1 to 13) show their own picture and the back pass leaves it. **Memory** (the status's `images:` line counts them too; the line `denoiser plug-in on (...)` says the dispatches of the last frame, the frames run,
  the time the objects took to make, and the megabytes): at 1707 x 960 the plug-in's own images are **109.4 MB** (13 permanent 65.6, 8 transient 43.8) and ours (motion 13.1, normal 6.6, view depth 6.6, two signals in 26.2, two
  out 13.1) **65.5 MB**, 175 MB in all (D1's three images are 183 MB, and are let go after 300 frames of the plug-in's use); at 1280 x 720 they are **61.5 MB** and 36.9 MB, 98 MB in all; the debug layer adds a texel's 4 bytes.
  The plug-in's objects are made when `denoise=2` is first wanted at a size (the pipelines, the samplers, the rings and the constants' set once, the images at each size), the images let go at a resize (after the 8 frames
  every image waits), everything after 300 frames of no use (`denoise=0|1`, the mode not `sun`, or off). **What only the GPU shows**: whether the library's shaders run on this driver at all (they need storage image access
  without a format and the extended formats; the log says if the device lacks them), that the matrices' conventions are right (the validation layer's viewZ and motion views), that the packing is read as meant, and the picture.
  **Fewer rays** (not built). The library takes half the samples as a checkerboard (its `checkerboardMode`): each pixel traces one of the two signals, on a pattern that alternates with the frame, the noisy inputs are packed
  into the left half of their images (one input texel is two screen pixels) and the library reconstructs the full picture; or it denoises at a lower resolution (`rectSize`, the guides downsampled) and the
  application upscales the result. What the trace pass would have to change: trace the diffuse path on one colour of the pattern and the specular light (the sun's highlight, the lights' highlights, the smooth surface's ray)
  on the other, each pixel's light terms for its lobe only; write the sample at the packed place; the front pass packs the inputs and the shim passes the mode and the frame's parity.
- **What the mode allocates, and when** (the status's `images:` line counts the images made, freed, waiting to be freed, and the megabytes held and waiting). At the scene's size W x H (1707 x 960: 1.64 million texels; 1280 x 720: 0.92):
  | image | format and layers | bytes a texel | 1707 x 960 | made | freed |
  |---|---|---|---|---|---|
  | accumulation | RGBA32F, 6 W wide | 96 | 157 MB | the first run, and at a resize | at a resize (8 frames later), and when the mode has been `off` 300 frames |
  | history | RGBA32F, 4 layers | 64 | 105 MB | the first frame the denoiser is wanted at a size (not before: `denoise=0` never takes it) | at a resize, after 300 frames without use (the mode not `sun`, or `denoise=0`), and with the accumulation's |
  | moments | RGBA16F, 2 layers | 16 | 26 MB | with the history | with the history |
  | filter signals | RGBA16F, 4 layers | 32 | 52 MB | with the history | with the history |
  Made once at the first run and never freed: the counters' ring (8 x 2,560 bytes), the calibration (64), the frames' ring (8 x 512), a stand-in buffer (256), a 1 x 1 stand-in cube. Views of the game's colour and depth
  (one for each, kept by the image's handle) go when any texture is destroyed. **A flip**: `denoise=0|1` remakes nothing at once (the images stay for 300 frames; after that `denoise=1` makes them again, cleared);
  `off` then `sun` remakes nothing within 300 frames and everything after (the accumulation starts again); the Ray tracing: show row (F8) frees and makes nothing (the point of it); a resize lets all four go and
  makes the accumulation at once and the denoiser's three when wanted. **The deferred free** (`free_dead`) lets an image go when the game's frame number (`texture_frame_no()`) has advanced 8 frames since it was let go, and
  runs once a frame at the fog's composite's first call: in a stretch with no fog composite (a menu, a cutscene) nothing is freed and nothing is made, and the waiting images (at most one resize's, 340 MB at 1707 x 960)
  stay until the world is drawn again. None of this grows with the time the mode runs. What does grow in a long session is the scene's instance store and its bottom levels, which the hit records (switched on by the
  mode unless `RX_VK_RT_HIT=0`) keep rows of: run once with `RX_VK_RT_HIT=0` to tell the two apart.
- **The bindless table and the hit records.** The table (`rt_bindless`) has at most 8,192 slots (`kMaxSlots`, fewer by the device's update-after-bind limits; the status says how many are in use and the capacity). A slot is
  given to a texture a hit record names and let go when nothing touched it for 8 frames (a kept record touches the slots of its textures every fourth frame, so a large instance store holds many). `texture #N refused: not
  uploaded` is a texture the game has not uploaded yet (or rendered by the GPU, a cube, sparse): not the table full; the table full is `the table is full` (counted as `full` in the status: a count of refusals, not of
  frames) and is asked again each frame (the hit records' texture cache is cleared at each frame's begin). **What the bounce does without a slot**: the record has no texture, the hit's colour is the instance's mean albedo
  (`mean albedo` in the bounce's counters: the share of hits by it against by a residual or a texture says how often), the picture a little flatter at those hits and nothing else changes.
- **The late probe** (`RX_VK_RT_PT_LATE=<frames>`): see the eyes, below.
- **Link's eyes.** The mode replaces the colour of every covered pixel with `albedo x diffuse + specular` from the guides. A pixel is covered when the **last lit draw that stored guides there** had every guide; the guides
  are written by the patched lit programs (`vk_rt_guides.cpp`), **unless the draw blends** (it binds the scratch set: a blended draw must not replace the opaque surface's guide behind it), and a program that is not a
  lit one has no guides to store. So a layer drawn **over** the face after it, **blended or by a program with no guide**, changes the scene's colour and leaves the face's guide: the mode then shows the face's
  albedo times the light and the eye is gone. That is what the code says the eyes can be: (1) a blended lit draw (an eye decal with alpha, a second layer: the recipe analysis calls them second layers), (2) a program with
  no guide stores (an unlit or cut-out eye program drawn after the face), (3) a coplanar opaque decal whose guide stores race with the face's (the file's own note: two coplanar surfaces may race, the stores not ordered
  by the rasterizer). The code cannot tell which; **the probe does**: with the camera on Link's face, `RX_VK_RT_PT_LATE=3` logs, for 3 frames, at the fog's composite, **the draws before it that write colour and do not
  store guides** (`late probe`): program key, patched (a lit program) or not, blended with its factors, depth test, write and function, polygon offset, alpha to coverage, colour mask, scissor and viewport, and the count;
  with the number of draws that did store guides. A small group of blended or not-patched draws in the world pass is the eyes (the coordinator can then hide that program or ask for its recipe). **The rule to build once it
  is known**: a pixel whose final colour was written by a draw that stored no guide keeps the game's colour; the way is a marker the guide-less draws leave (the blended ones can bind a set whose F0 and flags image is a
  marker image of the scene's size, so their stores mark the pixels they touch, and the trace pass leaves marked pixels as the game drew them); not built before the run says which of the three it is.
- **Two cost levers** (live words, `RX_VK_RT_PT_CTL` and the environment twins, sticky like the others; a change restarts the accumulation; the status line names them when they are off their defaults).
  **`bouncealpha=exact|bits|none`** (`RX_VK_RT_PT_BOUNCEALPHA`) and **`specalpha=`** (`RX_VK_RT_PT_SPECALPHA`), default `exact`; **`flatfrom=N`** (`RX_VK_RT_PT_FLATFROM`, 0..8, default 0 = never).
  | ray | `bouncealpha` | `specalpha` | `flatfrom` |
  |---|---|---|---|
  | the first sun ray from the surface, the reservoir's shadow ray from the surface, the sky ray when the bounce is off | no | no | no |
  | the diffuse bounce ray from the surface, and the ray of every further bounce (traversal) | yes | no | no |
  | the sun ray and the light's shadow ray cast from a bounce hit, at every depth | yes | no | no |
  | the specular ray (traversal), and the sun and light rays cast from its hit | no | yes | no |
  | the colour of a diffuse bounce hit at depth N or more (1 is the first hit) | no | no | yes |
  | the colour of the specular ray's hit | no | no | no |
  **What the cut-out test is in this pass** (as built first; `sunalpha` below adds a build with the game's texture for the sun's rays, and the defaults of `bouncealpha` and `specalpha` are `bits` now): the trace pass is not built with `EXACT`, so a ray that has the test (`RT_PROCEED` in the build for a device with no micromaps and cut-outs by their bits) offers each cut-out
  triangle as a candidate and the baked coverage bits decide whether it is solid: there is **no texture lookup** in it. So `exact` and `bits` are the same here (the pass as it was, bit for bit; `bits` is accepted for
  the words' sake), and the lever is `none`: the ray is flown with the Opaque flag (and in a build with micromaps without theirs), the cut-outs are solid to it, no candidate is offered and `rayQueryProceedEXT`
  runs no loop body. (I chose the ray flag over skipping the loop after the fact: the hardware then never stops for the candidates, which is what the time is.) **What to expect**: the candidate loop is the cut-outs'
  third of the pass (24.3 to 16.4 ms with `RX_VK_RT_ALPHA=0` on the measured square), nearly all of it in the bounces, so `bouncealpha=none` should give back most of that third (the first bounce's and the further
  bounces' traversal, and their shadow rays, are the rays that start in foliage and fences); **in the picture**: leaves, grass cards, fences and railings are solid to the bounce rays, so they cast a full block of
  indirect shadow and bounce a solid colour where there should be gaps (the light under a tree is darker and flatter, a fence's bounce is a wall); the primary rays still see the holes, so the shadow of a leaf on
  the ground by the sun stays right. `specalpha=none` is the same for the reflection of foliage in smooth surfaces (a solid hedge in a mirror): few pixels, small saving.
  **`flatfrom=N`**: the hit record has **no colour of its own** (its fields are the coordinate's stream, the colour texture's slot, the residual and the recipe's textures); the flat colour there is is the **instance's mean
  albedo** (`materials.m[record]`, the instances' baked average colour, scaled by `pt.bounce.w`), which is what the bounce already takes where a record is missing or unusable and what `RX_VK_RT_HIT=0` gives every hit,
  so this lever takes no colour that is not there already. From depth N a hit skips `rt_refl_hit_albedo` altogether: the ray cone's width, the record's kind, the residual or the texture's coordinate (UV
  interpolation through the soup or the vertex streams), the mip choice and the bindless fetch. **What to expect**: with the hits' texture work being what `RX_VK_RT_HIT=0` removes (the measured second and third
  bounce costing almost nothing without it), `flatfrom=2` should take most of the textured hits' time past the first bounce at the price of the colour of the second bounce's surfaces being their average (a painted
  wall or a mosaic floor seen in a bounce is one flat colour, not its pattern: the bounce light's tint is right, its detail is not), and `flatfrom=1` makes the first hits flat too, which is `hit=0` for the bounce.
  The counters count a flat hit as a hit by the mean albedo.
- **The indirect light at a lower resolution** (`ptscale=1|2|4`, `RX_VK_RT_PT_PTSCALE`; the Graphics tab's row **Path tracing: indirect resolution**: Full, Half (default), Quarter; `ptjitter=1`, `sunacc=<frames>`; applies at once, no restart
  of the game, the accumulation and the plug-in's history start again). **It applies only while the plug-in denoises** (`denoise=2`, the plug-in ready): otherwise the pass runs at full size and the status line says
  `indirect light at full size (1/2 asked for: it needs denoise=2 with the plug-in running)`. The word wins over the row; the row is saved in `longshot_options.ini`.
  1. **Full size, every pixel, every frame, not through the denoiser: the sun's direct light.** The full-size pass (`rt_pt.comp`, kind 0 of its block) classes the pixels, measures the calibration, stamps the surfaces and,
     for a covered pixel, traces the sun's one shadow ray and makes `albedo x the sun's diffuse + the sun's highlight` whole into **plane 0** of the accumulation image (the denoise=0 picture's mean is not there with
     denoise=2). `sunacc=N` (N over 1) makes it a running mean of at most N frames while the camera stands (and restarts a pixel whose surface changed as the stamps tell): not a filter, the mode's own accumulation; the
     moving picture's penumbra noise is left to the upscaler. Default 0: this frame's alone.
  2. **At the scaled size (ceil(W/S) x ceil(H/S)), one sample for each block of S x S pixels**: the scaled pass (kind 1 of the block, the same pipeline, `scaled_pass` and `indirect_light`) takes the block's **sample pixel**
     (the centre-most one, (S/2, S/2) in the block; with `ptjitter=1` it moves through the block by the pass's run number in an R2 low-discrepancy order) and traces there: the lights' direct light (the reservoir and its shadow ray),
     the sky's diffuse with its bounces (Russian roulette as before) and the specular ray, into the two signals with their hit distances, planes 3 and 4 at the scaled coordinates. The guides are those of the sample
     pixel. A sample pixel the full-size pass did not cover (no guide, the sky, an emitter) gets nothing and is not denoised. The random numbers are drawn for the scaled pixel.
  3. **The plug-in runs at the scaled size**: its instance and images are made for it (a change of S, or of the scene's size, makes them again, through the deferred teardown, and restarts its history: `ni.restart`). Its
     inputs (`rt_nrd_front.comp`) are the scaled signals with the motion, normal, roughness and view depth **of the sample pixel**. Its settings are the plug-in's own unless a `nrd*` word says otherwise: with the sun
     out of its signal nothing here overrides its pre-pass or blur (the earlier advice `nrdprepassd=0 nrdblurmax=8` was for the sun in the signal at S = 1).
  4. **The jitter it is told** (`ptjitter`, or not: the centre-most pixel is not the scaled pixel's centre either): the camera's own jitter in scaled pixels plus **the sample's place against its scaled pixel's centre**, `(offset + 0.5 - S/2) / S`
     in x and y, in pixels with x to the right and y down. **Assumptions**: the plug-in's jitter is the sample's place against the pixel's centre in those axes (so the two add), as `jitter_pixels` gives the camera's, whose
     sign is itself not verified; the previous frame's offset is remembered for `jitter_prev`. If the sign is wrong, the picture with `ptjitter=1` shows a crawl at edges and the default (no jitter, a constant offset)
     is a constant half-pixel-ish shift of the bounced light, which the bilateral upsample hides.
  5. **Back to full size** (`rt_nrd_back.comp`): each pixel takes the scaled outputs of the four samples round it (a bilinear weight over the samples' places, which are the blocks' sample pixels), each weighed again by how
     well its sample agrees with the pixel (the stamp's distance within 2 % of the pixel's, the normals' cosine to the 32nd), a joint bilateral upsample; where none agrees (the weights sum under 1e-4), **the nearest covered
     sample** (the largest bilinear weight); then `picture = sun + albedo x diffuse + specular x specular albedo`, and what the plug-in's composition leaves (the pixels that are not covered keep the game's colour).
  6. **Views at the scaled size**: `diffuse`, `specular`, `distance`, `specalbedo`, `diffalbedo` (6 to 10) are the traced signals, each sample a **block** of its pixels' size (blocky: they show what is traced and given to
     the plug-in); `motion` (11), `cover`, `ratio`, `albedosun`, `sky`, `visible` (1 to 5) are full-size, from the full-size pass; `fdiffuse` (14) and `fspecular` (15) are the denoised signals **upsampled**; the new view
     **`sun`** (16) is the full-size sun plane; `history`, `valid` (12, 13) are the denoise=1 engine's. The per-pixel reset's counters (`movers`) and the counters of the full-size pass count full-size pixels; the rays a covered
     pixel takes (`about N rays a covered pixel`) is the rays of both passes over the covered full-size pixels, so it falls with S.
  7. **`depth` is 2 by default** (was 3).
  **What to expect**: rays a covered pixel are about `1 + (R - 1) / S^2`, R the rays of the indirect light and the sun together at S = 1 (about 6 at depth 2 with a light kept, about 10 in the enclosed street of the measured 52 ms):
  S = 2 about 3.3 against 10, S = 4 about 1.6 (the street's pass about 52 -> 18 -> 9 ms, plus what the full-size pass costs without rays and the plug-in's 1.4 ms, which falls to a quarter and a sixteenth too). **Memory** (ours
  and the plug-in's own inputs and outputs, 40 bytes a texel at the signals' size; its pools scale the same way: take the `pools` of its log line at S = 1 over S^2): the accumulation image (six planes, 96 bytes a full
  texel) does not change with S, 88 MB at 1280 x 720 and 157 MB at 1707 x 960 (planes 3 and 4 are only used at the scaled size: 2 x 16 bytes a full texel are idle, a saving left for later); the plug-in's inputs and
  outputs: 37 / 9.2 / 2.3 MB at 1280 x 720 for S = 1 / 2 / 4, and 66 / 16 / 4.1 MB at 1707 x 960. **What it costs in the picture**: bounced light and the lights' light come from one pixel in four (sixteen) and are
  spread by the denoiser's filter and the bilateral upsample: thin shadows of the bounced light, small lit corners and the lamps' light on a narrow object blur a little; edges between surfaces are kept by the
  depth and normal weights; the sun's light and shadows are exact at every pixel.
- **With the mode on, the other parts do not run.** The mode's picture has their light itself: its sun ray is the sun shadows' and the ambient occlusion's, its bounces the global illumination's, its specular ray the reflections', its
  reservoir the lamps' and the lantern lights'. `mode()` (`vk_rt_scene.cpp`, one marked line: `rt_di::path_run_bits`, rt_di_policy.h) turns **RX_VK_RT's bits 1, 2, 4, 16 and 32 off whenever bit 64 is on; bit 8, the reflections, stays when it was asked for** (the pond's water at night lost its traced reflections when it went too: water is a blended lit surface that the mode does not light, so it keeps the game's picture with the reflections of bit 8, until the mode traces water itself; the Ray-traced reflections rows do not show the "not running" line; the first status line says so), so the
  passes, the lit programs' patches (the global illumination's, the reflections', the lamps'), their rays and their images are not made: the frame does not pay the about 12 ms they cost beside the mode. `RX_VK_RT_PT_ALSO=1`
  keeps them beside it for an A/B. The first status line says once which bits were asked for and which run (`vk: rt path: RX_VK_RT bits asked for 63 (...), running 64 (path-traced): ...`).
  **What the mode reads is not made under another bit**, checked in the code: the game's lamp list (`lamp_list_wanted`: bit 64) and the grid of the lights we make (the emitters follow the list's switch), the guides (the
  patched lit programs' stores and the pass's image are asked for by bit 64: `vk_rt_guides.cpp`, `vk_progcache.cpp` take `guides_on()`), the hit records (`hrec::wanted()` follows the mode's bit), the bindless table (prepared by the
  records), the cut-outs' bits (`RX_VK_RT_ALPHA=1`, `hit::wanted()`: a switch of their own), the scene's top level and the instance store (neither reads a bit; the store's static shadow map casters and the
  sun's cascade draws are captured from the game's draws whatever is on, and the mode's sun rays use the instance mask that includes them), the view's matrices and the sun's direction (`mask_note_draw` takes them from the game's
  scene block for every part, then the mask pass returns at once with no bit of its own). **The Ray tracing: show row and F8** (`hidden(mode(), opts.rt_shown)`) act on the mode alone and show the game's own picture, which is
  then also the game's own ambient occlusion, shadows and lighting (the parts that would hide are not running). **The Ray tracing: view row and F7** list the views of the parts that run: Off, the lamp list's Lamps picture
  (the list is read), and the guide buffers' views (Normal, Normal-map detail, Roughness, Albedo, F0, Guide coverage: bit 64 turns the guides on); AO, Sun shadows, GI and Reflections are not offered (their bits are off),
  and a row that held one of them moves on to the next that can be shown. The other Ray tracing rows keep their saved value and say, on the line under their help, that they are not running while the path-traced row is On
  (`hn_pt_aside`; not with `RX_VK_RT` set without bit 64, or with `RX_VK_RT_PT_ALSO=1`).
- **The lamp agent's panes and the lights' cut and floor in the path mode.** `shaders/rt_lights_panes.glsl` is included after `rt_lights.glsl`. **`panes=point`** (the lamp agent's word in its control file, read through
  `emitters::panes_point()` into the frame block each frame: `lightx.x`; the pass has no push constants): the shadow ray of a pane light (`rt_pane_count`) goes to **`rt_pane_target_sample`**, a random pane by area and a
  random point of it, ended `kPaneFront` (5 cm) in front of the pane's plane, and **is not stopped short** (`pane_visible`: the same start rules, the end the target itself); for the primary surface's reservoir pick, for the light
  sampled at a bounce hit and at the specular ray's hit (they are the same function). A light with no pane, and `panes=centre`, are today's `lamp_visible` with its stop, bit for bit. **The two cosines and the strength are the
  group's centroid's**, as in the Lamps picture and the deferred way: so that the A/B isolates the shadowing. For a sampled point on a pane the cosine at the receiver and the light's distance would differ a little
  (a window some metres from the centroid), which would change the brightness as well as the shadow; I kept them so the owner sees only what the rays change. The random numbers are `square(g, salt + 20)` (the point) and
  `+ 21` (the pane): the pass accumulates, so a random point per frame averages to the pane's soft shadow.
  **The lights' relative cut and floor** (`lightcut=<share>` 0 to 0.25, `lightfloor=<share>` 0 to 0.1, `RX_VK_RT_PT_LIGHTCUT`, `_LIGHTFLOOR`; default 0 = off = today; a change restarts the accumulation; suggested to try:
  `lightfloor=0.005` and `lightcut=0.05`, the deferred way's own defaults). With RIS only a few candidates are looked at, so `est_sum = total x the candidates' mean weight` stands for the sum of all the cell's lights'
  weights. **The floor**: a pixel whose `est_sum` is under `lightfloor` times the luminance of **its own game colour** (the scene's colour as the lit draws left it) takes **no light and traces no ray** (the
  deferred way's `floored`); by day, where about 400 lights are in the grid and every pixel keeps one, the pixel's own colour is large and the lights' weight small, so this is the lever. At a bounce hit it is not applied
  (the hit's own colour is not known). **The cut**: a kept light under `lightcut` times `est_sum` is **traced by chance**, with the probability of its share over the cut, and the light added with the inverse weight: unbiased, the
  rays fewer, the noise a little more (the deferred way's cut is deterministic and adds the left-out lights with the traced ones' mean visibility, which a single RIS pick cannot). **The status** says what "pixels with a light
  kept" does not (it counts any cell with a light): `the lights' effect: of the N pixels with a light kept, G gave at least X % of the pixel's own colour` (the floor, or 1 % with none), the pixels the floor left out, the kept
  lights the cut did not trace, the shadow rays that went to a pane.
- **The sun is outside the denoiser at every scale while denoise=2 runs.** At scale 1 the sun's direct light was in the same diffuse signal as the bounce and NRD's own blur washed its shadows out (the owner's pictures of
  2026-11-17: a tree's shadow a soft blob, characters nearly without shadows). Now `denoise=2` always **splits** the light (`scaled.w` of the trace pass's block: 2 for the full-size pass, 1 for the indirect pass): the full-size pass
  makes the sun's direct light alone into plane 0, and the indirect pass (lights, bounces, specular ray) runs at the scaled size, **at scale 1 too** (a second dispatch at full size, sample pixel = pixel); the back pass adds
  plane 0 once (`nf.scale.w`). The sun is in no signal, so it is not counted twice; `denoise=0` and `1` keep everything in the one pass and the sun in the diffuse signal as before. A change between the engines restarts the
  accumulation (plane 0 is the running mean there, the sun here). `view=sun` shows the plane (it shows the full-size sun at every scale); the status line says `the sun's direct light at full size, outside the denoiser`.
- **Late layers (Link's eyes), the owner's pictures of 2026-11-17.** In the mode the eyes are flat pink discs with the right outline (`owner-eyes-pt.png`), the eyebrows and the mouth are right, Navi's wings are gone and her body a
  white blob; the game's own picture (F8) has irises, highlights and wings. So the pixels of the eyes are **covered** (a guided draw stored a guide there, a flat pinkish albedo, the eyeball's base) and a **later draw** put the
  rest of the picture there (the iris and the highlight, the wings): the mode replaces a covered pixel's colour whole with `albedo x light`, so whatever a later draw wrote over it is lost. The code can say which draws can do
  that: a draw that **blends** never stores guides (a lit draw binds the guides' scratch set), and a program that is **not a lit one** has no guide store at all. What it cannot say is which of them the eyes are.
  **The probe that was built answered nothing**: its one run (`play-1117-084613`, `late probe, frame 7230`) is the frame the game goes from loading to play (`control: state loading -> play at frame 7230`, the Deku Tree
  area, 10 guided draws, and 128 x 128, 320 x 180 and 640 x 360 draws that are cube maps and half-size passes, not the scene's), and the probe listed every colour-writing draw whatever its target.
  **Now**: (1) the probe lists only draws whose viewport is the scene's, with how many guided draws came before the first of each group (a decal over a face comes after the face's own), and is **startable live**: `lateprobe=<frames>`
  in the control file logs the next frames (`RX_VK_RT_PT_LATE` is the same at the start): stand with Link's face in the picture, write `lateprobe=3`, and the groups after the face's guided draws are the candidates;
  (2) **`probepixel=x,y`** (fractions of the picture, `RX_VK_RT_PT_PROBEPIXEL`; `probepixel=off` is any word that does not parse) puts a line in the status with what the guides hold at that pixel (the flags, the roughness,
  covered or not, the albedo, F0) beside the **game's own colour** there: at an eye and at the skin beside it the two lines say whether the eye pixels have a guide that is not the face's (the eyeball's own, flat) and what the
  game drew over it; (3) **the fix for the part the code can do**: a blended draw of a lit program now binds a guide set whose F0-and-flags image is a **marker** (RGBA8 of the scene's size, cleared with the guides), so it
  marks the pixels it touches (its flags in the alpha) and stores no guide; **`latekeep=1`** (default **off**: not known to be the eyes' draw; `RX_VK_RT_PT_LATEKEEP`) runs a small pass (`rt_pt_mark.comp`) before the trace
  pass that takes the guide out under every marked pixel, so that pixel is not covered and **keeps the game's colour whole** (the game's lighting there, not the mode's): no per-program list, one cheap pass. **What it does
  to other blended lit draws**: water, glass and translucent lit surfaces (they marked nothing before and were lit as the opaque surface behind them) keep the game's picture, with the game's own lighting; a decal's
  transparent corners, where the draw wrote a fully transparent texel without a discard, are marked too, and show the game's lighting of the face instead of the mode's (a faint edge; alpha-tested decals do not have it).
  Eyebrows, mouths and blob shadows that are blended lit decals keep the game's colour; **not covered**: a draw by a program that is not a lit one (particles, Navi's wings, unlit eyes) leaves no marker: for those the probe's
  list says which they are, and the same marker would need a store in their programs (a patch like the lit programs'), which is not built before the probe has named them.
- **Late layers, the general fix** (`latecopy=0|1`, default **on**; `RX_VK_RT_PT_LATECOPY`; view `late`). The owner's tools on 2026-11-17: at an eye `flags 3, covered, guide albedo 0.349 0.176 0.102, the game's own colour 0.025 0.062 0.141`
  (the iris), on the skin beside it `0.451 0.310 0.165` and `0.3125 0.1797 0.09375`: the eye pixel carries the face's guide and the game's colour there is the iris, painted by a **later draw by a program that is not a lit one**
  (the probe's candidate: `79323d04f98f23d3`, blended src 5 dst 6, depth test, polygon offset 7: a decal), which no marker can see (`latekeep=1` did not bring the eyes back; it stays, default off, as a source for what it can
  see: a blended lit draw; with `latecopy` on it is redundant for the picture, since the copy catches those draws as well, and it uncovers the pixel whole). **How**: the scene's colour is copied **at the first late draw
  of the frame** (a draw that writes colour into the scene's target and stores no guides: a program that is not a lit one, or a blended lit draw, after at least one guided draw) and again **at the fog's composite**; a covered
  pixel whose two copies differ was painted by the late draws, and the last pass of the picture (`rt_pt_late.comp`) puts the change into the mode's colour M, per channel, with one continuous rule:
  `final <= before: M x final / before` (the late draw darkened or recoloured: an alpha-blended decal, a blob shadow, smoke: the exact limit of a multiply), `final > before: M + (final - before)` (the late draw added
  light: a glow, an additive particle, Navi's wings: the exact limit of an add); at `final = before` both give M, so the rule is continuous; a pixel no late draw touched has the same bits in both copies and is not written. The
  iris above: before the skin `0.3125 0.1797 0.09375`, final `0.025 0.062 0.141`: red and green scaled by 0.08 and 0.34, blue added by 0.047: the mode's lit skin becomes about the iris, still lit by the mode's light.
  **Where the copy is taken**: `before_late_draw` (vk_rt_path.cpp), called from `guides_before_draw` (vk_rt_guides.cpp, ours) next to `after_draw`: **no hook line outside our files**; `pt_note_draw` (the existing hook) now also
  records the draw's state for it (key, blend, patched, depth state). The pass is ended there (the same `end_pass` the fog's composite uses), a compute copy of the scene's colour in its own format (the same bits)
  runs, and the draw goes on; **a frame with a guided draw after the copy** has its rule switched off (counted: `frames had a guided draw after it`): the pixels that draw painted are their own, and a ratio of them against
  the first copy would be nonsense; in this game all 47 guided draws come first. **Cost**: two full-size copies (R11G11B10F) and the last pass, about 0.1 ms each at 1707 x 960, and the render pass broken once; 8 bytes
  a texel (13 MB) of images; nothing at all in a frame with no late draw. Not applied when the picture is not shown. **What it does to the things that are neither eyes nor glows**: dust and smoke (alpha-blended, grey):
  over a lit surface they darken by the ratio or add the difference in the channels where they are brighter, the mode's lit colour under them kept, as the game's under theirs; blob shadows (a multiply): exactly their
  ratio on the mode's colour; water spray, particles, the lens flare when drawn before the fog (additive): the difference added; water and glass as lit blended draws: their effect over the opaque surface behind them
  is taken over the same way (before, they were erased by the mode); a late draw's transparent texel that wrote the same colour changes nothing. The mask: `view=late` (grey a covered pixel the rule left, red a channel scaled,
  green a channel added, yellow both); the status says the frames the copy was taken, the frames with a guided draw after it, the covered pixels looked at and changed by each branch.
- **The probe's scene-size filter** (the 128 x 128 groups were let through) now decides by the **draw's own target**, not the viewport state (a pass that sets a smaller scissor under the scene's viewport state, or none, was
  taken for a scene draw): `before_late_draw` has the target, and takes only draws whose target is the scene's colour image at the scene's size.
- **The emitter's own surface** (`on_emitter`, the pixels the mode leaves the game's colour as the glow). For an area light it was a disc about the light's centroid, within 8 cm of its plane and `0.8 sqrt(area) + 5 cm`
  of the centre: for a merged group of windows a round patch of the wall, at dusk, round every lit window (`disc-0.png`; gone with `lights=0`). Now an area light that **carries its real panes** (`rt_pane_count`, up to
  `kPatchesMax` = 8 of a group, the largest by area) is tested **inside one of them**: within 6 cm of the pane's plane, and in its half-axes `|s| <= 1` and `|t| <= 1` with a margin of 3 cm; the **disc is kept only for an
  area light that carries none** (a light the pane builder did not make panes for), and **not at all when panes exist**, whatever the group's centre says. A window past the 8 a group carries is not found, so its glass is lit as a
  surface (no glow); the light record does not say how many windows the group has beyond those carried (`panes=N(+M not carried)` is in the emitters' report), so the shader cannot keep a disc for them without bringing
  the patch back. **The loop reads the first 32 lights of the pixel's cell** (`min(cell.y, 32)`): in a cell with more (about 400 lights are in the day's grid), a window's light past the 32nd is never tested, so its pixels are not
  the glow and are lit as a surface: that is why a window's glow can be there from one angle and gone when looking further up (another cell, another order); with the test exact it matters for the glass only, not for a patch of
  wall, and raising the number costs a read of 80 bytes a light a covered pixel, which was not measured.
- **The reflections beside the mode: what they need, and what they cost.** The reflection buffer's passes and the lit programs' reflection patch are chosen by bit 8 (`mode() & kRefl`) alone; what they read the alone-rule left
  alone (the scene's top level and masks, the view's matrices; the guides stay on for bit 64; the roughness row `opts.rt_refl_rough` is read live, not by a bit): nothing they need was taken away; the rule removed bit 8 and with it
  the pass. **Cost**: the patch puts the ray-traced lookup in the lit programs' fragment shaders, so a smooth **opaque** pixel the mode overwrites (a polished floor) still pays for its reflection rays; with the owner's
  `Reflections: max roughness` at Low only water, glass and polished metal trace (a few percent of the pixels in the scenes seen); the lookups on the covered surfaces are wasted time that only a skip inside the patch
  (a per-draw switch on the guides' coverage, a hook in the lit programs) could save; not built. **To do water properly later** (a proposal): (1) **a second guide layer for the topmost blended lit surface**: the patched
  lit draws that blend store, in a second set of images (as the marker's set is), the normal, the roughness, the depth and the game's blend factors (the source and destination factors, and the alpha the program outputs: a
  texture's, a constant, a vertex colour's); (2) **a reflection ray shaded like the specular ray's hit**: from the water's pixel along the mirror direction of its own normal (the second layer's), the hit lit by the sun
  and one light as `specular_ray` does, the sky where it escapes, weighed by Fresnel with the water's F0, into the specular signal of the denoiser at that pixel (the water's guides for NRD's normal and roughness
  there, the opaque surface's hit distance for its diffuse); (3) **the game's refraction kept from the picture underneath**: the pixel under the water is the mode's picture of the opaque surface, composed with the blend
  the second layer recorded (`result = underneath x (1 - alpha) + water colour x alpha`, with the reflection added to the water colour), so the late layers' copy (before and after) already gives the part of this that is the
  game's (its alpha and its colour) and the mode only adds the ray-traced reflection and the opaque surface's own light; the refraction's offset (the game samples the picture under it displaced) stays the game's, being in the
  copy. The first step that would show something: (2) alone with the water's normal read from the game's picture (no second layer: the opaque surface's normal under it would be wrong, a flat up vector is right for a pond).
- **The sun's cut-outs by the game's texture** (`sunalpha=exact|bits`, default **exact** when the exact rows are there; `RX_VK_RT_PT_SUNALPHA`). The owner's trees: the mode's shadow a nearly solid mass with a few holes and
  straight-edged black patches, the game's finely dappled, with `RX_VK_RT_ALPHA=1`. The path pass exists only with `-DALPHA` (the baked bits in the ray's loop), so the sun's ray decided a leaf card by the **coarse baked bits
  alone** (a card's triangle has 4^level micro-triangles, level 3 to 5, and the bits were baked from the texture at that coarseness). Now there is a **second build of the hit's pass with `-DEXACT`** (two of them, with and without
  position fetch, `rt_pt_build.sh`): the bindings are the hit's with the **exact rows' buffer at 16** between the cut-outs' tables (14, 15) and the hit's records and residuals (17, 18); the bindless table is its set 1 as the hit's
  (`RT_BINDLESS_DECLARED`: `rt_refl_buf_hit.glsl` declares it first, `rt_alpha.glsl`'s EXACT part uses it); the pass takes it when the hit's pipeline is in use, the cut-outs' bits are (no micromaps), `alphax::variants()` says the exact
  rows are wanted and have a table, and `sunalpha` is `exact`. A candidate in a cell the bits cover is then **looked at in the game's texture at the candidate's own point** (`rt_alpha_texel`, the older passes' test: the same rows,
  `RX_VK_RT_ALPHA_CTL`'s `exact=` flips the rows' own switch live, bit 0 of their header, and the pass follows it). **Which rays**: the **primary sun ray** (`sun_escapes`), the **lights' primary shadow ray** and a **pane's** (the same
  call, `pane_visible`, with the same mode) take `sunalpha`; the **bounce's rays and the specular ray's** take `bouncealpha` and `specalpha`, whose **default is now `bits`** (the baked bits alone, the way the pass always did: the
  texture on every bounce ray is the cost the owner measured the candidates at); `bouncealpha=exact` gives them the texture too. A ray of mode `bits` in an EXACT build uses `pt_solid_bits`, rt_alpha.glsl's decisions without its texture part;
  in the other builds `exact` and `bits` are the same loop. **Cost**: one texture fetch per cut-out candidate the sun ray meets at a pixel (a few at most under a tree), at full size; the bounces cost what they did.
  **Why whole triangles come out black rather than coarse**: from the code, three classes, in the order of how likely they are here. (1) **An instance with no bits is opaque**: a cut-out draw whose bits are not baked yet is
  not FORCE_NO_OPAQUE, so the ray takes its whole card at once, with no candidate (`hit::Why`: `kWaiting` the frame's budget of bakes is used and its turn has not come; `kNoTexture` its alpha texture is not there yet; `kArenaFull`;
  `kNotInFamily` its program's coordinates are not found; `kSkinned`; `kNotBaked`): with `RX_VK_RT_KEEP=300` bottom levels (and their bakes) go and come, so more cards are waiting at any time; `RX_VK_RT_ALPHA_CENSUS=1` lists them
  by class (that count is the scene's, the shader cannot see an instance that offers no candidate). (2) **A candidate confirmed for want of bits**: past the cap of 64 candidates a ray, an instance past the table's length, a level or
  a triangle out of range, a word past the arena: the shader counts these (`confirmed solid for want of bits`). (3) **A texture the table refused**: an exact row with no slot (the texture not uploaded, a cube, sparse) or of a kind with
  none: the bits decide, coarsely (`with an exact row and no texture the table could lend`), counted; and `no exact row` (a cell the bits cover but the draw has no record) is counted too. The status's `the sun's cut-out
  candidates` line says how many of each the sun's rays met (the candidates they met, so a class (1) card, which gives none, shows only in the census).
- **Emission at a hit** (step 2b of the PT's lighting by the materials' own glow; `emission=0|1`, default **1**; `emisclamp=<luminance>` 200, `emisgain=<x>` 1; `RX_VK_RT_PT_EMISSION`, `_EMISCLAMP`, `_EMISGAIN`). The owner's
  decision (2026-11-17): a path tracer lights by the emissive materials, not by stand-in lights. A path that lands on a glowing surface takes its glow: at **every bounce hit and at the specular ray's hit**
  `hit_emission(record)` adds `throughput x Le`, `Le` being **the emission record** `materials.m[4096 + record]` (`rt_scene_emission.comp`: the glow's colour from the draw's words times the mean of its mask texture, `a` 1 a glowing
  material, 2 a tinted program's: both are taken, a record with `a` 0 is none), times the gain, its luminance **held to `emisclamp`**; the hit's lit part keeps the old 32 cap and the emission is added after it (the
  throughput is what the path carries: the first hit's has none, a further one's is the albedos' product, as the lit part's). The record is a mean (A1 of the lamp agent's fact sheet): the **textured emission is not built**;
  `hit_emission` marks the place, where the hit pipe has a recipe for the record, for the second residual (the emission tree, class `solid`) evaluated at the hit's coordinate. **Counters** (the status's `the light is made of`
  line): the hits that carried emission, their mean luminance after the clamp, the largest single value before it, the covered pixels that showed their own. **NRD's anti-firefly** (`nrdfirefly=0|1`, the plug-in's setting;
  the default is the plug-in's own, not read here): a spatial outlier filter on the noisy input that limits a pixel much brighter than its neighbours to their range; it takes the isolated spike a small bright emitter gives, and
  with it some of the energy of a source that is rare by nature, so it makes a lantern-lit night darker as it makes it calmer; `emisclamp` is the cap that is ours and keeps the energy under it.
- **The pixel that shows a glowing surface, and the lights off** (step 3; `emission=1`; `lights=0|1` default **0** now, `emispattern=<x>` 2). With `lights=0` (the owner: "for PT no lights, full emission of the materials") the mode makes no
  stand-in light and reads no light grid or list: `lights_reservoir` returns at once (the candidates are 0), the panes' rays, the cut and the floor, the grid's cells and `on_emitter` cost nothing; `lights=1` brings the
  reservoir back for the A/B. **What a covered pixel's own emission is**: `pixel_emission` shoots **a short ray from the eye along the pixel's own ray, to just past its place** (`dist x 1.003 + 2 cm`), takes the nearest
  instance there and its **custom index, which is its material slot**, and reads `materials.m[4096 + slot]` (the same record the hits read). **Chosen over a slot id stored by the lit programs** (B2(a)): the slot is a property of the
  draw, which the fragment module does not hold (the patch would have to be given it as a per-draw word and the programs' layout changed), and a new target (R16, 2 bytes a texel: 3.7 MB at 1707 x 960) would cost every guided
  draw a store of its own; the ray costs **no memory, nothing in the lit draws, and one short coherent ray per covered pixel** in the full-size pass (it also gives the triangle and the barycentric coordinates, which the
  textured emission needs later). It finds only what the top level has (the lit and depth-writing draws; the bulbs, flames and Navi are blended draws that are not in it: they stay the game's, through the late copy). **The
  composition** is `emission + albedo x light + specular` with the emission **outside the signals and the albedo**: denoise=2 adds it to the sun plane (plane 0: "the direct light at full size"), denoise=1 stores it in plane 0 and
  the composition adds it, denoise=0 adds it to the colour the mean averages. **A patterned glow** (the temple's stained glass): the record is a mean, so a pixel's emission is the mean times **the game's colour over the mean**, at most
  `emispattern` times (default 2; 0 the flat mean): at night, where a window's own glow is most of the game's colour there, this gives the pattern back; by day, where the game's colour is mostly its lighting of the glass, the factor
  also carries that lighting (and the record is the lamp agent's to zero when the glow is off, so the factor is multiplied by nothing). A stable per-slot mean of the game's colour (the right normalisation) needs a reduction over the
  screen per slot and a frame of latency, with a new binding in every build of the pass, and would flicker as a window goes off the screen's edge: not built; **B2(b), cloning the emission tree for class `solid`** into the lit programs
  (or its evaluation at the hit through the recipe's second residual) is the exact way: about 30 programs' trees, a fifth attachment or a second residual per hit; it is what the marked place in `hit_emission` is for. `on_emitter`
  (the stand-in lights' disc and panes) is **gone from the mode when emission is on**; with `emission=0` it is as before (with `lights=1`). The status says which: `the light is made of the emission alone, no lights` or `the
  stand-in lights and the emission`. **Check (a), `sky_cube`**: it is the environment cube the lit programs bind (the fragment stage's `ColorCube`, found by the descriptor), the game's **reflection probe with the surroundings in it** as
  its lit draws sample it (a diffuse lookup at the blurriest level, a specular one by roughness), decoded `rgb x pow(a, k) x s`; the mode samples it at level `sky_level` (2) along the escaped rays because the game's own ambient
  is that cube's blur and the mode's sky must be the sky the game lights its world by. **Whether the sun's disc or glare is in it cannot be told from the code** (the cube is rendered by the game): if it is, an escaping ray near the sun's
  direction takes the sun's glow at level 2 (blurred into a patch) in addition to the sun's own ray: look at `view=sky` (the cube along the view rays at that level) for a sun; a clamp of the cube's brightness near the sun would be the
  cure. **Check (b), the sun's direction**: it is the game's own (`mask_note_draw`: the cascades' matrices in the scene's block, minus the depth row, turned to the world; the same as the light direction the mask's combine reads from its
  fragment buffer); the sky the cube shows is the game's, drawn by its own sky parameters, which are not read here: that the two agree is likely (the same time of day) and not proved; the status line's `sun read (colour ...)` and
  `view=sky` beside the shadows show it.
- **Measured emission** (`emismeasure=0|1`, default 1; the interface written against, not yet provided by the scene). The emission record is written only by #727's glow family and the rupees; our window class (about 90 % of the Market's
  emissive area) has none, and its fold is an upper bound, not a mean. **The game's own picture says how bright a glowing material is**: for each covered pixel whose material slot has an emission record (`a > 0.5`),
  `pixel_emission` adds the game's colour at the pixel to the slot's sums (the calibration buffer's words after its 16 floats: 4096 slots x four words, red, green and blue x 16 as fixed point and the pixel count, then 4096 x four
  words of running means and a weight); `rt_pt_slots.comp`, after the trace pass, one thread a slot, folds them into the slot's running mean (a fifth of the new mean while the slot was on the screen, all of it the first time), keeps
  the mean of a slot that was not (its weight ages 0.5 % a frame, to nothing in about 800 frames) and clears the sums; the means are read by the hits (`measured_emission`). **The interface the scene must provide**: in the record
  `materials.m[4096 + slot]`, **alpha 3 = "a glowing class that is on now and has no mean of its own"** (our window-program set, while the emitters' own rule says its glow is on: not dropped as dim), **rgb = an upper bound for
  the class per channel (0 = none)**; **alpha 0 when it is off** (the time of day, as the lamp agent already does for a dead glow). For a slot of alpha 3: a hit takes the slot's measured mean (times its weight, each channel held to the
  bound), and a covered pixel takes **the game's colour at the pixel itself** (the pattern for free), held to the bound. The glow family keeps its record (alpha 1 or 2), and **the status line compares the two** for the family slots
  measured this frame (`measured emission:` line: the records' mean luminance, the measured one, their ratio): if they agree the measurement can replace the record everywhere. **The error**: the game's colour of a lit window holds
  the game's lighting of the glass too, `albedo x ambient` (and a sun glint on the glass, which is why the pixel's emission is held to the bound and to `emisclamp`); at night, with the glow several units against an ambient of a
  few tenths and a glass albedo of 0.1 to 0.3, that is a few percent of the glow and **subtracting it is not worth it**; at dusk it is larger and the class gate (alpha 3 only while the glow is on) is what keeps a sunlit
  window by day from being measured: **a surface that is merely bright in the sun is never measured as emission, because nothing but a slot the scene marked alpha 3 takes the game's colour as its glow** (the sums go to every record
  slot for the comparison, but only alpha 3 uses them). Unlit glows that are in no instance (bulbs, flames) stay out: they are the step after the triangles.
- **The reflections stand aside where the mode lights the pixel** (`reflskip=0|1`, default 1; RX_VK_RT_PT_REFLSKIP). With bit 8 beside bit 64 every lit program traced its reflection for every pixel, and the mode then overwrote the opaque ones: measured at the Market's
  centre at night, the row at Max, 55 to 61 ms a frame with the game's passes 45.8 and all the ray tracing 5.5, and 21.0 ms with the reflections off live: about 40 ms of rays for pixels the picture does not show. Now a lit draw that **stores guides** (an unblended
  lit draw into the scene, `rt::guides_store`: the draws the mode covers) binds the reflection's set with **the frame block's slot 0**, the block of zeros that "off" already is (`eye.w` 0): the lookup returns the game's before any ray. That is a
  dynamic offset of a descriptor the draw binds anyway, so nothing is recompiled or relinked and **nothing changes with the mode off or hidden**: the decision is made at each draw's recording (`path::reflection_skipped`: the mode on, the Sun
  mode, the picture shown the frame before or this one, the Ray tracing: show row not hidden, `reflskip` 1), so F8 gives the opaque pixels their traced reflection again at once (with everything else of ray tracing hidden, the game's own). Off it is one
  load of a flag in the bind of a draw that has the traced lookup. The blended lit draws (water, glass, translucents) are not skipped: they trace as before with the user's rows. The reflections have no history of their own (one ray a pixel along its own vector: "no noise, no
  history"), so pixels that stop being traced cost it nothing; its kept picture (the lit colour for the next frame's rays) is still made. **What it does not do**: a guided draw whose guides are partial (shading only, no albedo: not "covered") keeps the game's cube there, the mode leaving its colour as it is
  (one class: the status line's "shading only" share). **The buffer way** (`RX_VK_RT_REFL_WAY=buffer`) has the waste too but not the few lines: it stores a request for every pixel and a blended draw reads them at its reflection's virtual position, so a skip there
  would take the opaque neighbours' requests from the water's reflection of them. It is left as it is. The status line's second line says the reflections' rows (`Ray-traced reflections`, `Reflections: max roughness` with its value and the limits it sets) and the count of draws skipped.
- **Which instances the mode's rays meet** (`suncards=both|cascade|visible`, default `both`; RX_VK_RT_PT_SUNCARDS). The sun's ray, the sky's escape ray, the lights' shadow rays, the bounce's hit ray and the eye ray of the pixel's own emission use the mask 0x9f, which holds both leaf sets: the camera's cards (kFoliage 0x10) and
  the cascades' (kCascade 0x08 with kCaster 0x80, 0x88: another level of detail, once for each cascade that holds the leaf), and every caster the game only keeps for its shadow map (kCaster 0x80: what the scene's pre-pass drew before and is out of view now, the cascades' solids); the game's shadow map holds the cascades' alone.
  **A ray's mask is an intersection test (ray AND instance), so it can drop a class bit but not "instances that also have bit 8"**: `cascade` takes kFoliage out (0x8f: the camera's cards go, the cascades' stay) and made no difference in the owner's check (the cascades' cards alone cast the solid mass: noted, no action);
  `visible` is the mask without 0x88 (0x17: opaque, cut-out, skinned and the camera's foliage): **no instance that exists only for the shadow map**, neither the cascades' cards nor the remembered casters. A `camera` value (the camera's cards without the cascades') was proposed and cannot be a mask: 0x97 still meets the cascades' cards by
  their 0x80. It would need a rule in the candidate loop reading the instance's mask from the record (a candidate costs a record read); it is not built, and the word is ignored. **What `visible` costs**: what the camera drew before and has left (a building behind the camera, a wall round the corner) is kCaster now, so it stops casting
  shadows and bouncing light into the view; trees seen from the camera cast through their camera cards only (0x10, cut by the bits). The bounce's hit ray follows the same word (a bounce ray that meets a caster shell the camera never shows is as wrong as a sun ray that does). **The hit records of such casters**: the records are made from the
  lit draw of the geometry (`hrec::lit_draw`); a caster that was never drawn lit has none, and its hit takes the mean albedo of its slot or the first slot's (the status line's "the mean albedo" count of the bounce's hits), so its colour is a guess in any case. The mask is a ray's, not an instance's: the store's rows are the same,
  a change restarts the accumulation and places the stored rows again, and the status line says how many instances the choice leaves out, of those placed this frame, and in the frame that placed the most since the word changed (all rows placed again).
- **Emissive sampling** (step 4; `emitsample=0|1`, default 1 with `emission=1`; `emitcands=<1-16>` (4), `emitcut=<x>` (0), `emitgain=<x>` (1); view `emitdirect`: the emissive triangles' direct light alone, at the scaled pixels). At a primary surface (the scaled pass) and at every bounce hit, `emissive_direct` (`rt_pt.comp`) draws `emitcands` lights
  uniformly from the grid cell's list (`rt_grid_cell`, read with the lights off too: the grid is now asked for whenever the emission is sampled), weighs each by the lamp agent's `rt_emissive_target` with the emission below, keeps one (a reservoir), takes a point of its real triangles (`rt_emissive_sample`: the pdf of the point is 1 / area), traces **one shadow
  ray** to that point and 5 cm out of the surface (`pane_visible`, the lamp shadows' mask and rules), and adds `emission x cos at the receiver x cos at the emitter x area / distance squared / pi`, times the reservoir's weight (cell count x the candidates' mean target / the kept one's target) and `emitgain`; to be times the receiver's albedo as the sun's diffuse is. The
  distance is held at 5 cm and the value at a luminance of 32 (a fire fly's cap, as the bounce's). **The emission of the sampled light is the same value a hit and the pixel itself use** (`emitter_emission`): a record's mean (glow family), the slot's measured mean (a window class, alpha 3), or where that has none (the slot was not on the screen lately) the list's folded colour (counted as
  `from windows with no measured mean`), a bulb's own drawn colour, a pane with no record its folded guess (counted `from guesses`); times `emisgain`, held to `emisclamp`. **No light twice**: a diffuse bounce (depth above 0) that lands on a surface whose slot is sampled directly (`rt_emissive_slot_sampled`) adds none of its own emission; a specular ray's hit does (a mirror cannot be reached by the sampling),
  and so does a hit on a glowing surface not in the list; the pixel's own emission is a camera ray's and stays. This is the rule, not the weighing of the two estimators (that needs the hit's instance to find its emitter and its area, the next refinement). **With `emission=1` the old stand-in reservoir, the panes' rays, the game's list and `on_emitter` are not used** (`lights=1` still gives them for A/B);
  `lights_reservoir` returns at once with no candidates. The specular highlight of an emitter is not sampled (diffuse only). **What the status says**: `emissive sampling`: the receivers that asked, the candidates drawn (with triangles) a receiver, how many receivers gave nothing, **the share whose cell holds more emitters than the reservoir looked at** (the cut's weakness: the target is a heuristic), the shadow rays and those that
  reached the point, the light added a receiver on average and the shares from guesses, from windows with no measurement and at bounce hits. **What it can and cannot do**: it removes the variance of finding a small emitter by chance (a bulb of 5 cm is hit by a bounce ray almost never), **not the level**: the emission is the glass's own drawn colour (a window 0.05 to 0.3 by night, a bulb 6.7 over a few square centimetres), and the sky's ambient at night is 0.004, so a window across a street adds a few percent of it
  and a bulb a quarter at 3 m; the game's own lanterns are lit by lamp values that are not their glass's colour (the stand-in lights' gain), so the street will be dimmer than `lights=1` shows, and `emitgain` is the knob for that comparison. **Cost**: at the scaled pass one more reservoir (the candidates' records, 16 words each) and **one more shadow ray a scaled pixel and a bounce hit**; the sun's ray and the sky's remain.
- **`suncards=offscreen`** (the scene agent's `keptclass=1` and `keepall=1` make a remembered model and a caster the camera has drawn carry their camera class, so only the stand-ins and the cascades' cards stay 0x80 and 0x08). The mode's shadow, sky and bounce-sun rays first use the real models (mask 0x17, as `visible`); **only a ray that met nothing** pays a second ray of the shadow-only classes
  (0x88), and its hit counts only where it lies **outside what the camera shows**: behind the camera, outside the screen (`offscreen_in_view`: the point through the view-projection, its clip coordinates past 0.95 of the edge), or **behind the surface the screen shows at that pixel** (its distance past the depth buffer's by 2 % and 10 cm: what the camera does not see is not drawn, so the cascade's card is the only copy). A hit that lies inside is stepped over (up to
  four a ray, a tree's leaves in a line), so nothing is doubled in view and what is out of view still shadows. **At the frustum's edge** a band 5 % inside it counts as outside: in it both the camera's card and the cascade's copy exist, a thin doubling and never a gap, so a shadow does not pop as the camera turns; a gap would be the choice of a margin outside the edge, where the camera draws nothing. **Cost**: the second ray is traced for the rays that reached the sky (the lit pixels' sun
  rays, the escaped bounce rays' sun rays and the sky rays that escape), none for a shadowed one; `status`: second rays traced, those counted, those stepped over. **The bounce's hit ray and the eye ray keep 0x17 under this word**: a bounce ray nearly always meets something, so a second nearest-hit ray would be paid by every bounce ray, and a hit on a stand-in has no record (the mean albedo): the geometry out of view would bounce a guess; built, it would be one nearest query with 0x88 taken when it is nearer and outside. Not built.
- **The second run's findings and what changed.** (1) A pixel's own emission found its slot with an eye ray over the shadow-casting classes too, and **a coplanar copy of a pane that exists for the shadow map (0x88) carries another slot**: the ray took one or the other triangle by triangle, a window in triangular pieces. **The eye ray now takes the camera's classes only (0x17)**; `probepixel` prints what the same ray meets with 0x88 and says when its slot is another.
  (2) The measured mean of a slot not on the screen **aged to nothing in a minute** (the weight 0.995 a frame): a window across the street stopped being a light. It is now kept as it was. (3) **A pixel on the own surface of a light of ours with no record** (a lantern's glass, a pane the glow family has no record for) was shown dark; it **keeps the game's colour** (`on_emitter`, the real panes and spheres, for a covered pixel whose game colour is over 0.04), counted. (4) **A tinted record (alpha 2: #727's sheen writer, the rupees' program, and Link's gear)
  is a reflection term, not emission**: the pixel, the hits and the sampling take none (`emistint=1` brings it back). It is written by #727's `rt_scene_emission.comp` for any draw whose program is the sheen's. (5) The "bright pixels with no record" are **everything the game lights brightly, the street by its lamps included**, not only windows; **the programs of their instances are counted** (`brightlog`, on: the scene keeps what each instance is made from) and told, top five.
  (6) `emitcands` is 12 (a cell of 222 lights gave nothing to a third of the receivers with 4 draws: three quarters of a cell's lights are behind the receiver, off, or without triangles); the shadow rays and the candidates that fail are **counted by kind of light**.
- **The reservoir draws from the cell's emissive list** (the lamp agent's `rt_emissive_cell_count` / `rt_emissive_cell_light`: at most 8 lights that are on, have triangles and are not wholly behind a one-sided pane, the heaviest first). With `emitcands` (now **8**, the list's cap) or more, **every listed light is a candidate and the reservoir is exact** (the kept one is chosen by its share of the targets, the estimate is the sum of the targets over the kept one's); with fewer they are drawn uniformly from the list and weighed by its length. The status's "emissive list longer than the candidates drawn" says how many receivers could not take all of theirs.
- **The mode tells the emitters it is on** (`emitters::set_path_mode(pt_on())` in `scene_tlas`, beside `casters::set_status`, when the state changes): with it on, a flame that stands beside one of the game's own lamps stays an emitter (the game's lamps are not used in the mode); it changes nothing for bulbs, panes or glass, and nothing without `flames=1|2` (the default is 0).
- **The sun's history** (`sunacc=<frames>`, **0 by default** after the owner's runs, 0 or 1 for this frame's sample alone; a Frame word). **Out by default**: the flicker it was built for was the game's own upscaler (FSR 4) missing from a pack, not the sampling; with FSR 4 back the raw sample is "perfect", and `sunacc=12` showed shadow edges that smeared as if boiling and a lit bulge eaten into a building's shadow behind Link (the history is fetched at the nearest pixel of a place the game's jittered projection moves every frame, and the skinned rule marks pixels a static caster shades too in other samples of the disc). Kept as an option, off, until both are repaired (the emitters' history is being given the repair first). The sun's direct light at full size was this frame's one sample (the default 0) and a running mean only while the camera stood: a tree's shadow flickered and a moon shadow's edge crawled (the owner's runs: the frame to frame difference of a tree's shadow fell from 4.86 to 1.97 with 16 frames). It is now **kept per pixel across frames, moving too**, in a history image of its own (`sun_hist`, RGBA16F, two layers by the run's parity, the last binding of every build of the pass, 8 bytes a pixel a layer): the pixel's stamp already says where its surface was in the frame before (D0: the game's matrices through the world place) and whether it is the same
  surface (the per-pixel reset: a changed distance, normal or albedo restarts it), and the history is read there (the texel the reprojection falls in) and averaged in with the weight 1 over the count, the count held at `sunacc`, **6 where the pixel moved more than a texel** (the resampling blurs a longer one). **A caster that moves is told by its class**: where the sun ray is blocked, a second plain ray with the skinned class left out says whether anything else blocks; if not, a character (Link, an NPC) shades the pixel: it **keeps no history and the history it leaves is marked** (128 added to the count), so the pixel the shadow has left takes this frame's sample at once: no trail behind a walking character's shadow. **Swaying leaves** are cards, not skinned: their shadow is kept like any other, a lag of at most `sunacc` frames (a fifth of a second at 60: the leaves' shadows still move, and the flicker of a cut-out's thin gaps is averaged away); the change of the sample itself is not used, since a shadow's edge flips between lit and shadowed from frame to frame by the penumbra's sampling just as a moved leaf does and the two cannot be told per pixel. **Cost**: one image read and one written a covered pixel in the full-size pass, and the second ray for the shadowed pixels
  (the skinned class alone: nothing for most of them), no pass; the image is 8 bytes a pixel a layer (7 MB at 1280 x 720, 66 MB at 4K for the two). The status says how many pixels took history, started afresh and sit in a skinned caster's shadow. It is in the full-size sun plane of `denoise=2`, the default; the other paths have the denoiser's own history.
- **The emitters' direct light at the pixel, full size** (`emitfull=0|1`, default 1; `emitacc=<frames>` 32, `emithl=<frames>` 6; the views `emitdirect` (the half-size primary vertex's, off while this is on) and `emitfull` (this term alone)). The emitters' direct light was sampled at the half-size pass's primary vertex, one kept light a pixel a frame, and handed to the denoiser as plain irradiance: blurred hard, the normal map's detail and the shadows went with it, and no
  highlight existed. It is now **a term of the full-size pass, like the sun's**: `emissive_core` takes the reservoir over the cell's emissive list with **the pixel's own shading normal and position**, one point of the kept light, one shadow ray by the lamp shadows' rule, and gives **two values of that one sample**: the diffuse light before the albedo, and **a highlight** by the pixel's roughness and f0 (the lobe of `lights_reservoir`, widened by the light's size: its radius over its distance). Both are kept per pixel across frames
  in **histories of their own** (`sun_hist` layers 2 to 5, by the run's parity: the diffuse, `emitacc` frames, 8 where the pixel moved a texel; the highlight, `emithl` frames standing and **none where the pixel moved a third of a texel**: it moves with the eye and would trail), by the stamps' motion vectors and the per-pixel reset, **none under a skinned caster's shadow** (a second shadow ray without the skinned class says so: Link's shadow
  from a lantern leaves no trail), and added into plane 0 with the sun's light: **outside the denoiser, no spatial blur**, so every frame's sample is shaded with the pixel's own normal and the normal map's detail survives the mean. The half-size path keeps what is soft by nature: **the emission met at bounce hits and the sampling at bounce vertices**; its primary vertex samples none while the full-size term is on (the status line counts the light added by each: `half-size primary vertex ... added N` is 0 with `emitfull=1`,
  and `emitfull=0` restores the half-size sampling for A/B). **The glow strength** (the Graphics row **Path tracing: glow strength**: 0.5, 1, 2, 4, 6, 8, 12, 16, default 4 until the owner has judged it; `emitgain=` wins when written) scales the light the emitters cast, the sampled light (diffuse and highlight) and the emission met at hits, not what the emitter's own pixel shows. The three functions that turn a record or a list entry into a radiance (`pixel_emission`, `hit_emission`, `emitter_emission`) are called from the new term and not copied.
  **What stays noisy** with one ray a pixel a frame and 32 frames: a pixel whose cell has eight lights of very different strength picks one by the targets and the sample is the estimate of the sum; the mean of 32 is a sum of that estimate's noise, so the pixel's light flickers at the margin where two lights hand over, and a penumbra of a small light stays grainy; **what I would add next**: a blur of the visibility ratio alone (shadowed over unshadowed), by depth and normal, which keeps the shading sharp. Not built.
  **Cost**: the sun's ray at 1280 x 720 is 1.4 to 1.9 ms; this term is a reservoir of up to eight records (a few reads each) and one ray, plus the history's reads and writes (four layers, 8 bytes a pixel each) and the second ray for shadowed pixels: **expect 1 to 2 ms** more in the full-size pass and the half-size pass losing its primary sampling (about 0.5 ms), read with `emitfull=0` against 1; the status line has the term's rays and what it added.
- **Surface layers among the late draws** (`latesurface=0|1`, default 1; the dungeon's patches that kept the game's own lighting). The late copy takes what a late draw (one that wrote colour and stored no guides) painted over the mode's colour M: final over before where it darkened, **M plus the difference where it added light**. A blended lit draw of a **surface** (moss over rock, a decal, a terrain blend: it paints over the depth the face wrote, lit by the game's lighting like the face) falls in the second case where it is brighter than the face, and the difference holds the layer's
  **game lighting**, which the mode does not have (the Deku Tree has the game's torch and lamp light, the mode none): the patch came out bright in a black mound (the owner's pictures, `owner-mound-patch-lights1.png`). **The log of that run** (`late probe, frame 23505`): the program `701ae221d88b2908` is **patched (a lit program), blended (source alpha, one minus source alpha), depth test 1, depth write 0, function 3, 14 draws after the 215 guided ones, full-size scissor**: that is a decal over existing depth; the counters: 107,143 of 132,049 changed pixels had the difference added. (Not proven for the patch itself: the next run's `view=late` and the new status count say.)
  **How a surface layer is told from an effect**: by the draw's state, `rt_guide::surface_layer`: a lit program, blended by the standard alpha, depth test on, **depth write off** (it paints over the depth). An additive glow (the destination factor one), smoke, dust (unlit programs, not patched), and a glass or water that writes depth are not; the water is drawn after the fog, outside the late layers. A blended lit draw that **writes** depth (the other four programs of the log: `2e3752b6`, `7bb4bc32`, `7fd6e4fd`, `ac5f5050`, one to three draws each) is left on the old rule, unproven: leaves or translucent objects, an effect or a surface alike. Such a draw binds a marker set of its own (`mark_surface`, an RGBA8 image of the scene's size, cleared with the guides' images), so that the pixels are told apart; **the late rule takes a marked pixel as a ratio in both directions**, M x final / before held to 0 .. 8, the layer being an albedo whose lighting is not carried over: a moss twice as bright as the rock under it doubles the mode's lit rock, which is the mode's light on a brighter albedo. 0 gives the old behaviour for A/B; the status says how many pixels the ratio rule took.
  **The flickering overlay on the green house facade** (the Market centre, before today): **the same class if** its program is a patched blended lit program that writes colour after the guided draws with depth write off; the late probe lists such groups in the Market (the owner's run can say by `lateprobe=30` standing at the facade); its flicker would be the layer's alpha animating or a z-fight of the decal with the face, which the ratio rule shows as a pulsing multiple of the mode's colour instead of an added bright patch. Not checked.
- **The emitters' sampler after the lamp agent's rework.** The emitter's cosine is `rt_emissive_cos_e` (the sign, so **a closed emitter's back face is refused before the ray**, counted), and a diffuse bounce hit adds no emission of its own only where `rt_emissive_cell_samples_slot` says the vertex before it could have drawn that light (the cell of the ray's start): the full-size term and the half-size primary vertex both go through `emissive_core`, so both take the signed cosine and neither doubles with the hits. **The status says the light added by what the kept light radiates by**: records with a texture's mean, **estimates** (records made from the fold, not a texture's mean: the old label "guesses"), bulbs and flames, the share at bounce hits, the kept points refused (the emitter's back face, the receiver's far side), and the candidates whose bounded cosines gave a target of nothing while they radiate.
  **The measurement is a check only**: the sums are at a scale of 256 with a clamp of 16 (the sixteenths truncated every value under 0.06 to nothing), and a line a status interval lists the six slots with the most pixels on the screen, **the stored record beside what the game shows at their pixels and the ratio**: how far the records are from the game's picture.
- **The emitters' full-size histories under the game's jitter, and the kept light's reuse** (`histfetch=bilinear|nearest`, default bilinear; `emitreuse=<frames>`, default 20, 0 off). **The fault**: the history was fetched at the nearest texel of the place the point had in the frame before, and the game's projection is jittered every frame under the upscaler, so the texel jumped to a neighbour by turns: a smear back and forth for the sun (its edges "boiling"), and for the emitters a history that never built up (`emitacc=128` changed nothing: the mean of 128 frames of whichever neighbour);
  it also took the jitter for motion (the highlight's history was cut to one frame, the diffuse one to eight, standing). **The fetch is now bilinear at the exact place** (the game's matrices, jitter included, so the place is where the point WAS drawn), the four taps each weighed by their bilinear weight times their validity (the stamp: the distance, the normal, the albedo of the same surface), nothing clamped; the frame block's `jit` word is the displacement a static point has by the jitter in texels, and **the motion that cuts a history short is measured with it taken out**.
  **The skinned rule is repaired**: a pixel whose shadow only a character casts (a second ray without the skinned class escapes) keeps a short history (2 frames for the diffuse, 1 for the highlight, the sun's likewise) and **leaves no mark behind**: the mark the first version left made the pixels a static shadow shares, in other samples of the penumbra, take the history of a character's, and ate a round bulge out of a building's shadow behind Link.
  **Proof in the status**: `the emitters' full-size histories (camera standing|moving, ...)`: the pixels, **the diffuse history's mean length and the share of the pixels at the cap**, the highlight's, standing and walking (the label says which). Standing still nearly all pixels must be at the cap (32 and 6); if they are not, the stamps' validity is refusing taps (a thin edge, a normal map's normals changing with the jitter: the share of the pixels with no valid tap is the pixels asked minus the ones that took history, the `took diffuse history` count of the term's line).
  **The reuse** (`emitreuse`): the light a pixel kept in the frame before, when its shadow ray reached the point, is fetched from the best tap (the history layers 6 and 7: the light's number, whether it was lit, how many frames it has been kept lit) and **weighs 1 + min(frames, emitreuse) times its target in this frame's choice** among the cell's candidates. **Unbiased because the boost is only a selection weight**: the choice is a resampled importance sampling whose target function is the weighted target (the same function for every candidate), the estimate is the sampled light's own value over its selection probability (the sum of the weighted targets over its weighted target), and the shadow ray still says what the chosen light gives: **a kept light that is no longer in the cell's list is not a candidate (no boost), one that is occluded now is chosen with the boost and gives 0 this frame**, which is the estimate's right value (the occluded light contributes nothing) with the variance the boost costs: **a light chosen less often is weighed up by the boost** (at most 21 times for the others when a lit light has been kept 20 frames), the fire fly cap (a luminance of 32) holding the spikes. The status says how many pixels had their kept light among the candidates, chose it again, and boosted it. `emitreuse=0` is the old choice. The history image has eight layers now (sun, diffuse, highlight, kept light, by parity).
- **A decal that stays in every view** (`lateguide=0|1`, default 1; the green facade's markings in the Market centre). **Why the decal's colour survived in one view and not the other**, from the two late probes (lines 44722 and 45916 of the run): the copy is taken before the first late draw that comes after at least one guided draw, and **a guided draw after the copy turned the frame's rule off** ("frames that had a guided draw after it are left as they are"): the decal's colour, painted by the late draw `79323d04f98f23d3` (not patched, blended, depth write 0, polygon offset 7, one draw after nearly all the guided ones), was then not carried over. In the "gone" view `1d78b868` (not blended, depth write 0, function 3) is drawn **after 380 of 413 guided draws**: the copy is taken there, 33 guided draws follow, the frame is off, the decal is gone; in the "there" view the first late draw comes after the last guided draw (366 of 366), the copy is the right one and the decal stays.
  **An unpatched draw that writes depth does not drop the frame by itself**: it is the guided draws after the first late draw that do, and which unpatched draws sit among the guided ones depends on the view (the five programs the "gone" view has: `1c8ada05` and `7773a9a7` (opaque, depth write 1, source 2 destination 1), `1d78b868`, `c386debf`, `ded9e176` (depth write 0, function 3)).
  **The fix**: the copy is **taken again at the next late draw after a guided draw** (up to six a frame: each ends the render pass), so that the last copy is the one right before the last run of late draws, and **the albedo guide is copied with it**: **a pixel whose guide differs from the copy's was painted by a guided draw after the last copy** (the mode lit it; the late rule has nothing to take over there) and is left alone, the rule applying to every other pixel: the decal stays in every view and the frame is no longer dropped. `lateguide=0` is the old rule. The status says the copies taken again and the pixels left to the mode.
  **Not repaired**: a late draw that comes before a later guided draw (the middle of the frame) has its pixels in the next copy and is not carried where no later guided draw painted over it.
  **Is it the class of the Deku Tree's moss patch?** No, its own: the moss (`701ae221`) is a **patched lit** blended decal, whose game lighting is the fault (the surface marker and the ratio rule); the facade's decal is **not patched** (no guides, the game's colour carries its own look): it is lost only by the frame-off rule; both are late layers and share the copy.
- **The depth-writing alpha layers are surfaces too** (`latesurface=0|1|2`, default **2**; 1 is the decals alone as before, 0 the old rule). The owner, in the Deku Tree with `latesurface=1`: the patch under Link was dimmer but still stood out and the mound's edge against the water read wrong. **What the five patched blended lit programs of the room are** (the water notebook's extraction of `2e3752b6`, `7bb4bc32`, `7fd6e4fd`, `ac5f5050`: leaf, card and decal programs, none the water's, and `701ae221` the decal): the four that write depth (one to three draws each, after all the guided draws) are alpha-blended
  layers of the scene (cut-out cards and blends of a terrain: the game blends the ground's edge with its alpha), whose game lighting the old additive rule carried over as it carried the decal's. A blended lit draw that **writes depth is a surface too**, so the class is by state (`rt_guide::surface_class`): **1 a decal** (alpha blend, depth tested, not written), **2 a depth-writing alpha layer** (alpha blend, depth tested and written), 0 an effect (an additive glow, no depth test). Each class marks its pixels in a marker of its own (the guides' `mark_surface`, `mark_writing`), and the late rule takes both as a ratio in both directions (`latesurface=2`; `latesurface=1` the decals' marker alone).
  **A depth-writing layer that is an effect** (a translucent glass that writes depth) would be taken too: the class by state cannot tell it; `latesurface=1` is the A/B. **The status names the patch**: the blended lit draws since the last status by program and class (`by program (a decal ...; a depth-writing alpha layer)`: draws per program) and the pixels each class's rule took (`painted by a decal ... and ... by a depth-writing alpha layer`): the run with `latesurface=1` against `2` at the mound says which class the patch is, and the draw counts say which programs.
- **The emitters' history lets a light's animation through** (`emitanim=0|1`, default 1; a flame's list entry carries this frame's emission). The history is a mean of up to 32 frames and would iron a flicker of a few frames flat, and a light that goes out would fade over half a second. **What it holds is what does not change with the light's power**: every pixel also keeps, beside the diffuse and highlight histories, **S = the sum over the cell's listed lights of each one's emission times its geometry** (the sampler's target per unit of luminance, per channel) and **G = the sum of the geometry alone** (history layers 8 to 11, fetched at the same taps).
  **The change of the power**: the ratio S now over S when the history was made, per channel and held to 1/20 .. 20, scales the diffuse and the highlight history before this frame's sample is blended in: the noise of the shadow ray and of the choice of the point stays averaged over 32 frames while a change of a light's power shows in the same frame, and a light that goes out is gone at once. **A light that moves** (the stick in the hand) or a light that enters or leaves the list changes G (its distance and cosines): where G changed by a fifth (below 0.8 or above 1.25) the history is **not rescaled but cut to 4 frames (the highlight to 1)**: the pixel does not keep the shading of where the light was; the pixel's own motion is told by the taps and the stamps as before, and also changes G a little, well inside the fifth for a pixel that moves a texel.
  **A cell with several lights of which one animates**: the pixel's history is one mean of all of them, so S is the sum over all of them and **the history is scaled by the change of the total**: right where the lights' visibility (their shadows) at the pixel is as it was; the error is the animated light's share against the others' where one of them is shadowed: **a shadowed animated light overstates the scaling of the others' light by (change of the total) minus 1 at most, held by the clamp**, and an animated light that is a small share of the sum scales the history by a small ratio, as it should. The status says how many pixels had the record, how many were rescaled and by how much on average, and how many fell back. `emitanim=0` is the plain mean. The history image has twelve layers (sun, diffuse, highlight, kept light, the sums, by parity): 12 x 8 bytes a pixel.
- **The water's game lighting taken out** (`waterlight=0|1`, default 1; the Graphics row **Path tracing: water**: Mode's (default) / Game's lighting; applies at once). The game's water is blended, drawn after the fog's composite, stores no guide and lights itself in its own program (three programs: `51b56e5cab37da1f`, `77882e71868293d1`, `6aec94b96e0e8953`): a baked ambient from the vertex attributes 13 to 15, the sun by its colour in the light block, the game's light list (a loop over the pixel's cluster, its count read from the list's storage block) and the diffuse scale of the three diffuse accumulators. The mode has replaced all of that for everything else; in a dungeon the water showed white glints of lights the mode has off and green patches of the baked ambient (`owner-water-dungeon.png`).
  **The patch** (`rt_water_spirv.h`; read in the three programs' disassembly with `spvexpr.py`, by the names the translator gives): each load of **the draw's diffuse scale** (`c5` word 106: three loads), **the cluster's light count** (`ssbo0` at `((x + (y + 8)) - z) >> 2`: the program tests the count (`> 0`) before its loop, so a count of zero skips the whole loop, its diffuse and its GGX), **the sun's colour** (`c6` words 20 to 22) and **the baked ambient** (the inputs 13 to 15, whole or by component) is replaced by a zero of its type (`%v = OpLoad ...` becomes `%v = OpCopyObject %t %zero`, the constant found or added before the first function, the bound raised): every id is still defined before its use. What stays: the refraction of the scene's copy (the mode's picture), the tint, the thickness's absorption, the fog and the environment cube's specular lookup, which the traced reflection (bit 8) replaces. **What the three programs show** (the real modules, offline): `51b56`: 3 diffuse loads, 1 light count, 7 of the sun's colour, 12 of the ambient; `77882`: 3, 1, 6, 15; `6aec94`: 4, 1, 6, 2 (**its ambient is two loads only, fewer than the others**: a term the patch does not find stays the game's, and the status says "patched in part"). **Not covered anywhere**: the diffuse environment lookup (the cube's diffuse term, if the program adds it apart from the baked ambient), which this patch does not touch.
  **The choice is made at the draw, live**: the water program's fragment module is made twice where the program's modules are (a table beside the program in vk_rt_path.cpp (`water_vars`: no member of `Program`, `Stage` or `NvnState`, whose sizes and file are in the translator's stamp), vk_progcache.cpp: after the reflection's and the guides' patches, so the layout and the sets are the same), and `vk_draw.cpp` looks the draw's pipeline up with **a copy of the state that carries a mark** (`NvnState::rt_water`): the mark is in the pipeline's key, in the fast cache's variant and in the graphics libraries' key, and `build_graphics` takes `module_water` for the fragment stage when it is set. So the two programs have pipelines of their own and the switch needs no rebuild of the other's; the quick pipeline is made with the marked copy too. **The net**: a variant whose pipeline or library the driver refuses sets `Program::rt_water_failed`, one log line names the program, and from the next draw the unpatched program is drawn (a draw or two of the variant are left out meanwhile); the row's other value and `waterlight=0` use the unpatched programs. The patched module is not destroyed with its program (a program lives for the run). **The patch has not been through spirv-val** (none on the machine that wrote it): `tests/test_rt_water_spirv.py` checks the structure on a stand-in module compiled with glslang (ids defined before use, the types, the bound, the instructions unchanged but the replaced loads, the module parses), not game data; the Linux check should be asked of the team. The status says, by program, what the patch found, the draws a frame with the variant and with the game's lighting, and why the game's.
  **Step 2** (after the owner has seen this): the mode's own sun and glow highlights on the water's surface, from the normal and roughness the reflection buffer's requests store (`req0` origin and vector, `req1` roughness and flags): a pass after the translucents that adds the light's GGX highlight at the water's pixels (the request's water flag), no second reflection ray.
- **The rows for the bounce light and the path's depth** (Graphics tab; all applied at once, the picture starting again to settle as the indirect resolution row's change does). **Path tracing: bounce light strength** (1, 2, 3, **4** default, 6, 8; `bouncegain=` wins when written, -1 the row's): **what the gain multiplies**: the light that arrives by a bounce, `pt.lunit.z * bounce_part` in `indirect_light`: the sum over the path's hit surfaces (every depth: `bounce += weight * lit`) of their albedo times the light at the hit (the sun and one reservoir light, the sky's ambient share, **the emission met at the hit and the emitters sampled at the hit's vertex**, `bounce_radiance`). **Outside it until now**: the specular ray's hit (`specular_ray` returned the hit's light with no gain): it is now scaled too, the sky it meets on escape not. **What is not a bounce and stays**: the sky met by a ray that escapes, the sun's, the lights' and the emitters' direct light at the primary vertex (the full-size term), the pixel's own emission. With a gain of 4 the bounced light is four times the physical one, which flattens a scene by itself. **Path tracing: bounces** (1, **2** default, 3, 4, 6, 8; `depth=` wins when written): the path's depth; the cost: of the first hits about a fifth go on at each further bounce (the status line's roulette counts: 37,000 of 192,000 first hits at 2 bounces), so 2 is about 1.2 rays a pixel and 8 about 1.3, the shadow rays at each hit not counted. **Path tracing: glow strength** is 1 by default now.
- **The game's ambient occlusion** (`matocc=0|1`, default 1). **Where it comes from, decoded** (the world program `1a8719e2daaab273`'s fragment stage, `spvexpr.py`; the docs' mask table): the game's lit programs read two kinds of texture: the material's own (at the draw's UV: `tex2_20` the albedo, `tex2_28` the normal's xy, `tex2_30`, `tex2_38`, `tex2_40`) and **screen-space ones at the pixel's own screen UV**: `tex2_80` and `tex2_90` (what the light and the shadow maps are compared against) and **`tex2_c8`, the game's light mask** (RGBA8, the scene's size: R the game's SSAO (compute dispatches at half size, combined and upsampled by the combine draw), G the cascades' shadow, B the characters' contact shadow, A the static shadow map). The program multiplies its ambient by the mask's channels (`v1353 = c8.z` and `c8.w` faded toward 1 with the view distance, `v2709 = v1353 * v2659`; the red and green go into the material's colour terms): **the pass is the game's SSAO, the texture is the combine's target**. **A material occlusion texture was not found**: `tex2_30.z` is remapped (`v2492 = Fma(clamp(t), -z + Fma(z, 0.3, 0.1), z)`), which reads as a roughness curve, and no texture's channel multiplies the SH ambient; so the joints between a wall's stones come, if from anywhere, from the SSAO's depth (a normal map's relief is not in it) and from the albedo's own darkness: **I could not establish that the game has a material occlusion map**.
  **What is built**: the combine's target of the frame (`rt::mask_target`, a hook line in `vk_rt_mask.cpp`) is bound to the pass as a sampled image (the last binding) and **its red, at the pixel the indirect light is for (the scaled pass's sample pixel at half and quarter size), multiplies the light that arrives by the sky and by bounces** (`diff += occ * (...)`): not the sun's nor the emitters' direct light, and **not the specular**: the game's SSAO is a diffuse-ambient occlusion, a specular occlusion would need it and the roughness together and would be a guess here; the traced specular ray has its own occlusion. A guide channel is not used: the mask is read where it is. Status: `the game's ambient occlusion (matocc on ...)`: the primary surfaces that took it and its red on average (1 is none).
  **The denoiser's hit distances (checked, nothing changed)**: the diffuse signal's alpha is the first bounce hit's distance in metres (`kNoHit` = 1000 for a ray that escapes); `rt_nrd_front.comp` normalises it by `(A + |view z| B) x lerp(C, 1, spec_curve(roughness))` with the plug-in's own default A, B, C and **the diffuse signal taking roughness 1** (`hit_scale`: the same three numbers the plug-in is given), saturated to 0..1, at the scaled pixel's own view depth at half and quarter size alike. A contact shadow of 10 to 30 cm at 5 m is a normalised distance of 0.03 to 0.09: the plug-in takes its blur radius from it (a short hit gives a small radius), so the contact is kept, as the plug-in's documentation has it (not measured here). The status's `hit distances: diffuse ... m on average` line is the check; the view `distance` (`1 / (1 + hit)`) must show the darkening at the corners and the feet of crates.
  **How much of the flatness is which**, plainly: with `bouncegain=4` the bounced light is four times the physical amount; where the surface is lit mostly by bounce (a wall in the shade) that alone fills the joints and corners with four times the light, a flat look; I expect **most of the evenness of the owner's wall from the gain**, **the contact darkening at the crates' feet and the awning's corner from the gain too (the traced bounce rays see them: the hit distances are short) once the gain is lower**, and **what the game's SSAO adds (the corners and contacts it darkens by the screen's depth) from the mask, now read**; the stone joints, being the normal map's relief and the albedo's darkness, are in the picture's own albedo and normal, and are the least certain: the gain is the first thing to lower to judge them.
- **Reading the emission's status** (the lines after the picture's): `what the eye ray found at the covered pixels` says, for the pixels the covered pass asked about, how many met no instance, a slot with no record (the mode shows such a pixel dark: `pixels the game shows bright` counts those whose game colour is over 0.15), a glow-family record or a
  window record (alpha 3); the hits by kind (glow family, window, and the window hits that found no measured mean: the slot was not on the screen lately: its mean ages out); and the window slots: flagged alpha 3 by the scene, measured this frame, holding a mean, their mean luminance. The average of the hits' emission is
  now counted to 1/1024 (the first runs printed 0.000 for emission of 0.03: the sum was in sixteenths, each hit truncated; a value of a night's window is 0.05 to 0.3 against a sky ambient of 0.004). `probepixel` adds the slot's record and its measured mean.
  **A window instance made before its geometry took a slot of its own keeps the old slot** in its stored row (the instance custom index is written when the row is): the scene calls `glass::rules_changed()` when a window geometry takes or changes its slot, so that the stored rows are written again; without it a pane of the window may find
  the wall's slot (no record) while its neighbour finds the window's, a window that shows in pieces.
- **Left out of P1 on purpose**: bounces (P3), the lamps, the grid's lights and emission (P2), reflections of the sky in smooth surfaces, water, glass and particles (the game's), pixels with no guide (the game's colour: mixed lighting at the seams),
  any filter, the menu row.

## Census

`RX_VK_RT_CENSUS=<n>` reads every n-th frame's draws into the scene and tells, once for each distinct program of a geometry class (static,
skinned, terrain, mesh), instance mask, role (`scene`: a draw into the scene's colour target, which the depth pre-pass's programs bind too;
`depth`: a draw into the sun's cascades) and cascade, a head line `vk: rt census: <class> <role> mask <m> prog <id> vs <id> fs <id> a2c <0|1>
discard <0|1> | uv attr8 <l> first2 <l> read2 <l> (<n>) | picks: colour ... alpha ...` and, under the tag `vk: rt census: <prog> `, the attributes
(`L<location>:<format>+<offset>`, `r` where the vertex stage reads it, `/s<n>` for a stream other than 0, a format 0 left out, then each stream's
stride) and the fragment stage's textures (`[c<buffer>+<offset> <type> #<texture> n<NVN format> i<image format> v<view format>[S: sRGB] <w>x<h>x<layers>/<mips>`,
`rt` for one the GPU rendered, `arr:ok` where a `2D_ARRAY` view of a 2D texture is served]). The `uv` words are the attribute that looks like the texture
coordinate under each rule (`attr8`: the cut-out family's, attribute 8 in one of its five formats; `first2`: the first attribute after the position
with two components; `read2`: the first such attribute that the vertex stage reads and that is not an integer, with the number of those in brackets).
`COLOUR` marks the texture the scene's colour rule picked for the geometry (what `material_note` kept for the mean), `ALPHA` the one `cut_note`'s rule
takes for the alpha test (read again here: `cut_note` itself returns at once without opacity micromaps), `MAP` and `GROUND-ALBEDO` the ground's map and
albedo; for a mesh draw the alpha pick is the one the scene noted for its cards. A depth-only program waits up to three sampled frames for its geometry's
colour, which a scene draw gives. At most 700 lines are told a run, then a count. Every 240 frames, and at that limit, one summary line a class (draws,
programs and rows, rows by mask, the coordinate by each rule, textures resolved, colour and alpha picks, rows with more than one sRGB 2D texture, draws
whose vertex stream is in no memory pool) and one for the memory pools that hold vertex streams (their number and sizes); at the start the device's
descriptor limits and whether position fetch and micromaps are on. It reads and logs only: no texture is uploaded for it (`texture_get(..., false)`),
and off it costs one load in each of the three hooks in `vk_rt_scene.cpp`. `tests/test_rt_census.py`.

## Emission census

The game lights its world with a short lamp list, a baked ambient and the sun; a lantern's glass, a lit window, a sign or a crystal is a
glowing material with no lamp of its own. To light those by ray tracing (direct light with shadows, and later the path-traced mode) every thing
that emits has to be known. `RX_VK_RT_EMIT_CENSUS=<n>` reads every n-th frame's draws into the scene's colour (lit and unlit) and tells, for each
distinct draw (a program, a geometry, a place, once a read frame), one line of `key=value` words, then at the next read frame one `summary` line. It
reads and logs only, and off it costs one load in each of the two hooks in `vk_rt_scene.cpp`. `tests/test_rt_emit.py`.

**What emission is.** `rt_emit_spirv.h` reads a lit fragment program's SPIR-V (the program cache's file: the stage's code is where
`Stage::code_at` says, a program translated in this run as it is made) and takes E: the colour it stores with every light's source at 0 (the
lighting loop's accumulators and what merges them after the loop, the light block c6 (c15 in the mesh pipeline's programs; found by the word the loop caps
a cell's lamp count with), the storage blocks (the lamp list, the cluster lists, the probe) and the environment's cube and volume lookups). E is a tree of the
`rt_roles_spirv.h` kind (the same lifting): the draw's constant words, per-vertex data, texture samples. Three classes are told apart: `solid` (a word of the material
block c5 switches E off, and E has no per-pixel term: a tint, a mask texture, an intensity), `pixel` (the same with a per-pixel factor: a falloff from a
point, a normal's cosine) and `residue` (nothing of c5 switches it off: fog, a volume's march, what the lights' sources do not explain). Only the first two are
emitters. A rim light scaled by the sun's colour, the hemisphere, the probe and a reflection read a source and are 0 in the dark: not E. What it cannot tell:
an emission scaled by a light-block word (a time of day) is taken for 0, and a light that comes from a draw's own constant is E.

**A line:** `vk: rt emit: frame=<f> kind=<lit|unlit> prog=<key> fam=<family> shape=<hash> dep=<solid|view|screen> col=<r>,<g>,<b> exact=<0|1>
assumed=<t>,<v>,<p> gate=<block>:<word>[+...] pos=<x>,<y>,<z> radius=<r> tris=<n> point=<x>,<y>,<z>` (`pos` and `radius` of the draw's
vertices through the object block's matrix, `-` where the draw is not an indexed list of triangles; `point` where the program measures a distance from a point of its
draw's, the lanterns' c5[56..58], in the same space as `pos`) and for an unlit draw `blend=<0|1> src=<n> dst=<n> eq=<n> hdr=<0|1> target=<format>`. `col` is E folded with the
draw's own words, a texture channel taken as 1 (`assumed`: the texture channels, the per-vertex values and the per-pixel values the draw does not decide); a draw
whose words put E at 0 is not told. An unlit draw is told when it blends or its folded colour exceeds 1. `fam` is the class and its parts (`tbl` a colour table,
`vtx` vertex colour, `m<n>` masks, `c<n>` colour textures, `x<n>` other textures, `point`, `gate`). At most 400 lines a read frame, then the count goes on. The `summary`: the
programs read by verdict (`emits` and the others), the draws, the distinct emitters, those that are `solid`, and the emitters by family.

**The draws under picture points.** `RX_VK_RT_EMIT_PROBE="x,y;x,y;..."` (up to 8 points, pixels of the scene's colour, x right, y down; a number with a decimal point makes the point a fraction of the scene's width and height, `0.16,0.165`, as `RX_VK_RT_HIT_PROBES` has them: a fraction was read as nothing, and the probe said nothing) names the draws under each: every scene draw that is
an indexed triangle list with a position stream has its triangles projected with the frame's view-projection, and a point in one is told, at most 8 hits a point and read frame:
`vk: rt emit: probe frame=<f> point=<x>,<y> prog=<key> verdict=<verdict> fam=<family> tris=<n> tri=<i> island=<k>/<n> z=<clip depth> inst=<n> blend=<0|1> src= dst= dw=` (the
smallest `z` is the nearest, unless a blended draw lies over it; `island` is the connected group of triangles, by vertex places to a millimetre, that the triangle belongs to: the
lights' islands). A draw that is not such a list (skinned, instanced, mesh) cannot be projected here. `rt_emit_near.h` `probe_hits`.

**The draws it cannot use.** A draw within 15 m of the camera (`RX_VK_RT_EMIT_NEAR=<metres>`, 1 to 1000: a village's far windows) whose program the analysis *refused* (its reason and the opcode), judged dark (`none`: with every light off its
colour is 0; `literal`) or did not read (`unread`: its code is not in the program cache's file) is told once a read frame for a place, at most 4 a program with a place and 2 with
none, 160 a read frame: `vk: rt emit: near frame=<f> prog=<key> verdict=<refused|none|literal|unread> why=<text> detail=<opcode> dist=<m> pos=<x>,<y>,<z> radius=<r> tris=<n>
inst=<n> blend=<0|1> src=<n> dst=<n> eq=<n> dw=<depth write> tex=[c<buffer>+<offset> @<storage address> <w>x<h>/<levels> n<NVN format>] ... sb=c5=<bytes> cmask=<mask> [vs=<storage
blocks>]`. One run at a lantern then names the program that draws its glass, where and how large the draw is, how it is blended and which textures it samples, and why it is no
light; the `why` of a `none` carries the analysis' own counts (lit, loops, accumulators, ids it knew to be 0). A draw whose vertex stage reads two or more storage blocks and takes an
instance's record from one of them by a table in another (the particle systems' draws: `edd50455bcaa915d`, `396ca2ff2f50755f`, the Market's mist) tells **the program's layout and some of
its records**, found from the vertex stage's own SPIR-V (`rt_emit_records.h`, not from the blocks' sizes): the stage's address arithmetic is run for an instance 0 and 1 and a table value of 0
and 1, and the addresses differ by the table's and the record's strides alone, so the layout is the stage's: `vk: rt emit: records frame=<f> prog=<key> instances=<n> first=<i> particle=<0|1>
map: table ssbo2 (16 B an instance, from +0) -> records ssbo1 (272 B), reads +128/16 +208/16 +224/16 +252/4 +264/4; the same for all: ssbo0+112/4; matrix c14`, then for up to 8 instances
spread over the draw (8 programs a read frame): `vk: rt emit: record frame=<f> prog=<key> instance=<i> index=<record number> +128=(x,y,z,w) ... +252=<float> all:ssbo0+112=<the clock>
place=<x,y,z> (<how>) words=<the whole record as hex>`. The same arithmetic with the real blocks gives each instance's table word and so its record; `place` is the record's position through
the draw's matrix (`c14` columns and translation) or, for the layout with a rotation in the record, through the record's three rows plus the translation, as the stage does it for those programs. A
program whose vertex stage has records and a clock is a particle system's (`particle=1`: on its lines, on its `near` line, and `particles=<n>` in the summary). A draw whose bounds lie at a probe point but whose triangles are not read (over 4096 triangles, not indexed) is told as
`probe ... draw near the point, triangles not read (<n> triangles, ...)`. A refused, dark or unread draw beyond the `near` distance leaves no line, and is counted in the summary: `far_unusable=<n>`. The reading of the draw is the census' own
(it makes no image for a texture: the registration's storage address names it). `rt_emit_near.h`, `rt_emit_records.h`, `tests/test_rt_emit.py`, `tests/test_rt_emit_records.py`.

`python work/rt/research/emission-census/areas.py <run folders or logs>` makes a table of those lines, a row an area. The census of the whole program cache and the proposal for one
general emitter list are in `work/rt/research/emission-analysis.md` (research, not in the repository).

**A pane passes light (`rt_pt.comp`: `pane_final_emission`, `pane_target_emission`, `pane_sky_sun`; `rt_emissive_window_share`).** One rule for every window pane, in place of "follow the game's on/off": *a pane is a thin sheet that cannot be seen through; towards one side it radiates what arrives on its other side, times a share.* The share is a stated choice (a pane has its bars, its frame, its dirt): `windowshare=<x>` of the control file, default 0.5, written as a float into the emissive region's header word 10 (0 is the default). The list entry is the pane's real triangles, one-sided as today, but the radiance is per side: the side that faces the point being lit is the one that radiates, and the source side is the other. The pane's own pixel keeps the game's colour and the game's fake light beams stay as drawn; this adds the light a surface in the room (the floor, a column) receives from the pane.

How the far side is decided: from the pane's centre point a ray of 12 m goes out along the face that does not face the lit point (mask `pt.probe.w & 0xff`, the same as every secondary ray: blockers 0x40 and late 0x20 are not hit). **Hit: a room is behind it, so the far side is that room and the radiance is the pane's own record, the game's glow term (the lit room by night, which the record's on/off and strength words already carry; by day the record is the game's noon value, next to nothing).** **No hit: open air, so the far side is the outdoors: the radiance is the sun (a shadow ray from the pane's outer face towards the sun, `sun_escapes`) plus the sky (`sky_cube`, a blurred level, times the sky's own level `pt.lunit.y`), times the share and the look's emission scale; by night the sun is the moon and the sky the night sky, much less, with no extra rule.** When the ray cannot tell (it hits something thin, a far edge of the scene, a NaN, an off sun) the pane is a room's: the record, which is the safe side (it never lights more than the game's own value). The street by day: the far side is the room behind the street's window, whose record is the noon value: nothing. The street by night: the record's glow, as before. The temple hall by day: nothing behind the windows, so sun and sky.

**The tint** is the pane's own texture: the mean colour of the pane's material slot (the scene's texture-mean job, `materials.m[slot].rgb`), with its brightness taken out (divided by its luminance, at most 3 a channel), times the sun and sky. **It is a mean, one colour a pane, not the texture's pattern per point** (the reader gets the light of a pane, not the point of it); a window texture that is blue-white gives a white-blue light, a slot with no mean yet gives white. The room side's record keeps its own hue (the game's folded colour).

**Status line** (`vk: rt path: window panes judged ...`, with the path mode's other status lines): per interval, the kept window samples judged *room behind* (the ray hit something), *open air* (it hit nothing within 12 m) and *unknown* (the value was not a number: the room's record is used). Counter words 734 (room) and 727 (open, unknown in the top 8 bits). The mask of the test ray is left as it is (0x9f) until the probe from a pane's outer face along the sun's direction has said what stands in the openings.

Cost: bounded. The sampler's candidates (at most 8 a cell, nearest and strongest first from the cell lists) are weighed by a proxy that needs no ray (the share times half the sun and half the sky's upward level, never below the record); only the ONE window sample kept per pixel gets its two rays (the far-side test and the sun's shadow ray), and the history averages the rest over the frames. A cell with no window pays nothing.

**What the cut-out agent's branch must give (the closed shell, program `ffb53ed102dd9908`, in the window openings and the roof):** the far-side ray must go outside through the opening, so the shell there must not be in `pt.probe.w & 0xff` (the default mask 0x9f): give the shell in an opening the class 0x40 (blocker) or 0x20 (late), which every secondary ray leaves out already, or name the bit and it is masked out here. If the shell stays in the mask the ray of the test hits it and the pane is taken as a room's (the record): by day the hall stays dark, the failure is on the safe side. The same mask is what lets the sun's shadow ray from the outer face reach the sun through the opening.

**The temple's floor pools** are not an emissive light in the game's frame as far as the logs say: they are drawn, not lit by the lamp loop (nothing in the light grid is at the pools' places), and the likely cause of their absence in the mode is that their draws are late blended layers that the path mode does not keep. A pane's light does not bring them back: a pane lights the floor softly from its whole area, falling off with the distance, which gives the hall its soft light from the windows and no bright, sharp pool; the beams' bright ends need their own draws.

Live word (`windowshare=0.5`) and the log line (`vk: rt emitters: live words now: ... windowshare=`).

## Lamp shadows

The game lights the world from its lamps, lanterns, torches and the fairy with no shadow of their own: the lit programs' light loop applies
every lamp the cluster list names to the pixel, and the only terms on a lamp's light are the screen-space mask's (the game's SSAO-like
darkening, the same one that darkens the ambient). Ray-traced lamp shadows put a ray in that loop: from the pixel toward the lamp, against
the scene's top level, and what it finds multiplies that lamp's colour, so the lamp's whole diffuse, specular and translucency is shadowed, and
the sun's is not. RX_VK_RT bit 16; the Graphics tab's **Ray-traced lamp shadows** row. It needs no other part, and cooperates with all of them.

### Where the loop is

Every lit fragment program has one clustered light loop of the same shape (`lit-shader-lamps`, read offline from the program cache):
iteration 0 is the sun; a later iteration is a lamp, whose 96-byte record is fetched from the lamp list's storage block (a 16-bit index
out of the cluster list times 96, then a type test `!= 5`), and both paths merge at one block where phis carry the light's colour (r, g, b),
among the other slots, before nine accumulators add the diffuse, specular and translucency terms. `rt_lamp_spirv.h`'s `lamp_find` recognises
that shape from the SPIR-V alone: the loop, the branch that says "this iteration is a lamp", the lamp path's last block, the colour phis,
the record's word index and the surface position's three ids. Over the program cache's 46,410 fragment stages it recognises all but 347 of
the 24,173 that fetch lamp records (98.6%), and none of the other 22,237: 311 loops that read the same list but test `type != 202` (another
light kind), 8 whose skip test is another type, 28 that apply the light inside the lamp path (no join to scale). What varies and does not matter:
the lamp list is at word 328 of the first constant block in most programs and at 324 (the roles of the two storage blocks swapped) in others;
a record's fields are read by calls on a 64-bit address or through a second declaration of the same block as v4u32; a program may keep a colour
channel in two phis.

### The way in

`lamp_patch` links `shaders/rt_lamp_visibility.frag`'s function into the module (its types shared with the module's, its two descriptor
variables at the free set after gi's and the reflections', its capability and extension added when missing) and adds, at the end of the lamp
path and before its branch: the record's position (words 8 to 10, read from the game's own list at the record's word index), the call
`rt_lamp_main()` with the position, the surface's and the record's type (its word 0: 5 is not a light, 100 the fairy, above 100 the volume-shaped lights, which the function leaves the game's own), and for each distinct lamp operand of the
colour phis `bitcast(bitcast(v) * visibility)` in its place. No block, phi or edge is added; the sun's operands are left; a module carries
`OpModuleProcessed "rt_lamp_patch 1"` and a second patch is refused. Offline, every recognised stage was patched, with and without gi's and the
reflections' patches before it (the order `vk_progcache.cpp` applies them), and an independent checker (`work/rt/research/lamp-site-census/check_patched.py`)
found nothing wrong in the 10,777 distinct modules of each of the four orders; the function's own ray query was not run (no GPU).

### The ray

One ray from the surface to the lamp, any hit, no noise, no history. There is no normal in the loop, so the ray starts along itself: `bias +
bias_view * (metres from the camera) + bias_ray * (the ray's length)` (0.04 m, 0.003, 0.01), at most 0.6 m, and stops `stop` (0.15 m) short of
the lamp: a lantern is a sphere of radius 0.1 in the game's list and sits inside its housing. Rays are at most 100 m. The instance mask is the
reflections' (opaque, cut-out, skinned, foliage, the world outside the view); what the rays hit of the cut-out classes depends on the device:

| Device | The function | The cut classes (cut-out, foliage, cascade) |
|---|---|---|
| opacity micromaps | the FULL build | in the mask, cut by the game's alpha in the structure |
| none, `RX_VK_RT_ALPHA=1` | the ALPHA build (`rt_alpha.glsl`, as the reflections' lookup) | in the mask, cut by the baked bits tested in the ray's loop |
| none, no `RX_VK_RT_ALPHA` | the basic build | left out of the mask (a cut card would shadow whole), so the foliage, the fences, the lanterns' housings and the characters' hair and straps cast no lamp shadow (the characters' bodies are skinned instances and cast); `RX_VK_RT_LAMPS_CUTS=1` puts them back, cards whole |

In the ALPHA build the function's set has two storage buffers more, bindings 2 and 3 (the instances' table and the bits, `rt::hit::table()` and `bits()`,
as the reflections' 6 and 7): the instance has no Opaque flag in the ray, each candidate is confirmed where its micro-triangle is opaque and passed over where
it is not, and the first confirmed candidate ends the ray (terminate on first hit); past 24 candidates the rest are confirmed. What is not baked (skinned
cut-outs such as the characters' hair, mesh-shader cards, the terrain's holes: [Cut-outs without micromaps](#cut-outs-without-micromaps)) is in the mask and
hits as a whole triangle. The "off" set holds null descriptors, and a frame in which the two buffers are not made yet traces nothing (the answer is 1).
The two buffers are written into the frame's set again when either is made again. Offline, as for the basic function: the ALPHA function was linked into
every recognised stage (23,826 of 24,173) alone, after gi's patch, and after the reflections' ALPHA lookup (with and without position fetch) with and without gi's,
and the independent checker passed all 10,777 distinct modules of each of the six runs (its bindings check wants the two storage buffers at the next two bindings). Nothing is traced for a draw that is not into the scene's colour, and with the Ray tracing: show row Off the answer is 1.

Switches: `RX_VK_RT_LAMPS_BIAS`, `_BIAS_VIEW`, `_BIAS_RAY`, `_BIAS_MAX`, `_STOP`, `_STOP_SHARE`, `_LENGTH`, `_MASK`; `RX_VK_RT_LAMPS_CUTS=1` (a test, for a
device with no opacity micromaps and no `RX_VK_RT_ALPHA`: the cut classes stay in the rays' mask, so what the scene has as cut-outs casts too (the
characters' hair and straps, the lanterns' housings, banners, fences; the characters' bodies are skinned instances and cast either way), and a cut
card shadows whole); `RX_VK_RT_LAMPS_FAIRY=<0|1|2>` (0: the fairy that follows the player keeps the game's own
unshadowed light, as the volume-shaped lights do; 1: she is shadowed too; she is left out by default because a light that follows the player puts the
shadows of everything around the player over the lanterns' own; 2, a test: her light is off where the patch is, to judge the other lamps' shadows
without it); `RX_VK_RT_LAMPS_FORCE=<0-1>`
(a test: every patched lamp's light times this, no ray: 0 darkens them all, which shows the patch is in the picture); `RX_VK_RT_LAMPS_CAMERA=1`
(a test: positions are taken as camera-relative); `RX_VK_RT_LAMPS_CTL=<file>` the same while the game runs (`off`, `on`, `bias=`, `biasview=`,
`biasray=`, `biasmax=`, `stop=`, `stopshare=`, `length=`, `mask=`, `fairy=`, `force=`, `camera=`, and two of the emitter lights': `marks=<0|1>`, `list=<n>`: see
[Emitter lights](#emitter-lights)). The log: `vk: rt lamps: on ...` at the start, `the lamp
shadow linked into N fragment modules (of M ...); left alone: <reason>: n, ...` at modules 1, 100 and every 4000, a status line every 600
frames. The `on:` line says how the cut-outs are cut: by micromaps, by baked bits, or not (the cut classes out of the rays). A program that would need more descriptor sets than the device binds keeps the game's lamps (logged once).

## Cost

GPU time a frame, 4K scene with DLAA, RTX 5090, `RX_VK_PASS_TIMING=1` and the log's GPU time line:

| Part | Cost | Where |
|---|---|---|
| The structure | 0.4-0.6 ms (CPU: 0.5-0.6 ms in `scene_tlas`) | Kokiri Forest |
| `RX_VK_MESH_SHADERS=compute` itself, ray tracing or not | +1.3 ms (8.8 to 10.1 ms) | Kokiri Forest |
| AO and sun shadows | 1.2-1.4 ms native mesh shaders, about 2 ms in compute mode; 365 MB of images | Kokiri Forest |
| GI | 0.94 ms of passes (1 ray, 3 x 3 filter; 1.4 ms with 2 rays and 5 x 5); +1.9 ms on the frame with the structure at the old settings | Kokiri Forest |
| Reflections | +1.6-1.8 ms; +0.8-1.0 ms | Lake Hylia; Kakariko and the Market |
| Lamp shadows | not measured yet | |
| Lantern lights in the picture | not measured yet (the pass at half size and its upsample; the Lamps picture at full size was 6 to 8 ms at the Market's door) | |

The reflections run inside the game's lit passes, so the pass report cannot name them apart.

### Persistent instances (`RX_VK_RT_PERSIST`)

The top level was made again each frame from every instance, though 90 % of them (the models the camera drew once and the static shadow map's casters, 8,283 and 1,815 in the Market) do not change, at
1.4 to 1.7 microseconds each; more than half of that is the near-duplicate search (`near_first`), run for each kept instance each frame to reach the same answer. With the store, **on by default** (`RX_VK_RT_PERSIST=0` makes the top level from every instance each frame as before, `check` is the comparison below; the log says once which runs, and what keeps it off), those kept instances keep a **slot**: a row of the instance array that lasts (`vk_rt_inst.cpp`, the logic in `rt_inst_policy.h`). The rows come first, `stable()` of them in 256s
with room for a frame's new ones; the instances placed this frame (the camera's draws, the characters, the ground, the mesh cards) come after, as before, so the number of an instance
(`InstanceId`, what the tables of `rt::hit` and the exact test are indexed by) is its slot for a kept one and `stable() + i` for the others: no shader changes. A frame writes the rows that changed
(`vkCmdUpdateBuffer` of each run, the same for the tables' rows), builds the top level (mode BUILD, over the rows and the frame's instances; a free row is inactive: mask 0, reference 0) and nothing else.

What is looked at when. A kept instance is looked at **once in 16 frames** (the slot's number mod the frame's; once in 4 with bits or an exact record, whose bindless texture slot lives 8 frames) and at
once when its bottom level changed or went (`bottom_changed`, from `drop_blas` and from `b.shown`, which turns a kBlocker into a kCaster); then the old rules run for it as they did every frame: the
memory written since, the bottom level's rebuild, the mask, the custom index (a material slot that is known later), the bits; the row is written only if its 64 bytes differ. The near-duplicate search
runs **once, when a slot is made**, against the stored instances' cells (`near_dup`) and the frame's own. An instance the camera draws that stands where a stored one does (the same key, or a near
duplicate) **hides** it for the frame (mask 0, reference 0 in its row, written back the frame after): the rule that the camera's draw wins over a kept one at its place. A bottom level a slot uses is
**pinned**: the idle rule (900 frames) and the budget do not let it go. A loading screen lets the remembered slots go, another area's batch the static ones, as their old sets did.

Kept out of it (the old path, one line in the log says which): `RX_VK_RT_SCENE_BIG`, `_LEAVE`, `_WHO`, a control file (`RX_VK_RT_SCENE_CTL`) **only while it holds a leave rule or sun probes** (an idle one, empty or with other words, keeps the store on: a run with the usual `leave.ctl` set had the store off for the whole run, 11,500 to 13,400 instances placed each frame at 2.6 to 2.9 microseconds each, 33 ms of CPU in the top level and 23 ms where only 2,000 were placed, the statics and the remembered models still walked; `vk: rt scene big: the control file now has a leave rule or sun probes: the instance store is off` says when it goes off and back on) and `RX_VK_RT_DEBUG`, the hit views among it (they list instances by number). Terrain patches and characters, mesh cards and falling leaves are placed each frame as before (they change, or are few); so are the frame's own draws.
The census counters of `rt::hit` (`RX_VK_RT_ALPHA_CENSUS`) count the kept instances when they are written, not each frame.

**Materials.** An instance's custom index is its geometry's material slot, which a lit draw assigns after the instance was first written (and, for a model the camera draws again, after
its slot was last looked at). `material_note` watches its geometry: when its slot or the tinted objects' map changes, the store's slots of that geometry (kept by the geometry's hash)
are marked to be written again at their next look, which is the next frame's whatever their turn. A slot hidden by a camera draw is looked at when it shows again.

**The bounds** (`rt_inst_bound.h`, applied every 64 presents from `scene_present`). A kept instance pins its bottom level (`Store::pinned`), and #727's two rules that let bottom levels go skip what is pinned: the
idle rule (`RX_VK_RT_KEEP`, 900 frames) and the budget (`RX_VK_RT_BLAS_MB`, whose loop takes only levels not used within 2 frames, which a kept instance's level is on the old path too, where the loop of
remembered models refreshes `used` each frame). Nothing else aged a remembered model: only a bottom level that was gone, memory the game wrote (checked once in 16 frames) or a loading screen or a 30 m jump let one go,
and `RX_VK_RT_KEEP_AGE` was off. So the kept set, the bottom levels and the video memory grew with every model the camera drew for eight frames, for as long as the camera went into models it had not drawn: a session
of 18 minutes in the Market reached 13,700 slots (11,900 remembered), 25,000 bottom level entries (2.3 GB, with the budget at 3 GB so that it never ran), 12.1 of 13.6 GB of video memory, and the machine stopped; a
minute's walk on the old path (10,945 instances) never showed it. The bounds, on by default, let **remembered** models go (the static shadow map's casters are the area's and go with it), the least recently
drawn first: one the camera has not drawn for 9,000 ticks (`RX_VK_RT_INST_AGE`; 2.5 minutes at 60 frames, 10 at 15), the slots over 9,000 (`RX_VK_RT_INST_MAX`; the old path held 8,283 in a minute) down to 95 % of
it, the bottom levels over 90 % of the budget down to 80 % of it, the video memory over 85 % of what the driver allows (`vram_usage`) down to 80 %, and, only while a table refused something since the last pass and what kept records ALONE hold of it is over half its capacity, enough slots to bring that to 35 % (a tenth of the remembered ones at most, 16 at least): the
bindless table (slots no texture was asked for in 8 frames, only kept records' touches) and the residuals' table (entries no lit draw asked for in 2 frames, only kept records' turns). **What fills the residuals' table**: one entry
for each program and set of the draw's words a lit draw folded (`entry_for`; the words change with the hour, with a tint, with wetness: a new entry each), reclaimed only when the table is full and an entry went unused for 2 frames
(`take_slot`), so a table that has run a while has all 2,048 entries given out and is 'full' without being short: the first version of this rule counted that and let 5 % of the kept set go at every pass for ever. A kept
record's turn keeps its entry in use (`use_raw`), so a slot's release frees the entries only it keeps (the table's `held_by_records`), at the next 2 frames; one that a lit draw also asks for stays. After a pass that let
slots go for a table, the next pass compares what the records hold: not lower, and the rule is silent for 3,000 ticks (`TableGuard`; the table is held by what the camera draws, and a size for the table is the answer, see below). A slot let go is released, its model leaves the map of remembered ones (it comes again when the camera draws it for 8 frames) and its bottom
level is dropped when nothing holds or draws it; a pass that let go for the bottom levels or the video memory keeps remembered models from taking slots for 300 ticks (they would be built at once again). The picture
loses what a model the camera has not drawn for minutes shaded or showed in a reflection from behind it; the models in view and the last 9,000 ticks' are kept. `RX_VK_RT_KEEP_AGE` now defaults to the same age (0: none), and
`RX_VK_RT_INST_BOUND=0` turns every bound off. Every 600 presents `vk: rt scene bound:` says the stored slots, the oldest remembered one's age, the bottom levels (entries, built, MB of the budget, pinned by slots, held by
nothing), the video memory against what is allowed and what the bounds let go by reason; `vk: rt scene bound:` also says the two tables, the bindless table's slots in use and held by kept records alone, the residuals' table's entries given out, held within 2 frames and held by kept records alone, and what each has refused for room since the start. `vk: rt scene: WARNING:` says it where the bottom levels pass 90 % of the budget or the video memory 90 % of what is allowed.

**An area change.** A frame with no scene between two with one (a loading screen) is a gap: the remembered models are the area before's, their slots are let go (`vk: rt inst: a gap in the frames ...: <n>
remembered model slots let go`, with how many slots are live and how many bottom levels they still pin), every row is written again, and the lists are emptied, as the old code emptied the map. The static shadow map's casters
stay through a gap (the same area drawn again) and go when another area's batch comes, or none 30 frames after a loading screen that overwrote them (`vk: rt scene: the static shadow map is drawn again ...`
or `no static shadow map batch ...`, then `vk: rt inst: the static shadow map's set is let go ...: <n> static shadow map caster slots let go`); a caster whose memory was written since it was noted is let go one by one.
A camera jump of more than 30 m (a teleport in the area) lets the remembered models go (`vk: rt inst: the camera jumped more than 30 m: ...`) and keeps the casters. A bottom level a let-go slot pinned is
let go by the idle rule or the budget as any other. The pins of what is left are the live slots'.

**What a frame walks.** The static shadow map's casters are walked by index lists too: a frame looks at the casters with no slot (new, refused, and the ground's patches, which are placed each frame) and the stored ones whose
turn it is; the lists are made again when the vector's indices moved (casters erased, the set let go) and extended by the casters it gained. The remembered models are not walked as a map any more: a frame looks at the list of those that have no slot yet (new, or refused), the stored ones whose turn it is (one in 16,
one in 4 with bits; all with `check`) and, once in 16 frames, the dormant ones (`T.remembered_work`).

**The hit records** (`RX_VK_RT_HIT=1`) live on the store: the record table's row is the instance's number, the slot's for a kept one (as the 16-byte bits' rows and the exact test's are), the frame's placed ones after
them; a record is made when the slot is written (`hrec::place`, at its look: one in 16 frames) and kept by what it names, each looked after on its **turn, one in 4 frames** (inside the 8 a bindless slot lives; all of
them with `check`), `hrec::keep_row`:
- **the bindless slots** it names (the colour's, the residual's six, the alpha's, the ground's map) are kept in use (`bindless::touch`: a slot nothing used for 8 frames is let go and given again, and a record
  naming it would then show another texture). A record keeps with it **how many times each slot had been given** when it was made, and a touch of a slot given again since (a loading screen of more than 8 frames
  lets every slot go, the new area's textures take their numbers, and a kept caster's row still named them) is refused: the record is made again. The table remembers what each slot was given for (the texture and the view) and, when textures have been destroyed since the last frame, asks for them again: a
  slot whose texture or view is not the one it was given for is **stale**, a touch of it is refused, the record is made again and the slot is let go by the idle rule as before;
- **the residual's entry** in the table of residuals (kept as long as a lit draw asks for it, else given to another residual when the table is full) is used this frame by its generation (`recipe::use_raw`);
  one given away makes the record to be made again (which falls back to the one texture, as the old path did for a geometry no lit draw has been seen of lately). The entry a record was made from is
  asked, not the record's own residual: a record that fell back for a stream it cannot read (`kPlStream`) has none, and its reason turns to `kPlStale` (`rflags` bits 8 to 15, 0x34 to 0x37) when the entry goes to
  another residual, which the check showed in the Market after a teleport, where the new area's residuals take the table's entries the old area's draws held;
- **the addresses** of the game's index and vertex streams (as a recording binds them) are the pools' state when the record was made: `gpu_pools_generation()` (a pool made, replaced or let go) is kept with the
  row, and a row made under another is made again at its next look. A mirror made for a pool that had none changes the address and is not told by it: the look one in 16 frames makes it again.
  **A record never names memory that is gone**, and the turn is not what keeps that: a stored row stays on the GPU for every frame after the one that wrote it, while the replay gives pools' mirrors and
  imports back (a mirror idle for long or for room, a retired pool's import, an evicted one, a sparse mirror's block; the game's memory does not move, the copy of it the shader reads does) and destroys the
  buffer once the GPU is past the recording it was given back in, a frame that began before. Its deferral covers the work recorded before the giving back, not a row the next frames still read: a ray that hit
  the instance read an address in a destroyed buffer, which is a GPU page fault (the blue screens of 2026-11-17 were Windows' scheduler failing on one; with hardware scheduling off it is `submit failed (-4)`,
  `device fault: GPU page fault detected`, `read invalid at ...`, right after `mirror of pool ... given back`). The replay keeps a ring of the address ranges it gave back (`rt_addr_guard.h`, `gpu_given_back_since`:
  the buffer's device address and size, the pool, the submission, numbered in order, 256 of them), and **before every upload of the records** (`hrec::flush`, the exact test's flush alike) each row of the table, kept
  or placed, is looked at against the ranges given back since the last look: a row with an address of the index, the vertex, the colour or a recipe stream in one is **withdrawn**, written as "in no buffer" (`kWhyAddress`:
  the shaders answer with the instance's mean albedo; the exact test's row is none, the bits alone), whatever its turn, and the stored rows are written whole. The test is by range, not by generation: a buffer that
  comes back at the same address with other contents does not revive a row (the row is its old self until its slot is made again, which reads the buffers as they are), and a pool made or replaced does not
  withdraw rows that name buffers still alive. A ring overrun since the last look (more than 256 given back) withdraws every row that names an address, and a range whose buffer had no known address counts as every
  address. `vk: rt hit: <n> records withdrawn in the last 600 frames ...` says how many, and a device fault now adds `vk:   address: <addr> is in <where>`: a buffer given back (which kind, its range, its pool,
  how many submissions ago), a live import or mirror, a bottom level's or the scene's other buffers, or no buffer known. The scene's other uses of the game's addresses are resolved in the recording that uses them
  (builds, the skinning pass, the cut-outs' bake, the temporal pass) and are protected by the replay's deferral as the game's own draws are;
- **a texture that moved or went** (the same rule for images). The bindless table's descriptors name the views of the game's textures for as long as a slot is kept, and a kept record names the slot. The renderer
  moves textures (the VRAM compaction, from `vk: VRAM compaction <n> begins`: a new image at the new place, the old view and image let go once the GPU is past the copy, then the allocator frees the block) and
  destroys them (`vk: <n> textures retired`); the table was told only through `texture_destroy_generation`, which marked the slot stale, so a touch was refused, but its descriptor still named the old view and a ray
  of a frame after the move sampled an image whose memory was gone: a GPU page fault in none of the buffers (the Market, 2026-11-17, the first compaction of a run, four lines after it began). The texture side now
  says it (`rt::bindless::texture_gone`, from `destroy_later` and from the compaction's move, before the old view is queued); the table writes the dummy into every live slot that names the texture, at its next
  call (`prepare` and `touch`, `slot_for` and `frame`, which every recording of the scene passes through before a ray is traced), and marks it stale. A record that names such a slot reads the dummy until its turn
  makes it again (`vk: rt bindless: <n> slots pointed at the dummy`). The scene's other uses of a texture's view (the cut-outs' bakes, the emitters' colour, the census, the holes, the guides) take the view in the
  recording that uses it, after the texture's last move, and keep none between frames; the render targets they read are never moved (the compaction takes only textures that are not render targets). An image has no
  device address, so a fault in none of the buffers adds `vk:   textures: ...`: whether a compaction moved textures lately and when its old images went, and how many textures were destroyed and when.
- **the lit draw's values the record was made from** (the program, the coordinate's matrix, the streams) are one set for a geometry, the last textured lit draw of it, whichever instance drew it: that was the old
  path's rule and is kept (a model placed twice with other tilings has the last drawn's matrix in both records). A kept record keeps the set alive (its age, 600 frames, is run only against geometry with no record
  kept), and a set let go tells the store, so the records of it are made again without it, as the old rules make them;
- **what the lit draw told** (`hrec::lit_draw`: the program, the coordinate's stream, the recipe's words, the ground's entry) is hashed when a lit draw of the geometry differs from the one before's, and the store's
  slots of that geometry are made again (as a late material does): a model the camera draws lit, and then leaves, takes its new record.
The records of the frame's own instances (the camera's draws, characters, the ground, the cards) are made each frame as before. `RX_VK_RT_PERSIST=check` compares each stored record with the one `hrec::expected`
makes now (the same rules, no log or count), word by word: `vk: rt inst: check, frame <n>: slot ...: its hit record differs ... in <field>: stored, now`, counted as "hit records that are not the one the old rules make
now". A slot to be made again is not compared.

**The kept set's bound** (`RX_VK_RT_KEEP_BOUND=<m>`, `RX_VK_RT_KEEP_AGE=<frames>`, both 0 = off, only with the store): a remembered model farther from the camera than the bound has no slot until the camera is within
nine tenths of it again (the entry stays in the map; its bottom level is unpinned, so the budget may take it, and it is let go of whole then, as before), and one the camera has not drawn for the age is
let go of. In the Market by day the kept casters are 94 % within 100 m and none is older than 3,600 frames, so a bound of 100 m takes about 6 % of them and the age none: the rule is for towns
that are not dense (and for the walk through one), not a cure for this one. `vk: rt inst:` counts those sent, woken and aged out. The statics of the shadow map are not bounded (their matrix is the level's
for the batched ones, no place of their own).

`RX_VK_RT_PERSIST=check` uses the store and, each frame, compares it with what the old rules say it should hold, over the kept sets without their side effects (every slot looked at every frame): a
slot with no source (a caster or remembered model that is gone), a source the old rules would place that has no slot and that no stored or camera instance stands at, a slot whose transform,
custom index, mask, flags or reference differ from what `place` gives now, a slot hidden with no camera instance at its place or not hidden with one (judged after what the camera's draws hid and no longer hide is shown again). A source with no slot because the frame's rows are all taken (the first frames of an area: 512 slots a frame) is not a mismatch, it is counted as waiting. `vk: rt inst: check, frame <n>: ...` tells the
first 40 in full (which slot, which key, which field, the values); the status line counts them. Not compared: the opaque bit of the flags (the bits' business), and which of two near duplicates
among the kept ones stands (the old loops took the first the map gave: nothing says it was the right one). `vk: rt inst: <n> slots live ...` every 600 frames: the slots (static casters,
remembered models), the hidden, the rows and their room, and a frame's rows written, runs and instances placed fresh after the rows, and the full writes (the first frame, a new buffer, a gap, every 256 frames,
which keep the CPU's copy and the buffer in step whatever was recorded and not submitted).

### Where the top level's CPU time goes (`RX_VK_RT_COST=1`)

`scene_tlas` costs about 1.4 to 1.7 microseconds an instance on the render thread, in the Market by day 8 to 17 ms. With `RX_VK_RT_COST=1` (off; with it off each hook is one load)
the log has, every 600 frames beside the scene's status line, `vk: rt scene cost (a frame, over <n>)`: the top level's CPU time and how it divides, in milliseconds: the loop over the
frame's notes, carried draws and the static shadow map's casters; the near-duplicate search (`near_first`) summed over its calls, with the number of calls and how many were for kept
instances; the walk of the remembered models; `place` and, inside it, the hooks' records (`hit::place`, `hit::tally`, `hrec::place`); the instances' upload and flushes with the bytes they
write; and how many notes, statics and remembered entries a frame looked at. Three more lines say the **kept** instances placed in a frame (the remembered models and the static map's casters)
by class (casters 0x80, blockers 0x40, cutouts, others) and distance from the camera (under 25, 50, 100, 200, 400 m, farther), and by frames since the camera drew them: the numbers a bound
on the kept set is chosen from. With the switch on a second set of lines names what ray tracing costs the replay thread outside the top level, a frame's mean in milliseconds, largest first, with calls and microseconds a call:
the game's lamp list, the emission census, the emitter lights' look at each draw, `scene_note_draw`, `mask_note_draw`, `gi_note_draw`, the traced AO before the combine, the guide buffers', GI's,
the reflections' and the lamps' before-draw hooks, the four sets bound to a lit draw, the three after-draw hooks, `scene_xfb_wanted`, the hooks after a compute dispatch, and the frame's end.
The spans nest (the loops contain `place` and the search), so they do not add up to the total; the clock is `prof_now()`, about 15 ns a read.

## Switches

| Switch | What it does |
|---|---|
| `RX_VK_RT=<bits>` | 1 AO, 2 sun shadows, 4 GI, 8 reflections, 16 lamp shadows, 32 the lantern lights in the picture (needs 4 in the injected way only); over the Graphics tab's rows. Read once |
| `RX_VK_RT_REFL_WAY=<inline\|buffer>` | the reflections' way: `inline` (the default: #727's lookup, a ray query in every lit fragment) or `buffer` (the [reflection buffer](#reflection-buffer): the lit programs store a request, one compute pass traces). Read once |
| `RX_VK_RT_REFL_SIZE=<full\|half>`, `RX_VK_RT_REFL_BUF_VECTOR=<degrees>`, `RX_VK_RT_REFL_BUF_VIRTUAL=<0\|1>`, `RX_VK_RT_REFL_BUF_SEARCH=<0..3>` | the buffer way's buffer size (the scene's, or half); how far the vector of the request a lookup reads may be from its own before the answer is not taken (10); the buffer read at the reflection's image a frame ago (1); the texels round it looked at for a request with a near vector (2). The control file takes `virtual=`, `search=`, `vector=` too |
| `RX_VK_RT_REFL_HIT=<0\|1\|2>`, `RX_VK_RT_REFL_HIT_LIGHTS=<0\|1>` | the buffer way's pass: a hit's colour from the game's textures (needs `RX_VK_RT_HIT=1`; 1) and the light grid's lights at the hit (1); the control file's `hit=`, `hitlights=`, `hitrays=`, `hitsteps=`, `hitlod=` act at once |
| `RX_VK_RT=64` (bit), `RX_VK_RT_PT=<probe\|sun\|off>`, `RX_VK_RT_PT_CTL=<file>` | the [path-traced mode](#path-traced-mode): P0 measures (the guides' coverage by pixel, the light units' factor, the fog's place, the environment cube), P1 draws the sun and the sky on the covered pixels, accumulated while the camera stands; the words and `RX_VK_RT_PT_*` switches are in its section |
| `RX_VK_RT_GUIDES=<0\|1>` | the [guide buffers](#guide-buffers): the shading normal, roughness, albedo and F0 the lit programs store (unset: on when the lantern lights' deferred way is wanted). Read once |
| `RX_VK_RT_DI_WAY=<inject\|deferred>`, the control file's `diway=auto\|inject\|deferred` | the lantern lights' way in: injected into global illumination's added term (needs bit 4; no highlights, no normal maps), or deferred on the guides (default when they are on): [Lantern lights in the picture](#lantern-lights-in-the-picture) |
| `RX_VK_RT_DI_CUT=<0..0.25>`, `RX_VK_RT_DI_FLOOR=<0..0.1>`, `RX_VK_RT_DI_SIZE`, the control file's `dicut=`, `difloor=`, `disize=` | the deferred way's relative cut (a light traces only if it weighs that share of the pixel's lights), floor (a pixel whose unshadowed light is under that share of its own colour takes none) and size, **over the Ray-traced lantern lights row's step while they are set** (Low: half, 0.10; Medium: half, 0.05; High: full, 0.05; Ultra: full, 0, floor 0; the floor 0.005 otherwise); 0 is every light traced |
| `RX_VK_RT_DI_FALLBACK=<0\|1>`, `RX_VK_RT_DI_MID=<x>`, the control file's `difallback=`, `dimid=` | the deferred way's fallback for a pixel with no guide or no albedo: the depth's normal and the hue of its own lit colour at a mid reflectance (1, 0.5) |
| `RX_VK_RT_VIEW_GAMMA=<x>`, `RX_VK_RT_VIEW_DETAIL=<degrees>` | the guide views' display encode undone (2.2) and the Normal-map detail view's white angle (30) |
| `RX_VK_RT_DI_SPECULAR=<x>`, the control file's `dispec=<x>` | the lantern lights' highlights' strength against the diffuse term's (1; 0: none; deferred way only): the first sets the Highlights look row for the run (its nearest step), the second is over the row while it is set |
| `RX_VK_RT_DI_SIZE=<half\|full>`, the control file's `di=0\|1`, `disize=half\|full` | the lantern lights in the picture: the size the pass is computed at (half), and while the game runs whether the term is added and at what size: see [Lantern lights in the picture](#lantern-lights-in-the-picture) |
| `RX_VK_RT_KEEP_BOUND=<m>`, `RX_VK_RT_KEEP_AGE=<frames>` | with the instance store: remembered models farther from the camera than that have no slot, and those not drawn for that long are let go of. 0 (off) |
| `RX_VK_RT_INST_MAX=<n>`, `RX_VK_RT_INST_AGE=<ticks>`, `RX_VK_RT_INST_BOUND=0` | the store's [bounds](#persistent-instances-rx_vk_rt_persist): at most 9,000 remembered slots, none left undrawn for 9,000 ticks, `0` of either: none; `RX_VK_RT_INST_BOUND=0`: every bound off |
| `RX_VK_RT_PERSIST=0\|1\|check` | the [persistent instances](#persistent-instances-rx_vk_rt_persist): the models the camera drew and the static shadow map's casters keep a slot in the top level, written when they change. `1` (the default) the store, `0` the old path exactly, `check` the store and its comparison with the old rules each frame, logged. Read once |
| `RX_VK_RT_GI_HIT=0\|1\|2\|lite`, `RX_VK_RT_GI_HITLIGHTS`, `RX_VK_RT_GI_HITRAYS`, `RX_VK_RT_GI_HITOPS`, `RX_VK_RT_GI_HITLOD` | the bounce light's hit: [the game's colour and our lights](#the-bounce-lights-hit-the-games-colour-and-our-lights-rx_vk_rt_gi_hit). Off |
| `RX_VK_RT_COST=<0\|1>` | where the top level's CPU time goes, and the kept instances by distance, class and age: [Where the top level's CPU time goes](#where-the-top-levels-cpu-time-goes-rx_vk_rt_cost1). Off |
| `RX_VK_RT_SCENE_BIG=<n>`, `RX_VK_RT_SCENE_LEAVE=<key>,...`, `RX_VK_RT_SCENE_CTL=<file>`, `RX_VK_RT_SCENE_WHO=x,y;...` | the n largest instances of the top level and the n largest above the camera told every 600 frames with the passes that drew them; a test that leaves named geometries out, and the sun probes: what the mask part's sun ray meets at points of the picture; the live file's `leave=<key>,mesh,nobox,class:<mask>,...` / `leave=` / `who=`: see [Big geometry](#big-geometry-rx_vk_rt_scene_big) |
| <kbd>F8</kbd> (not a switch) | the Ray tracing: show row's key: the traced picture or the game's own, while the game runs |
| <kbd>F4</kbd>, <kbd>F5</kbd>, <kbd>F6</kbd> (not a switch) | the look settings' keys: F4 chooses the next setting, F5 and F6 step it down and up, while the game runs ([Look settings](#look-settings)) |
| <kbd>F7</kbd> (not a switch) | the Ray tracing: view row's key: the next picture alone (AO, Sun shadows, Lamps, GI, Reflections, the guide buffers' Normal, Roughness, Albedo, F0, Guide coverage, then Off) |
| `RX_VK_RT_DEBUG_GAIN=<x>` | the brightness of the scene part's debug picture (`tlas...`) and of the Ray tracing: view row's AO, Sun shadows and Lamps pictures (1 unset: a white pixel is 1.0; the game's exposure follows the picture; also the guide pictures') |
| `RX_VK_RT_VIEWS=1` | links the reflections' picture-storing build of their lookup at the start (slower; `RX_VK_RT_DEBUG=refl...` does too), so that the Ray tracing: view row can show Reflections. Shows nothing by itself |
| `RX_VK_RT_VIEW=<view>` | the Ray tracing: view row moved to `ao`, `sun`, `lamps`, `gi`, `refl` or, ours, `normal`, `roughness`, `albedo`, `f0`, `guides` once at the start, as F7 would: for a run with no keyboard |
| `RX_VK_MESH_SHADERS=compute` | the mesh-shader foliage in the structure ([development guide](development.md#the-gpu)) |
| `RX_VK_RT_DEBUG=<view>` | a debug picture instead of a part's result. Scene: `tlas` (agreement with the game's depth), `tlasn`, `tlasd`, `tlasi`, `tlasf` (front faces), `tlasm` (materials), `tlase` (emission over the materials dimmed to a fifth), `tlasg` (hit normals), `tlass` / `tlasu` (what covers a point towards the sun / straight up). Mask: `worldpos`, `normal`, `depth`, `ao`, `shadow`, `ao_raw`, `shadow_raw`, `count`, `mask_r` to `mask_a`. GI: `gi`, `gi_raw`, `gi_normal`, `gi_frames`, `gi_hits`, `gi_scale`, `gi_added`. Reflections: `refl`, `reflr` (roughness), `reflh` (hit kinds), `reflw` (share), `reflt`, `refln`, `reflv` |
| `RX_VK_RT_DEBUG_MASK=<mask>`, `RX_VK_RT_DEBUG_POINT=x,y`, `RX_VK_RT_DEBUG_FILE=<file>` | the scene views' instance mask; the point whose covering instance is logged; a file naming the view and mask, read every 30 presents |
| `RX_VK_RT_TUNE=<file>` | AO and sun shadows: `NAME=value` lines (the switches without `RX_VK_RT_`, and `BITS`), read every 20 frames |
| `RX_VK_RT_LAMPS_BIAS`, `RX_VK_RT_LAMPS_STOP`, `RX_VK_RT_LAMPS_FORCE`, `RX_VK_RT_LAMPS_CTL=<file>`, ... | the lamp shadows' ray offsets (0.04 m, 0.15 m), a forced answer (a test), the control file: see [Lamp shadows](#lamp-shadows) |
| `RX_VK_RT_GI_CTL=<file>`, `RX_VK_RT_REFL_CTL=<file>` | GI's and the reflections' switches while the game runs: words such as `off`, `on`, `view=gi`, `add=2`, `rough=0.35`, `clock=22` (the world clock set to that hour, as the Cheats page does; an area takes it when it loads again), read once a frame (the heads of `vk_rt_gi.cpp` and `vk_rt_refl.cpp` list them) |
| `RX_VK_RT_AO_STRENGTH`, `RX_VK_RT_AO_RADIUS`, `RX_VK_RT_AO_FALLOFF` | the AO's darkness (1), reach (0.8 m) and falloff (0.5) |
| `RX_VK_RT_AO_QUALITY=<0-4>`, `RX_VK_RT_AO_INTO_SSAO=0` | the AO's step over the row's (0 Off to 4 Ultra); the AO written over the mask's R after the combine, the game's SSAO running too, instead of into the game's SSAO image (1) |
| `RX_VK_RT_SUN_SOFT`, `RX_VK_RT_SUN_GATE=<lo>,<hi>[,<on>,<off>]` | the sun's angular radius (0.5 degrees); the gate (0.25, 0.4, 1.15, 1.25; `0`: no gate) |
| `RX_VK_RT_SUN_KEEP=1` | debug: the traced sun shadow added to the game's (the darker of the two) instead of in its place (0, the default) |
| `RX_VK_RT_CHANNELS=<rgba>`, `RX_VK_RT_FORCE=r,g,b,a` | what goes into each mask channel; a channel forced to a value |
| `RX_VK_RT_GI_ADD`, `RX_VK_RT_GI_STRENGTH`, `RX_VK_RT_GI_LENGTH`, `RX_VK_RT_GI_AREA=<map>` | the light added (2), the scale's strength (1), the rays' reach (8 m), an area's row |
| `RX_VK_RT_REFL_STRENGTH`, `RX_VK_RT_REFL_ROUGH`, `RX_VK_RT_REFL_METAL_ROUGH`, `RX_VK_RT_REFL_MASK` | the traced share (1), the roughness cutoffs (0.35, and 0.65 for material `F0`; set, they hold over the max roughness row), the rays' mask (151) |
| `RX_VK_RT_REFL_SCREEN=1` | screen-space hits back in the reflections (off: every hit from the structure) |
| `RX_VK_RT_REFL_GLOW`, `RX_VK_RT_REFL_NEAR`, `RX_VK_RT_REFL_NEAR_FAR`, `RX_VK_RT_REFL_BOUND` | a hit's emission scale (1); the near-hit fade, metres and metres a metre of distance (0.1, 0.004); a flat-lit hit's bound against the kept picture around it (1.5, 0 none) |
| `RX_VK_RT_MESH_EVERY=<n>` | a mesh draw, or a draw captured by transform feedback, captured every n-th frame (4) |
| `RX_VK_RT_LEAF_PROGS=<keys>`, `=none` | the falling leaves' programs captured for the sun's rays (`5bea5f63bbd3d665`); none |
| `RX_VK_RT_XFB=0` | the cascades' transform feedback capture off (on by default: the Lost Woods' falling leaves in) |
| `RX_VK_RT_REMEMBER=0` | static models out of the camera's view not kept as casters (interiors lose their roofs) |
| `RX_VK_RT_EMISSION=0`, `RX_VK_RT_EMISSION_GAIN`, `RX_VK_RT_EMISSION_DEFAULTS=1` | no emission records; their scale (1); records also for programs whose glow words are all defaults |
| `RX_VK_RT_REFL_OWN=0` | a self-lit hit lit flat instead of from the kept picture |
| `RX_VK_RT_REFL_SHEEN`, `_TINT`, `_SHARE` | a gem's sphere map traced: gain (1, 0 the game's map), the map's tint on it (1), the traced share (1) |
| `RX_VK_RT_TINT=0`, `RX_VK_RT_TINT_PROGS=<key>,...` | no material tint; the programs whose albedo record takes its tint (the rupees') |
| `RX_VK_RT_TINT_SHEEN=<hex>` | the c2 offset of a tinted program's sphere map, its own light's texture (default its second sRGB one; 0: none) |
| `RX_VK_RT_NEAR_DEDUPE=0` | a geometry placed once at its exact place only, not within 2 cm |
| `RX_VK_RT_REMEMBER_SKINNED=0` | skinned objects out of the camera's view not kept |
| `RX_VK_RT_STATIC_MAP=0`, `RX_VK_RT_STATIC_MESH=0` | the static shadow map's casters, or its mesh draws, not taken |
| `RX_VK_RT_ALPHA=1` | on a device with no opacity micromaps, the cut-outs' opacity is baked into a buffer (the micromaps' bake, level 4 or 5) and tested in the rays' candidate loop: fences, plant cards and leaves have their shapes in the AO, sun shadows, global illumination and reflections. Off by default. Terrain holes stay whole triangles: [Cut-outs without micromaps](#cut-outs-without-micromaps) |
| `RX_VK_RT_ALPHA_LEVEL=<3..5>`, `RX_VK_RT_ALPHA_MB=<n>`, `RX_VK_RT_ALPHA_TRIS=<n>`, `RX_VK_RT_ALPHA_REBAKE=0` | the cut-outs' bits' subdivision level (4, and 5 for a draw of up to 4096 triangles while the arena is under 5/8 full; set, it is for every draw), the arena's size (128 MB), triangles baked a frame at most (200000), and not baking again when textures were made again (default: bits are made again when their texture is another) |
| `RX_VK_RT_ALPHA_MESH_LEVEL=<3..5>`, `RX_VK_RT_ALPHA_SKINNED=0`, `RX_VK_RT_ALPHA_CENSUS=1` | the mesh cards' bits' level (5), skinned cut-outs left whole (default: they have bits), and every 600 frames a census of the top level's instances by class and by why an instance has no bits: [Cut-outs without micromaps](#cut-outs-without-micromaps) |
| `RX_VK_RT_LIGHTS=1` | reads the game's list of local lights each frame, on its own (no other part is needed; nothing uses it yet): [Local lights](#local-lights) |
| `RX_VK_RT_LIGHTS_LOG=<n>` | every n-th frame with a list, a `vk: rt: lights:` line: the count and the first four lamps |
| `RX_VK_RT_EMITTERS=<0\|1>` | our emitter lights (the lanterns' bulbs) join the lamp list of `rt::lights()`; on by default when `RX_VK_RT_LIGHTS` is on: [Emitter lights](#emitter-lights) |
| `RX_VK_RT_EMITTER_GAIN=<x>` | the Lantern light look setting for the run, its nearest step (unset: x0.328, chosen by eye on 2026-11-16 in the final picture with the deferred lantern light); the row and <kbd>F5</kbd> / <kbd>F6</kbd> change it while the game runs |
| `RX_VK_RT_LOOK_WINDOW=<x>`, `RX_VK_RT_LOOK_REACH=<x>`, `RX_VK_RT_LOOK_WARMTH=<steps>`, `RX_VK_RT_DI_SPECULAR=<x>` | the Window light, Light reach, Light warmth and Highlights look settings for the run, each its nearest step ([Look settings](#look-settings)) |
| `RX_VK_RT_EMITTER_CUTOFF=<x>`, `RX_VK_RT_EMITTER_RANGE=<m>`, `RX_VK_RT_EMITTER_KEEP=<n>`, `RX_VK_RT_EMITTER_MAX=<x>`, `RX_VK_RT_BULB_RADIUS=<m>` | the irradiance where a light's range ends (0.02), the longest range (30 m), the frames after which an undrawn light goes (0: held for the area), the colour a light has at its surface (100), a bulb light's radius (0.15 m) |
| `RX_VK_RT_PANES=<0\|1>`, `RX_VK_RT_PANE_SHARE=<x>` | the panes (lit surfaces that glow by a draw word) are lights of ours (1), and the part of their folded colour that is light (0.5) |
| `RX_VK_RT_SHOW_LAMPS=<all\|game\|emitters>` | the Lamps picture shows the game's lamps and ours (`all`, the default), the game's alone, or ours alone |
| `RX_VK_RT_CENSUS=<n>` | every n-th frame, a line for each distinct program the scene takes (vertex attributes, textures, the colour and alpha picks) and totals by class: [Census](#census) |
| `RX_VK_RT_EMIT_CENSUS=<n>` | every n-th frame, a `vk: rt emit:` line (key=value words) for each distinct draw whose fragment program emits light of its own, and a summary: [Emission census](#emission-census) |
| `RX_VK_RT_ALPHA_FADE=0|1` (1), `fade=0|1` in the control file | with a cut-out's alpha reference (the material block's word c5[108]) outside (0, 1]: read as the game reads it (1: over 1 the model is left out, at or under 0 it is whole) or as before (0: taken as 0.5): [Cut-outs that fade out](#cut-outs-that-fade-out) |
| `RX_VK_RT_ALPHA_FADEOUT=0|1` (0), `fadeout=0|1` in the control file | a cut-out instance whose program the game discards the most of beyond the texture's alpha (a distance term, a noise, a fade word; read from the program's SPIR-V) is taken by no ray; off, nothing is evaluated unless a scene probe is set: [Cut-outs that fade out](#cut-outs-that-fade-out) |
| `RX_VK_RT_SHELL=0|1` (0), `RX_VK_RT_ROOFKEEP=0|1` (0), `shell=` and `roofkeep=` in the path mode's control file | inside a building the mode's rays leave the shadow-only casters (0x80, 0x08) out (mask 0x17) and the models seen inside are kept as the area's preload set: [Inside a building](#inside-a-building) |
| `RX_VK_RT_BLOCKER_NEAR=<metres>` (50; 0: off), `blockernear=` in the control file | with `RX_VK_RT_ALPHA=1`: the kBlocker class counts for a sun ray only when its receiver is further from the camera than this: [Blockers](#blockers) |
| `RX_VK_RT_ALPHA_EXACT=0\|1`, `RX_VK_RT_ALPHA_CTL=<file>`, `RX_VK_RT_ALPHA_LOD`, `RX_VK_RT_ALPHA_LOD_NEAR`, `RX_VK_RT_ALPHA_LOD_MAX` | with `RX_VK_RT_ALPHA=1`, a candidate in a covered cell is looked at in the game's texture (on by default), the live words and the texture's level: [The exact test](#the-exact-test-rx_vk_rt_alpha_exact) |
| `RX_VK_RT_HIT=1` (unset with bit 64 on: 1; `0` forbids) | the scene's instances get a record that says where a hit's texture coordinate and colour texture are, and the game's textures a bindless table; the views `RX_VK_RT_DEBUG=hitc` (primary rays shaded with each hit's colour texture, level 0, no light) and `hitu` (the coordinate as red and green) show them; `hitc` draws a lit program's whole base colour where the [recipe](#the-recipe-at-a-hit) is understood, and `hita` shows which instances have one; the height-field ground and the mesh-shader cards have records of their own ([the ground and the mesh cards](#textured-hits)). Nothing else changes. Off by default: [Textured hits](#textured-hits) |
| `RX_VK_RT_OMM=0`, `RX_VK_RT_FETCH=0`, `RX_VK_RT_CUT=0`, `RX_VK_RT_HOLES=0` | no micromaps, no position fetch, alpha-tested models whole, the ground whole |
| `RX_VK_RT_CUTOUT`, `RX_VK_RT_SUN_CUTOUT=1` | the scene's rule for what is a cutout (1 default; 0 alpha to coverage only, 2 any discard); the sun's rays meet the alpha-tested cards by their coverage (off by default) |

The other `RX_VK_RT_*` switches (memory budgets, history and filter lengths, march steps, biases, logs and probes) are
for testing only: see the code near their `getenv`, and the head of each part's `.cpp` file.

## Cut-outs without micromaps

With `RX_VK_RT_ALPHA=1`, on a device without `VK_EXT_opacity_micromap`, the alpha-tested models' (the cut family of `rt_scene_cut.comp`) opacity is baked
by that same shader into a buffer of ours (`vk_rt_hit.cpp`; 4^level bits a triangle, set: opaque) instead of a micromap. Their instances are
`FORCE_NO_OPAQUE`, the rays of the `ALPHA` shader builds (`shaders/rt_alpha_build.sh`, `rt_alpha.glsl`) have no Opaque flag, and each candidate hit is
confirmed where the micro-triangle its barycentrics fall in is opaque (`rt_hit::micro_of`, the inverse of the micromap's order, proven in
`tests/test_rt_hit.py`), passed over where it is not; past 64 candidates the rest are confirmed (a sun ray through a canopy of cards meets dozens: at 24
the canopy went dark where the cards lay thick). The instance's number in the top level keys a 16-byte
table. The reflection lookup gets two more bindings (6, 7) in its set, and the lamp shadows' function two (2, 3) in its own.

What has bits, and at what level:

| Instances | Bits | Level |
|---|---|---|
| static cut-outs (`kCutout`: the cut family of attribute 8) | per (geometry, coordinates, texture, threshold) | 5 for a draw of up to 4096 triangles while the arena is under 5/8 full, else 4 (`RX_VK_RT_ALPHA_LEVEL` set: that for all) |
| the camera's mesh cards (`kFoliage`) and the cascades' (`kCascade`), captured or kept from a frame before | per draw, kept as long as the draw is seen; at each capture the GPU hashes the cards' texture coordinates and layer (`rt_hit_uvhash.comp`) and bakes again only when they, the triangle count, the texture, the threshold or the level changed (and every 600 frames), so a still scene bakes next to nothing; a draw baked again on most captures (the records' order or the culled set changes) is "churning" and is baked at level 4 | `RX_VK_RT_ALPHA_MESH_LEVEL` (5; 4^5 = 1024 micro-triangles a triangle, the micromaps' own is 3 = 64), a coarser one when the arena has no room |
| skinned cut-outs (hair, straps) | per draw, as the static ones: their triangles and coordinates are the model's, whatever the pose, and the bottom level is built from the draw's own index buffer | as the static ones; `RX_VK_RT_ALPHA_SKINNED=0`: whole |

Not covered, whole triangles as before: terrain holes; cut-out families whose attribute 8 `cut_note` does not read (and skinned programs whose coordinates
are not attribute 8 in the family's layout); mesh draws of the static shadow map (they are the solid world's: the trunks and rocks, and their cards, where
any, are cut by micromaps alone); a cascade's instanced draws and those of a position format the scene does not take (left out of the top level
altogether: no shadow from them). The alpha texture is the first 2D (array) texture of the fragment stage by constant buffer offset, as `#727`'s rule has
it; where the recipe (`RX_VK_RT_HIT=1`) says the discard compares another texture, or a channel other than `a`, the bits are of the wrong one (not seen in
the Market's census: the cut-outs' alpha texture is their colour texture).

`RX_VK_RT_ALPHA_CENSUS=1` (off): every 600 frames, `vk: rt alpha census:` says, for each class of instance (opaque, cutout, skinned, cascade, foliage,
late, blocker, caster; a frame's mean), how many were placed and how many of them had bits, and for the rest why: `not in the cut family`, `skinned`,
`no texture yet`, `waiting` (the frame's budget of bakes), `arena full`, `not baked`, `solid mesh` (a mesh draw that is not cards), `static map's`. A second line
says the triangles and micro-triangles baked in those frames (cut-outs, mesh cards) and the arena's fill. The scene's own line's "cut by a micromap" counts
the mesh draws captured (not kept) this frame that have cards, not the instances with bits.

### The exact test (`RX_VK_RT_ALPHA_EXACT`)

The baked bits are one sample of the texture at each micro-triangle's centre, 3 to 9 cm of a card at level 5, and a pine's fronds (cards of 1 to 3 m with needles a few
millimetres wide) come out nearly solid; stacked, the traced shadow went black where the game's own shadow map, which tests the alpha at the texture's own detail, lets light
between the needles. With the exact test the bits stay the quick "may be covered" test (a clear cell is passed over with no fetch) and a candidate in a covered cell is
looked at the way an any-hit shader would: the triangle's three texture coordinates are read from the game's own vertex and index memory by device address (the record below),
interpolated with the candidate's barycentrics, put through the coordinate's matrix, and the alpha of the game's texture, through the bindless table of
`vk_rt_bindless.cpp` (set 1 of the pass), is tested against the threshold the bake used (`>= threshold` is opaque). The rule is the bake's (`rt_scene_cut.comp`: attribute 8
through the 2 x 3 matrix, the alpha of the first colour texture; `rt_scene_omm.comp`: the card soup's coordinates and layer, the open unit square, the card array's alpha), so
that a cell the bake calls clear is never opaque (`tests/test_rt_alphax.py` proves it at every cell's centre of levels 3 to 5 on invented memory). It is in `rt_alpha.glsl`
(`rt_alpha_texel`, under `EXACT`), in `vk_rt_alphax.cpp` (the records) and `rt_alpha_exact_math.h` (the arithmetic and a C++ copy of the rule for the test); it needs neither
`RX_VK_RT_HIT=1` nor its records (it makes the card soups and the table's slots it needs itself; the debug pictures stay behind their switch).

| Switch | What |
|---|---|
| `RX_VK_RT_ALPHA_EXACT=0\|1` | with `RX_VK_RT_ALPHA=1`: on by default (the tree's shadow is the point, and it cannot be had without it; the build without it is unchanged). `0` builds the passes as before, with no table and no cost |
| `RX_VK_RT_ALPHA_CTL=<file>` | the live words, read once a frame (read again when the file's text changed): `holes=0`, `holes=1`, `exact=0`, `exact=1` (or `off`, `on`), `lod=<bias>`, `lodnear=<metres>`, `lodmax=<level>`. With the file set the EXACT builds are used even from `RX_VK_RT_ALPHA_EXACT=0`, so that it can be switched on in a run; the builds' cost with the words off is the two descriptor sets and the extra code, not the fetches |
| `RX_VK_RT_TERRAIN_HOLES=0\|1` (1), `RX_VK_RT_TERRAIN_HOLES_LEVEL` (4), `holes=0\|1` in the control file | with `RX_VK_RT_ALPHA=1`: the height-field ground is open where the game's map says hole ([the ground's holes](#the-grounds-holes-rx_vk_rt_terrain_holes)); `holes=0` places the patches whole again, live |
| `RX_VK_RT_ALPHA_LOD` (0), `RX_VK_RT_ALPHA_LOD_NEAR` (24 m), `RX_VK_RT_ALPHA_LOD_MAX` (6) | the texture's level: `log2(1 + (the receiver's distance from the camera + the distance along the ray) / lodnear) + bias`, from 0 to the largest. Level 0 near the camera (the bake's own), one more level each time the distance doubles past `lodnear` |

Which rays have it: the mask part's AO and sun-shadow rays (`rt_ao_trace.comp`, all four of its queries: AO, the sun's solid, foliage and cut-out passes), and the global illumination's
rays (`rt_gi_trace.comp`, with and without position fetch, its hit and its sun ray). Not: the reflections' lookup (`rt_refl_lookup.frag`) and the lamp shadows' function
(`rt_lamp_visibility.frag`) run linked into the game's own lit programs, whose pipeline layouts the game owns: a bindless set cannot be added to them without a set past the
ones they already take (the game's, the global illumination's, the reflections', the lamps'), so they keep the bits alone; the Lamps view (`rt_show_lamps.comp`) and the scene's debug
picture (`rt_scene_debug.comp`) keep them too (the former is under change elsewhere and takes no extra binding from this one). The records: static and skinned cut-outs (the coordinates and indices
are the model's, whatever the pose), and mesh-shader cards through the card soup (`rt_hit_cardsuv.comp`); a card whose texture the table refused (slot 65535) keeps the bits alone,
and so does every instance with no record or whose texture, coordinates or streams cannot be read, and the outline-only cards (no texture). The candidates' cap (64) is as before and
counts the exact looks too. Every candidate in a covered cell is looked at: the bake tells only clear from covered (one bit, the centre's), so there is no third state "fully covered" to
skip the fetch by.

**Copies in the sun's cascades and the static shadow map.** The game draws its trees and plants into the sun's shadow maps with depth-only programs; #727 keeps those
draws as casters (kCaster, kCascade, kBlocker: its sun gate depends on the classes and masks, which stay as they are). A pine's fronds there are mesh-shader draws of the static map
(`capture_static_mesh`, kept in a pool, one capture when the area loads): they are other geometry than the lit copies (the map's own records), so they cannot be matched to a lit draw;
what tells them is their own program, as for the frame's cards (a card array texture its fragment stage discards by, or the large leaves' outline). Where the program says one,
`static_cards_alpha` bakes their bits and keeps their coordinates (the soup) from that capture's records, as `capture_mesh` does for the frame's cards, for their first 16384 triangles
(the draw's count is read back four frames later; a triangle past them stays whole), and the instance gets the bits and the exact record; its mask and class do not change. Ordinary
(vertex-buffer) draws of the cascades whose program discards by a 2D colour texture were cut-outs (kCutout) already. `vk: rt alpha:` says every 600 frames how many caster and cascade-only
instances a frame are copies of cut-outs, how many of them have the alpha and how many stay whole, how many have no texture to cut by (the solid world), and how many draw notes discard by
something not read (no 2D colour texture): those stay whole.

### The ground's holes (`RX_VK_RT_TERRAIN_HOLES`)

The game discards the height-field ground where its map says hole (`max(red, green)` of the patch's map, the nearest texel, over 0.50186: the bytes 128 and over; read from the SPIR-V of the lit ground
programs and of the holes' stages `9be36373b6c47567`, `58ad8db34a72f9ec` and `52338f7121fadc93`, the same words in all). A village's own ground (ordinary meshes) lies *below* the height field there and the
game cuts the field open over it. In the top level a patch was the whole grid, so it lay over the village as a solid sheet: seen from below, a back face, 8 m from a point in the village, for the sun, and the
village was in its shadow (Kakariko by night: the sun picture's mean 35, 62 without the patches). With `RX_VK_RT_ALPHA=1` (a device with no micromaps; #727's own path makes micromaps from the same note where
there are) a patch is now open where the map is: `RX_VK_RT_TERRAIN_HOLES=0|1` (default 1; `holes=0|1` in the `RX_VK_RT_ALPHA_CTL` file, live) turns it off.

*The note.* `holes_note` (the pre-pass's and the cascades' stage of the patch: the one with a discard and the map alone) gives the map's handle and the matrix from the world's (x, z) to its coordinate
(`u = (x c9[20] + c9[22]) c9[32] + c9[34]`, `v = (z c9[20] + c9[23]) c9[32] + c9[35]`). It returned at once without micromaps; it is read now for the bits. Every copy of a patch is a note of its own: the
camera's (opaque), the cascades' and the static shadow map's (blocker, caster), each with its own key.

*The bits* (`vk_rt_holes.cpp`, `shaders/rt_terrain_holes.comp`). The patch's vertices are our own world positions (`rt_scene_terrain.comp`), so a triangle's map coordinates are the matrix applied to
the interpolated corners: affine, exact. When a patch is built (its vertices are written again whenever the camera's distance moved its level-of-detail morph) a range of the cut-outs' bits arena is
asked for its triangles (`hit::region_for`; level 4 by default, `RX_VK_RT_TERRAIN_HOLES_LEVEL` 3 to 5) and, right after the vertices are written (`holes::bake`, behind the scene's terrain
dispatch), each micro-triangle's bit is set (solid) where the map is not a hole at **any of four places in it**, its centre and its three corners: the bits err towards solid by at most one
micro-triangle. A patch not built this frame keeps its bits. An instance of a patch with bits is placed like a cut-out (`FORCE_NO_OPAQUE`, a record in the table), so every ray that tests bits is
offered its triangles and passes over the open cells: the reflections' lookup, the lamp shadows, the Lamps view, the lantern lights' pass, the AO, the sun, the GI.

*The exact test* (the EXACT builds: the sun's, the AO's and the GI's rays). The patch's exact record is a kind of its own beside the cut-outs' and the cards' (kind 4 of `rt_alpha_exact_math.h`): the
map's slot in the bindless table, the threshold, the matrix. A candidate in a covered cell is placed in the world (the ray's origin plus its direction times the candidate's distance, a new
argument of the EXACT builds' candidate loop alone: the other builds are what they were) and the map's texel at that place, the nearest, says solid or hole: no cell-size error at a hole's edge.

*Status.* `vk: rt terrain holes:` says at the start the level and every 2400 patches noted (about every 600 frames) how many patches had no hole map in their note, how many were baked and kept, and
those left solid by reason (the map texture is not there, no room in the arena, the pipeline, an empty list, the switch off); `vk: rt alpha exact:`'s line counts the terrain patches with an exact record.
Blockers: a patch copy that is a kBlocker is left out of the sun ray's mask for a receiver within R of the camera (see below), as every blocker is.

*Back faces.* A sun ray that starts under the height field where the map is *not* a hole (a cave, a tunnel's roof) meets the patch's back face and is blocked: the game's shadow map has the ground in
it there, and what is under solid ground is dark. So back-face hits count; only the holes open them.

*Cost and limits.* Every patch is no longer opaque (a candidate loop on each ground hit; the bake is one dispatch a patch built, 4 samples a micro-triangle: a patch of 938 triangles at level 4 is a
million fetches). Holes of the map smaller than a micro-triangle that the four places miss stay solid in the bits-only rays (the exact rays look at the texel).

### Cut-outs that fade out

What the game's fragment stages discard by, read from their SPIR-V in the program cache (a scan of 46,413 fragment stages, 19,809 of them with a discard; the groups below are those of at most three texture samples,
the depth-only programs of the pre-pass and the cascades, which the scene takes a draw's geometry from):

- **The plain cut-out family**: `alpha < c5[108]` and nothing else (the `.a` of the first 2D texture at the program's uv, c5 word 108 = byte 0x1b0 of the material block): 209 programs of one sample with attribute 5 as the uv
  (`060f95b97897c523`, `d4c156cb4503b850`, `5c1aa67aea93a84f`, `2bea42ca25b78cb7`, `c0484693b99c5337`, ...), 23 with a layer (`8a8304edb7bdf4bf`, `22063ecfa481a731`, `50f7cddcf3bb96bd`). These are what `cut_note` bakes.
- **The mesh cards' dissolve**: `3e56f2fd4b0c4e1a`, `f93c1d64658c850b` (the camera's pre-pass of the cards), `2918fc795610b2d4`, `ccf4f709e0deeac1`, `6b7f79e2ff3a2746` and 19 more: the same alpha test, but when the mesh stage's word
  `in_attr0.x` is above 0 the alpha is lowered by `0.5 * (noise - in_attr0.x) - 0.5`, the noise the red of a 32x32 texture at 3 times the card's uv: a stipple fade tiled on the card.
- **Dither fades of models with no alpha test** (57 programs of one or two samples, 39 of two or three: `7a1b38a9be53e3b2`, `e5bd34e02a6f1d32`, `07f00dd56883db78`, `4885086b8b77b913`, ...): three discards, each by a word of the
  material block. c5[213] under 1: a 4 x 4 Bayer matrix by the pixel's place (`FragCoord`), the pixel kept where `bayer / 16 - 0.09375 <= c5[213]` (at 0 two pixels of sixteen stay, from 0.84 all). c5[209] other than 0: the pixels
  inside an arch of the screen (a window around the screen's middle: what the camera must see through). c5[232] above 0: a noise texture (c2+0x78) at 4 times the pixel's world place relative to the camera, discarded where
  `noise + c5[232] >= 1`. The scene takes such a draw for a cut-out when its program has a discard and a 2D texture, and then bakes that texture's alpha, which is the dissolve's noise.
- **An alpha test with a term of distance or noise** (66 programs: `5ba7cf23d6857836`, `a32b9ff2220e8cf6`, `1a65437ae5818afa`, `88dc2d3ec8ed7639`, `3bde059fb051af1f`, `e4cda89d60750275`, ...): c5[108] together with the
  world place of the fragment (`in_attr2`), the camera's place (c4[16..18]) and words of blocks 3, 5 and 6; one of them a hash noise by the place. The bake knows none of those terms.

The scene's cut family reads only c5[108] and the first 2D texture. So the one channel it can follow is the word: the game fades a model by raising it. It took the word only inside (0, 1] and any other as 0.5: a model whose
word the game has raised past the largest alpha (1), to draw nothing, stood as the texture's silhouette at 0.5. With `RX_VK_RT_ALPHA_FADE=1` (the default; `fade=0|1` live in `RX_VK_RT_ALPHA_CTL`) the word is read as the
game's `alpha >= word` reads it: over 1 nothing passes, the instance is not baked and is taken by no ray (its mask is 0, as the glass's is); at or under 0 (or not a number) everything passes, the model is whole; in (0, 1] the bits and
the exact test are made with the word taken to 1/64, so that a fade through the range makes at most 33 sets of bits, each shared by every instance of the geometry, not one for every value the game's clock gives. `fade=0` is the old rule.
A draw whose word is exactly 1 is still drawn. The dither and dissolve words above are not read: a draw faded by them is whole.

`vk: rt alpha fade:` says every 600 frames how many notes had the word in each range (at or under 0, in (0, 0.5), 0.5, in (0.5, 1], over 1, not a number) and the lowest and highest. The sun probes' line (`RX_VK_RT_SCENE_WHO`
with `RX_VK_RT_SCENE_BIG`) says, for a cut-out, `cut by texture #<id>, alpha reference word <w> (bits made with <u>)`, `kept (not drawn this frame)` and `the camera drew it <n> frames ago`: with them one look at the block names the
program, the class, the triangles, the texture and the word, and says whether the camera is drawing the model or the scene is keeping it.

The reader of the program (`rt_fade_spirv.h`, `vk_rt_fadeout.cpp`; off by default). A program's fragment stage is read once, from the program cache file or as it is translated (`vk_progcache.cpp` tells `scene_program_translated`),
into a small interpreter: the discard's conditions and everything they depend on (the branches that lead to a discard, their conditions, back through arithmetic, comparisons, selects, phis, the integer hashes and a short list of GLSL
functions) are kept, the rest of the program is not run. It says which words of which constant blocks the discard reads (`c5[213] c3[8] ...`), whether it reads the pixel's place (`FragCoord`, a Bayer step), the fragment's place
relative to the camera (`in_attr2`; the camera's own is `c4[16..18]`), or a noise texture; the alpha texture is taken as 1, a noise texture as a random number in [0, 1). A program with a loop, an instruction not in the list, a vertex
attribute in the discard (per vertex: no value for the whole model) or nothing but the alpha test is "not decoded" and stays as it was. In the 3,242 fragment stages of the program cache that read c5[108], of the 69 with at most three
samples and a term beyond the alpha test 34 decode (the others read a vertex attribute); of the 120 dither programs with no alpha test (c5[213] or c5[232]) 71 decode, 49 of the others read the mesh cards' `in_attr12`.

When a camera-pass cut-out draw is taken the share is evaluated: the program is run on 4 x 4 pixels, two noise draws each, at the model's nearest and farthest point to the camera (the box of its geometry under its matrix; the words
are the draw's own) and the share, 0 (all drawn) to 1 (nothing drawn), is the smaller of the two: a model is left out only when even its better end is mostly discarded. The rule (`rt_fade_rule.h`): an instance is taken by no ray (mask 0, as
glass is) from a share of 0.85, and comes back below 0.6; between the two it stays as it was, so a tree whose share crosses the fade as the camera moves does not flicker, and there is no partial transparency in a ray (a model
that is 40 % discarded is whole). `fadeout=1` applies it; with 0 and no scene probe (`RX_VK_RT_SCENE_BIG`, `_WHO` or `_CTL`) a cut-out draw costs one flag read, and with a probe the share is evaluated and told but applies nothing.
The instance's line (`scene who`) then ends `, fade share 0.93 (nearest 0.93, farthest 1.00): left out of every ray, from: c3[8] c3[9] ... c5[44] in_attr2`: the share, its two ends, whether the rule leaves it out, and the words the
program's discard reads. `vk: rt fade-out:` says every 600 frames (while anything was evaluated) how many programs with a fade term were drawn, the instances by share (all drawn, between, nothing drawn), how many were
left out of every ray, how many draws were of programs not read, plain alpha tests or with no box, and the top programs by draws with their mean share. The cascades' and the static shadow map's copies of the same model keep the game's own
shadow (their program has no fade term), so a faded model still casts what the game's shadow map shows.

## Inside a building

A temple window of the game is a painted, lattice-textured surface nobody sees through; the light in the hall is an effect the game draws. In the mode the owner's decision is that a pane is an emitter of the emissive list (the lamp
agent's part: it radiates what arrives on its outer face, tinted by its texture) and the hall is lit by the panes alone. What `vk_rt_temple.cpp` and `rt_temple_policy.h` do is keep the rest of the scene from getting in the way, in
two parts, each with a word whose other value is today's behaviour (`RX_VK_RT_PT_CTL` every 30 presents, the environment at the start).

- **`shell=0|1`** (`RX_VK_RT_SHELL`, **0**: the rules act only when asked for; the estimate and `vk: rt temple:` run whenever the mode does, to be read without them). The scene estimates, a frame at a time, whether the camera is inside a building: one of its own solid models (drawn now or remembered, 900 triangles or more, not skinned or terrain) has a box of
  12 m diagonal and 4 m height or more with the eye inside it, 1 m from its sides and 3 m under its top (`eye_inside`); 20 frames in a row to go in, 120 to come out (a doorway, a look at the sky). While inside, the mode's rays
  (`fr.probe[3]`, `vk_rt_path.cpp`; the owner's `suncards` is respected: only the default 0x9f is changed) get **0x17**: the shadow-only casters (0x80, the game's shadow-map stand-ins and shells; 0x08, the cascades' draws) are
  left out, so that a shell the shadow map has standing in an opening does not close it. With the word on, it turns the kept class on (`keptclass`, rt_kept_policy.h): a remembered model and a static shadow map caster of geometry the camera has
  drawn carry the camera's own class (0x01 or 0x02), so that no real model is lost with the shell. **The lamp agent's pane rays** start at a pane's outer face and must use `temple::light_ray_mask()` (0x17 with the word, else
  0x9f) and a start 0.03 m outward of the face (the pane and its inner layer are camera class and would be met by a ray from the plane itself); the hall's own rays pay no attention to the panes' shells either.
  Where the camera has not drawn a real wall yet nothing stands there for these rays: the light leaks through the gap until the wall has been seen (the preload below).
- **`roofkeep=0|1`** (`RX_VK_RT_ROOFKEEP`, **0**: the preload set is not aged and the video memory may already be near its bound). While inside, every 120 frames the remembered models (drawn for 8 frames) are marked as the area's preload set (`keepall`, "The preload set"): not aged, not sent away by the distance, and
  kept past a camera jump of 30 m. The roof, once the camera has looked at it, is not forgotten when it looks away. A lid made at the top of the building's box was not built: a walled yard has no roof.

**To prove the shell before turning it on** (the words live in the files named by `RX_VK_RT_PT_CTL` and `RX_VK_RT_LAMPS_CTL`): stand in the hall with the mode on and write `probepixel=x,y` (a floor pixel) in the path mode's file: `probe pixel's sun ray` lists up to six instances the sun meets in order (distance, mask, program, triangles, what placed it: shadow-only or drawn by the camera), once with the rays' mask (0x9f, or 0x17 with `shell=1` while the estimate says inside) and once without 0x80; `shell=0` / `shell=1` in the same file changes the first list. The same word with a pixel on a pane seen from outside gives the ray from the pane's outer face along the sun. `glasspick=x,y` in the lamps' file names the pane's program.

`vk: rt temple:` says every 600 frames how many frames the camera was inside, in how many of them a roof (a model of the camera's whose box lies 2 m over the eye and covers it, 6 m across) was among the models it has, how many
model boxes were read, how many changes of inside and outside, how many preload marks, and the mask the rays get.

### Blockers

The game's low-detail shadow models (a canopy's leaf cards as solid polygons) are drawn by its static shadow map, which its lit programs use only far from the camera; near it the cascades
shadow, with the real leaves. #727 keeps them as casters in the top level (class kBlocker, 0x40, a model only the cascades draw: "a caster the camera has not seen yet") and a sun ray hits them at every
distance, which fills a tree's shadow solid (measured at a pine: with the class masked out the shadow is the game's, about 81 against about 84; with it, about 60). They cannot be told from real geometry the
camera has not shown yet: not by the pass that drew them (the cascades draw them too, at times), not by their size, not by their vertex layout (the shadow models are ordinary meshes with normals and
coordinates), and not matched to the lit leaves by geometry or by place (the static map batches at the level's own matrix). So the whole class is left out by distance, in the ray's instance mask:
with `RX_VK_RT_ALPHA=1` the mask part's sun rays from a receiver within R of the camera (`distance(receiver, eye) <= R`, R in word x of the pass's `extra3`; `rt_ao_trace.comp`'s `sun_drop`) trace with
the sun mask without kBlocker (0x40: 223 becomes 159); far receivers trace with the whole mask. Blockers stay plain opaque instances: no candidate loop, no flag in a record, nothing per triangle (an
earlier version flagged them `FORCE_NO_OPAQUE` and passed their candidates one by one: it cost 0.4 ms in the Market at night, and with thousands of blocker triangles on a ray the 64-candidate cap would
have taken the rest as solid). `RX_VK_RT_BLOCKER_NEAR` (metres, default 50) is R; 0 turns the rule off (the blockers count everywhere, as #727 has them); `blockernear=<metres>` in the
`RX_VK_RT_ALPHA_CTL` file flips it live. R should be about where the game's cascades end; 50 is a guess to be tuned.

The falling leaves (#727's `e.leaf`: kBlocker, captured by transform feedback, for the sun's rays alone) keep casting at every distance: their instances are `kBlocker | kCascade` (0x48), and the near
mask keeps kCascade. No other ray's mask has either bit (the AO's own 0x07, global illumination's and the reflections' and the lamps' 0x97; GI's sun-shade ray 0xdf has both, as before), so a leaf is
met by the same rays as before; the sun's card query (mask 0x1a, kCascade in it) now meets the leaves too, from its own start distance, for every receiver. The price of the rule: a real object the camera has
never drawn (behind the player since the area loaded) casts no shadow onto receivers within R of the camera until the camera has seen it once and #727 makes it a kCaster. The nearest sun cascade's own
draws could be told apart (real geometry close to the camera) if the scene knew which split a draw belongs to; it keeps no such number for a note (only the mesh draws' camera blocks, by order), so that
would need each cascade's projection volume recorded when its first draw comes; not built. Only the mask part's sun rays hold the rule: global illumination's sun-shade ray toward a hit (`0xdf`, with
position fetch) also holds kBlocker and still counts the blockers everywhere (a hit near the camera would deserve the same rule; not now). On a device with opacity micromaps nothing changes: the rule
is tied to the ALPHA builds of the sun pass only because the committed micromap builds are #727's own; it needs no candidate loop, so offering it there is the same `sun_drop` lines under
`RAY_QUERY` in `rt_ao_trace.comp` (the two committed builds regenerated with `rt_ao_build.sh`) and R written into `extra3.x` without the `scene_alpha()` condition in `vk_rt_mask.cpp`.
`vk: rt alpha: blockers a frame` says, a frame's mean, how many blockers there are and R.

A limit worth knowing: a clear bit is a sample at the cell's centre, so a needle that passes between centres is lost whatever the exact test does, and a covered cell is then
tested at the ray's own point, which can only take cover away. Where the texture is finer than the cells the result lies under the game's coverage by about the share of covered cells
that are mixed.

`vk: rt alpha exact:` says at the start whether it is on and the level's numbers, at every control-file change the switches, and every 600 frames how many instances (a frame's mean) had an
exact record (static, skinned, mesh cards) and how many kept the bits alone, by reason (`no texture slot`, `no usable coordinates`, `streams not readable`, `no kept card coordinates`,
`outline-only cards`).

## Textured hits

Stage 2 of making the rays' hits textured (`RX_VK_RT_HIT=1`, off by default; with it off nothing is made, bound or recorded). Two things are made, and one
debug picture reads them; the AO, sun, global illumination and reflection passes are as they were.

**The record** (`rt_hitrec_math.h`, `vk_rt_hitrec.cpp`): one record (208 bytes since the recipe, below) for each instance of the top level, in a buffer indexed by the instance's number
(`rayQueryGetIntersectionInstanceIdEXT`, as `rt::hit`'s table is; `instanceCustomIndex` is untouched). For a static or skinned draw it names, by device
address, the game's own index buffer (the bottom level was built from it, so the primitive number is the triangle's number in it) and the stream of vertex
attribute 8, the texture coordinate of every static and skinned program the [census](#census) found (RG16, RG16F, RG16SN, RG32F, RG8), with its stride,
the number of triangles and vertices a shader may read, the draw's base vertex, the coordinate's 2 x 3 matrix (the one `cut_note` finds for the cut family
with `RX_VK_RT_ALPHA=1`, else the identity) and the colour texture's slot: the texture the scene's colour rule already picked for the geometry (the
first sRGB-view 2D texture of the lit program, `material_note`). The height-field ground and the mesh-shader cards have records of their own kinds, below.
Every address is of a range `gpu_buffer_bind` found in one buffer, whose address is a multiple of 4; the shader reads 32-bit words of it only, and the
counts in the record are chosen so that no word it reads ends after the range (`rt_hitrec_math.h`'s header; proven in `tests/test_rt_hitrec.py`).

**The bindless table** (`vk_rt_bindless.cpp`): a descriptor set of its own (set 1 of the pass that reads it): binding 0 an array of sampled 2D_ARRAY views (a
plain 2D texture is one layer of an array), binding 1 the sampler (linear, repeating). Partially bound and updatable after bind, so a slot is written with
no wait. The scene asks every frame for the textures its instances use; a texture is borrowed, never caused: the slot is given only for a texture that is
resident (uploaded, not rendered by the GPU, not sparse, not a cube), and asking never uploads one. A slot is keyed by the texture and the view it resolved
to, so a view made again gets another slot; a slot nothing used for more than 8 frames is let go and written as a 1x1 white dummy, and is never written while
a frame that could read it is in flight. A device without the descriptor indexing features (or with fewer than 256 descriptors) is refused with one log line,
and the view then draws nothing (the game's own picture stays).

**The views.** `RX_VK_RT_DEBUG=hitc` shades each primary ray's hit with its colour texture at the hit's coordinate, mip level 0, no lighting (the game's
exposure and tone map run over it, as over the other scene views); `hitu` shows the coordinate as red (u) and green (v), each repeating. A hit with no texture
is a flat marker colour: orange terrain (a ground program of another family than the one read, or a patch whose lit draw was not seen), cyan a mesh-shader draw that has no card coordinates (a solid draw, one of the static shadow map's pool, one not captured yet), magenta no coordinate in a format read, yellow no colour texture known for the geometry, red
the colour texture cannot be borrowed now, violet a stream or the indices not readable, white a coordinate out of range, grey no record; a ray that misses
where the game drew is dark blue, in the sky black. `hitu` shows the coordinate wherever it is known, even where the texture is not. A line every 120 frames
tells the shares: hits with a texture, without (by reason), misses. With `RX_VK_RT_ALPHA=1` the view's rays test the cut-outs' bits as the other views do.

**The ground and the mesh cards** (`vk_rt_hitrec.cpp`, `vk_rt_hitmesh.cpp`). Neither has a vertex buffer of the game's with the coordinate in it, and neither has a recipe a hit can
run, so each has a record of its own kind (`rt_hitrec_math.h`: kind 4 and kind 3), made with the same 208 bytes.

*The height-field ground.* The patches' vertices are our own (`rt_scene_terrain.comp`: a grid, the height texture, the level-of-detail morph), so a vertex has no coordinate to read, and the
ground's lit programs (`c47fca91e9571382`, `de97d1daff5eb7a7`, read from their SPIR-V) take the albedo array's layer from the patch's *map* texture per pixel (the red of the map's texel is a
material id, the id's layer and planar scale are floats of uniform block 8): a layer made per pixel, which the recipe refuses (`a layer made per pixel`), and a triplanar mapping of the world position,
which is what the coordinate is. A hit knows its world position (the ray's origin and distance), which is all the ground's colour needs. The record of a patch (kind 4, `ground_of` in
`vk_rt_hitrec.cpp`, from the lit draw of the patch's geometry, found by its program's shape: array textures at constant block 2's `0x20` (the ground's albedo array) and `0x40` (the map), blocks 8
and 9 used) holds: the map's matrix (the world's x and z to the map, block 9's floats 20, 22, 23, 32, 34, 35 as `holes_note` has them), the two textures' bindless slots, and the entry of the table of
residuals that holds the patch's table of materials (`ground_pack`: the layer and the planar scale of each of the 124 ids, in the 300 words of an entry: the residuals' table is
shared, its entry is kept while the patch is seen and read again every 60 frames). The hit shader (`hit_ground`) reads the map's texel at the hit's (x, z) (the nearest, level 0), takes the id's layer
and scale from the table, and samples the albedo array at (x, z) times the scale in that layer: the ground's own texture at its own coordinate. A hole (an id of 124 and over) is white
(coordinate out of range). **Not in it**: the game's triplanar choice of axes by the macro normal (the hit's is always the vertical one, so steep ground is stretched), the far tint (the albedo is laid over
a ramp by view angle beyond 10 m and a macro texture's mask), the macro texture's darkening, and the map's gather (the id of the nearest texel, not the game's four-texel pick).

*The mesh cards.* A card's texture coordinates and layer are words of the mesh stage's records, as the opacity bits read them. Right after `capture_mesh` turned the records into triangles
(`rt_scene_mesh.comp`) `rt_hit_cardsuv.comp` copies each triangle's three coordinates, its layer and whether its records were valid into the draw's *card soup* (`vk_rt_hitmesh.cpp`: eight
words a triangle, one buffer a draw, made again when the draw's triangle count outgrows it, let go after 600 idle frames); triangle t of the soup is primitive t of the draw's bottom level, as
t is of the bits. The instance's record (kind 3) names the soup, its triangles and the card array's slot (the program's first array texture of the fragment stage, the one the bits are cut by),
and the hit shader (`hit_card`) interpolates the coordinate, clamps it to the unit square (a card is a triangle larger than its texture) and samples the array at the card's layer. Draws that
are not cards (trunks and rocks: no coordinate word), the static shadow map's pooled draws and the transform-feedback captures keep the cyan marker. The soup is as old as the capture
(every 4th frame by default, as the bottom level is); **not in it**: the vertex colour, wind tint and fade the game's foliage programs multiply the texture by.

**The base colour beyond the texture.** The coordinate is the stream's attribute 8 through a matrix: for a static draw the matrix is the lit draw's vertex stage's
uniform words 0 to 5 (u' = m0 u + m2 v + m4, v' = m1 u + m3 v + m5) when they are a usable matrix, as for the cut-outs; a character's coordinate is not
transformed (its programs pass it on; the same words hold a tile scale for another texture there). Kokiri Forest's curtain and rug have the game's weave
scale with it. `hitc0` is `hitc` without the matrix. A record also names the lit draw's program (`hitp` colours by it; `RX_VK_RT_HIT_PROBES=x,y;x,y` (up
to eight points of the picture, 0 to 1) logs the program, the record's flags and the vertex colour under those pixels), and, where the lit draw's fragment stage
loads the x, y and z of attribute 12 and the draw has an RGBA8 stream there, the vertex colour: `hitv` shows it and `hitb` multiplies the texture by it. That
product is the base colour of some programs (timber) and not of others (where attribute 12 is a blend weight or data), and which is which is not told by the
draw: the views are for finding out, no lighting pass uses it.

**The recipe at a hit** (`rt_recipe_fold.h`, `vk_rt_recipe.cpp`, `shaders/rt_recipe_eval.glsl`; the part of the record from `resid` on). The single colour texture
and the vertex colour are a guess at what a lit program multiplies; `rt_roles_spirv.h` reads the program's own base colour from its SPIR-V as an exact tree (the
census: 79 % of the lit fragment stages), and this turns that tree into something a hit evaluates.

*Per program, once.* When a lit draw of a program is first met, `roles_find` runs on its fragment and vertex modules (read from the program cache's file where
the stage says its code is, or from the copy made when the program was translated in this run: `vk_progcache.cpp`'s one hook line), within a budget of 3 ms a
frame (one program a frame at least; a draw whose program waits keeps today's picture and says so). The recipe is kept, or the analyser's reason: such a draw keeps
today's picture, the one texture at the matrix coordinate, and is counted by reason in the log.

*Per draw.* The constant words the recipe names are read from the draw's blocks (the fragment stage's, and the vertex stage's for the coordinates' matrices: a
median of 13 words), hashed with the program, and the cache asked. A miss folds the tree with the words: constants become literals, `x * 0`, `x * 1`, `x + 0`,
`x - x`, `fma(0, x, c)` and a select on a known condition (the arm the words switch off is not even looked at: the rim and wet gates) simplify, `a + t * (b - a)`
becomes a `lerp` and `min(max(x, 0), 1)` a `clamp`. What is left is a *residual*: at most 128 ops (the table in `rt_recipe_eval.glsl`: add, sub, mul, fma, min,
max, neg, abs, sqrt, rsqrt, exp2, log2, rcp, div, pow, floor, fract, ceil, trunc, roundEven, sin, cos, isnan, select, lerp, clamp, the comparisons (ordered, unordered
and the ordered not-equal: the program's `OpFOrd*` and `OpFUnord*`) and and / or / not, and the leaves: a literal, a sample of one of at most 6 textures by channel
(an array texture at a layer that is one of the draw's words), a component of one of at most 4 vertex attributes), kept in a table of residuals
(`recipe::kTableEntries` entries of 1200 bytes, shared by every instance whose draw made the same). The 128 ops and 6 textures are the census's numbers: of the
residuals the programs' draws make with every gate open (words of 1.0), 90 % need at most 43 ops and 99.7 % at most 128, and the programs of the Kakariko and Market runs
need at most 68 and 126 ops and 5 textures at most; a register is 8 bits, the loop runs `n` of the 128 (the registers are not cleared first) and the entry holds them. A tree that leaves more than 128 ops, 6 textures or 4 attributes, a gather, a sample of a volume or a cube, a layer that is made per pixel or per vertex, a
coordinate the instance's record makes, an op with no op of the table on a value that is not known (the integer ops, and the comparisons of words): the draw keeps
today's picture, with the reason.
A per-pixel leaf the words do not decide (a screen-space mask, a normal or view vector the vertex stage derives, the fragment position) is replaced, as a whole
subtree of such leaves, by the neutral value of the place it stands in (a factor: 1; the weight of a lerp, a term of a sum, a select's condition: 0; the operand
of a min: 1), and the record says *approximate*. No such guess is made unflagged; a colour with no material leaf left is not guessed at at all. The cache is
keyed by the program and the words (the layer's word among them); a table word read at an index the words made is read again and compared; nothing is folded again
while they are the same.

*Programs with no lighting loop* (signs, sky cards, glass, flames: 79 % of the stages the lit analysis refuses as "no lighting loop", in the census over the program
cache) have no base colour to find: their surface's colour is their output. `rt_roles_spirv.h` refuses them, then the emission analysis (`rt_emit_spirv.h`,
unchanged) reads the output as a tree, which `rt_recipe_unlit.h` puts where the base colour's tree is (its textures' coordinates classified the same way) so that
the fold and the hit shader take it as they take any other. The record's `rflags` has a bit for it (`kRUnlit`), and `hita` shows it blue (exact) or violet
(approximate): a fog factor of the depth or a screen-space buffer in that output is replaced by its neutral value like any per-pixel leaf, and what the draw is
blended with is not looked at.

*The record* names the residual's entry, its state (`rflags`: none, exact, approximate, fell back with a reason, refused with the analyser's reason; a bit when the
channel order of the three accumulators is the analyser's guess, in 6 % of the understood programs), up to four vertex attribute streams (address, stride, the
vertices that may be read, the format: a coordinate's or an RGBA8 colour; the same buffer as the coordinate's, as the vertex colour has to be), the bindless slots of up
to six textures (the last two in one word, 16 bits each), and the recipe's discard compare (texture, channel, comparison, the value folded; **not used by the rays yet**: the log counts how often it names
another texture or channel than the cut bake takes). The textures are sampled at their own coordinate: attribute through the matrix of the program's vertex stage.

*In the hit shader* (`rt_hit_debug.comp`) `hitc` interpolates the attributes the residual names, samples through the bindless table at level 0, and runs the ops in
a loop of the shared `rr_run` (the CPU's fold and tests run the same text); the old picture is drawn where the record has no residual. `hita` shows the state:
green exact (teal when the channel order is a guess), yellow approximate (amber when guessed), blue exact and violet approximate for a program with no lighting loop,
magenta fell back, red refused, dark grey no recipe. With the switch
on and no view, the records are made and nothing is drawn.

*What an approximate residual is made of.* The fold keeps, per replaced subtree, what it was made of (`PixelKind`: a varying the vertex stage derives, the fragment
position, a screen-space sample, a derivative, a texture's size, a storage read, a table at a per-pixel index), and the log tells it: for the first 120 folds one line
each (`vk: rt recipe: program ...: approximate by ..., 41 ops, 2 textures, ...; words f5:16=... v5:0=...`: with the words of the draw the recipe names, which a census
can read back with `recipe-census/real_words.py`), and every 600 frames the approximate records by kind. A screen-space mask has no value at a hit and a rim or a wet
term needs the view direction, which a ray that is not the camera's primary one does not have: these stay replaced by their neutral values and flagged.

*Proof, offline.* `gpu/vk/tests/rt_recipe_test.cpp` (in `tests/run_all.py`): the fold of invented trees (a texture alone, a tint, a vertex colour, `tex.rgb * tex.a`, a
gate off and on, a rim with a per-pixel weight, a lerp and a clamp, a table read, too many textures, too long, the unordered compares and the other float ops, a
residual of 127 ops, one of 128 and one of 130, array layers, an unlit program's colour with and without a fog, refusals) and a fuzz of random trees, run by the
shader's own evaluator, equals the whole tree evaluated with the same words and leaf values where the residual is exact (under two different per-pixel
assignments) and equals the neutral reference, with the flag, where it is approximate. The census over the program cache (a scratch tool, not in the tree) repeats
it for every understood program with all words 0, all words 1 and random words. The cost is logged every 600 frames (`vk: rt recipe: CPU in those frames`):
the words read a draw, the folds and their microseconds.

**Opaque draws with no guide stores.** The status lists, by program and number of draws since the last status, the opaque colour draws into the scene of programs the guide patch did not take (no environment cube: the ground program c47fca91e9571382 and its family of 14219 words, b72ac1b4e29f8483 and ef010f268399d2f3, shade by spherical harmonics and have no lighting loop). Their pixels stay the game's own lit colour, which the mode does not light.

**The ground programs that light by spherical harmonics (guides, `rt_guide_sh.h`).** The census line named twelve programs at the Hyrule Field save, and eleven of them are the same make: `c47fca91e9571382`, `b72ac1b4e29f8483` and `ef010f268399d2f3` (the Kokiri and Field ground), `5fbaa372e5b10593`, `c27cdc811db1c770`, `12daa3fb6e9f429f`, `c8c2e031485dba68`, `7c15a8a15c3c25f1`, `154f1dcf49e89946`, `4f23e6afd94d0324` and `f1adbd896dfeefad`, opaque surfaces of the scene with no environment cube and no lighting loop: the colour is the sun's term and the harmonics' ambient, each times the albedo (`out = NMax(0, sun x albedo x shadow) + NMax(0, albedo x ambient)`), the ambient from the constant bank by the normal. The patch finds the albedo as the one node both terms of a channel's store share and the normal as the last group of three dot products of one vector with rows of four words of the bank (the matrix the harmonics are dotted with), makes the normal a unit vector and writes roughness 1 and F0 0.04 (flags 7). Read in the cache's SPIR-V, offline: found in all eleven (and in 122 more modules of the same make in the cache), `RX_VK_RT_GUIDE_SH=0` turns it off. The twelfth, `489438d734e2463a` (1399 words, one texture, a direction in, a colour out), is a sky dome and is left. The normal's space and sign are read from the code, not seen on a GPU. Each program that still keeps no guide stores is logged once with its reason (`vk: rt guides: program <key> keeps no guide stores: <reason>`).

**Preparing the shaders for the mode (precompile).** The game's preparation builds the pipelines of the notes (the pipelines play drew) from the programs the cache holds. The mode changes the module of every lit program (the guides' stores, and with the other bits the traced reflection, lamp and GI lookups) and the water's, as the programs are loaded, **when the mode is on in the process's environment**, so a preparation made as the installer makes it, with no `RX_VK_RT`, builds the game's own pipelines and none of the mode's: in play every lit draw waits for a pipeline made at first sight ("Shaders built (4 s): 734, Draws left out (4 s): 1847" at the Market). To prepare the mode's: `RX_VK_RT=72` (bit 8 for reflections as well: 72 is the mode with them) in the environment of `longshot.exe --prepare-shaders --compile-shaders most`, after (or before) the plain preparation. The pipeline cache keys a pipeline by its modules' code, so the two sets live side by side and never mix: a start with the mode off draws the game's, one with it on the mode's. What it costs is not measured here: the lit programs are most of the 32,870 pipelines, so about as much again in time (the plain preparation took 675 s) and in the cache file (1.7 GB, read whole at every start), less what the driver's own cache already has. The preparation's log says at its start how many notes are of programs the mode patched (`vk: precompile: the mode's pipelines: N of the M graphics notes ...`, 0 for a plain preparation) and at its end how many water variants it built; the water programs' variant is built beside each note of a water program, under the key a marked draw asks for. Not prepared: the cloth capture's vertex stages (the scene agent's) and the mode's own compute pipelines, which it makes at its first frame.

**What a water program is (the rule, not a list).** The Market's pond was drawn by none of the three programs named first (`51b56e5cab37da1f`, `77882e71868293d1`, `6aec94b96e0e8953`: their status counts were 0.0 there), so the variant is made for every program of the water's kind, found by what it does: a fragment program that the guide patch finds a specular environment lookup in and **no diffuse environment lookup** (its ambient is baked in the vertex attributes 13 to 15), and whose module has the draw's diffuse scale (`c5` word 106), the sun's colour (`c6` words 20 to 22) and the cluster's light count (`ssbo0`) loaded, as `rt_water_spirv.h` `patch` finds them. The cache has 37 programs without the diffuse lookup; 31 of them satisfy the rest too (the water's three among them), and they are the game's forward-lit translucent family: water, and with it ice, glass and the like, whose own light is doubled over the mode's in the same way. The status line `the water (...)` lists every program of the kind that was drawn, with its draws a frame with the variant and with the game's lighting and the reason; a program the rule does not take is not told, and the pixel history probe (`pixhist`) names whatever else paints a water pixel.

**The pixel history probe (`pixhist=x,y[,frames]`).** Reading shader code to guess what paints a pixel has failed three times (the flames, the water's glints, the terrain), so the mode can tell what the game's draws did to one pixel. Write `pixhist=0.42,0.88` (fractions of the picture, as `probepixel`; an optional third number is the frames, 1 to 6, 3 by default) in the control file while the game runs: for those frames, before every draw into the scene's colour target a one-texel compute pass copies that pixel into a host-visible buffer (the render pass is ended around it, so those frames are slow), and one more is taken at the first draw outside the scene after a run of scene draws. Some frames later (five) the log says, once a frame: `vk: rt pixhist: frame F, pixel (x, y) of WxH: N samples ..., M of them changed the pixel, in order:` and for each draw that changed it a line `#i before|after the fog: program <key>, blended (src a dst b) | not blended, depth test t write w func f, patched, stores guides | not patched (stores no guides), colour mask m, target <texture id>: r g b -> r g b`. Reading it: the draws are in the order the game made them; `before`/`after the fog` is the fog's composite (the mode's pass is there: the colour before it is the game's, after it the mode's, and the late draws that follow are the late layers); the program key names the draw (look it up in the log's lines for the program: the water's, the flame's, the terrain's); blend factors 5 and 6 are source alpha and its inverse (an alpha layer), 1 and 1 an additive glow; `patched` is a program the guide patch took, so the pixel has a guide where it painted last; the colours are the scene's linear values, before the tone map. The last draw that changes the pixel is what the owner sees there, an earlier one that a later opaque draw painted over is what the pixel only seemed to show. It is off unless the word is written, costs nothing otherwise, and a draw into another target than the scene's (a half-size pass, the shadow maps) is not sampled. Not run on a GPU.

**Switches for each patch family (play and preparation alike).** `RX_VK_RT_GUIDE_SH=0` leaves the harmonics' ground programs without guides (the guides of the other programs stay); `RX_VK_RT_WATER_RULE=0|1|2`: 0 no water variant at all, 1 the three programs named first only, 2 (default) every program of the water's kind by the rule; `RX_VK_RT_GUIDES=0` leaves every guide patch out, and the traced reflection lookup goes with `RX_VK_RT` without bit 8; `RX_VK_RT_CLOTH=0` the cloth capture (and its prepared stages). A preparation reads the same environment, so a family left out of play is left out of the preparation. The offline check of the patches is `spirv-val` over every module they make (the cache's own modules as input, `--target-env vulkan1.3` with the relaxed layouts): all 1161 guide-patched modules (the harmonics' 133 among them) and all 91 water variants validated on 2026-11-17, as did the 1905 unpatched ones, so the preparation's hang of that night was not a module the driver could not take.

**The preparation's stall line.** When nothing in the noted pipelines has finished for 30 s the log now says `vk: preparation: pipelines in flight (program/variant, what, seconds): ...` for the programs the workers are inside of, longest first (a note, a water variant, a cloth capture): a driver that does not return from one names it, and a deadlock shows as no program in flight at all.

