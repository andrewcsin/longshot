# Path-traced mode: where it stands (2026-11-18)

This is the state of the path-traced mode that was attempted on top of the ray tracing of
[pull request 727](https://git.magicbean.dev/MagicBeanDev/Longshot/pulls/727), written when the work was parked. It says
what works, what does not and why, and what was learned. The code is the branch of
[pull request 1151](https://git.magicbean.dev/MagicBeanDev/Longshot/pulls/1151); how each part is built is in
[ray-tracing.md](ray-tracing.md).

These words say how a statement is known:

- **seen**: looked at in the game on a GPU by a person;
- **measured**: numbers from a run's log or from pictures of a run;
- **test**: proved by a game-free check in `tests/`;
- anything else is marked **read from the code**; that kind turned out wrong often enough here to be treated as a
  guess.

## 1. Where it stands

**The mode is not usable, and the work is parked.** It was meant to replace the game's lighting of every surface by
traced light: the sun, the sky, bounces, and every glowing thing as a light. After three days it does that outdoors by
day, with the faults of section 4, and fails in three ways that matter:

- **Interiors stay dark.** The game lights its halls with baked ambient and with fog beams, not with light that a ray
  can follow. The mode drops the ambient and has nothing to put in its place (section 4.1 to 4.6).
- **Video memory ends a session after about ten minutes.** With the mode on, the Market sits at about 90 % of what the
  driver allows, where the test launcher's safeguard closes the game (4.11).
- **Frame rate.** About 20 to 27 fps where the game alone gives 64, on a Radeon RX 9070 XT at 1280x720 internal (4.12).

**The base is old.** The branch sits on pull request 727 as it was on 2026-11-16 (`19f973b0`). That pull request has
since been rebased onto a newer `main` (head `6468baf5`), and `main` itself is 91 commits past its base. A merge with
the newer head exists as a local branch; it compiles and passes the same checks as the pull request's own tree, and it
has never run on a GPU (4.15).

**What is usable from it:** the diagnostics (section 2), the parts listed in section 3, and the facts about the game's
rendering in section 5. Several of those parts do not need the mode: the guide buffers, the flames and lanterns as
emitters, the cloth capture's fixes, the scene gate, the reflection view.

Test machine for everything below: Windows 11, Radeon RX 9070 XT 16 GB (driver 26.11.1, no `VK_EXT_opacity_micromap`),
the scene at 1280x720 upscaled by FSR 4 to 2560x1440. Nothing was run on NVIDIA, Intel or Linux.

## 2. What is in the branch

About 340 commits on the base (about 270 without merges), almost all in files of our own; in pull request 727's files
there are marked hook lines (`ours, not #727's`). Its committed shader headers are byte-identical to the base's
(`tests/test_727_headers_untouched.py`).

### Switching it on

`RX_VK_RT` bit **64**, or the Graphics row **Ray tracing: path-traced (preview)** (read at the start). The runs used
`RX_VK_RT=72` (reflections and the mode), `RX_VK_RT_ALPHA=1` (cut-outs in the ray loop without micromaps),
`RX_VK_RT_REFL_WAY=buffer` (textured reflection hits; not the default) and `RX_VK_RT_PT_DENOISE=2` with the denoiser
plug-in named by `RX_VK_RT_NRD_DLL` (the plug-in is not part of the tree, see [ray-tracing.md](ray-tracing.md)). The look
rows stood at glow strength 1, bounce light strength 4 and 2 bounces.

### Live words

Each control file is named by an environment variable and read once a frame; a word stays until another value is
written (`view=none` leaves a view; an empty file does not).

| File | Words that are **on** by default | Words that are **off** by default |
|---|---|---|
| `RX_VK_RT_PT_CTL` (the mode and the kept scene) | `emitfull`, `layerguides=2`, `reflskip`, `waterlight`, `keptclass`, `clothkey`, `clothkeep`, `vramline=86`, `budgetkeep`, `emitguide=1` (acts only with the guide's patch) | `volume=1\|2`, `volcal=1`, `volhit=1`, `panetwin=1`, `hulls=1`, `cascut=1`, `roomrule=1`, `blascompact=1`, `warpfree`, `glassintake`, `preupgrade`, `keptswap`, `keptgone`, `clothscan` |
| `RX_VK_RT_LAMPS_CTL` (the emitters) | `flames=1`, `flamehold=1`, `glasspanes=1` | `emitauto=1`, `sunpass=1`, `listlevel=1`, `emitcensus=<frames>`, `glasspanes=3` |
| `RX_VK_RT_REFL_CTL` (the reflection buffer) | `hitseed=1`, `hitlights=2` | `hitbound=` |
| Environment only | the scene gate (`RX_VK_RT_SCENE_GATE=0` turns it off) | `RX_VK_RT_GUIDE_EMISSION=1` (the emission guide: patches about 1,900 programs, needs its own shader preparation), `RX_VK_RT_REFL_FAST=1` |

Everything in the right-hand column is off because it was never seen to work, or was seen not to.

### Diagnostics

These are the most reusable part. All are words in `RX_VK_RT_PT_CTL` unless said otherwise, and all print to the log.

| Tool | What it answers |
|---|---|
| `pixhist=x,y,frames` | Every draw that changed a pixel, in order, with its program, blend and depth state, target, the colour before and after, and what the scene's intake did with its geometry. |
| `probepixel=x,y` | What the eye's ray and the sun's ray from a pixel meet: each instance once with its class, program, geometry hash and count, and which one stops the sun's own ray with the cut-outs resolved. |
| `emitcensus=<frames>` (`RX_VK_RT_LAMPS_CTL`) | Every light the emitters took, with the evidence, triangles, area, record and power, and every draw refused, with the reason. One total must read 0: pixels lit by a light that is no entry of the emissive list. |
| `view=reflection`, `view=reflhit` | Only what the reflection rays returned; the second splits a hit into albedo, light and kept picture (broken in the build that was looked at, fixed afterwards, not run). |
| `view=emitdirect`, `view=volume`, and the older views | One term of the picture alone. |
| `vk: rt cpu by part` | The render thread's time in each of our parts, one frame in eight, sorted. |
| `vk: rt memory: the driver's N MB = ...` | The driver's number split into texture, render-target, other-image and buffer blocks, ours among the buffers, and what is held outside the allocator. |
| `the fog volume's unit` (with `volume=1`) | The ratio of what our copy of the fog gathers along the eye's segment to what the game's composite adds there, in three depth bands. |

### Tests

About 68 game-free checks named `tests/test_rt_*.py`. The ones written in the last rounds, and what each proves:

| Test | Proves |
|---|---|
| `test_727_headers_untouched` | None of pull request 727's generated headers differs from its bytes at the base. |
| `test_rt_translator_stamp` | Nothing of ours changes the files that stamp the program cache. |
| `test_rt_scene_gate` | A loading screen or menu at the output's size never becomes the scene; a real change of resolution does. |
| `test_rt_cloth_keep` | Captured cloth pieces keep their own entry when the camera turns, and 5,000 pieces never run out of the 1,024 slots. |
| `test_rt_inst_bound` | Under memory pressure far casters go first and casters within 80 m are never given up. |
| `test_rt_volume_math`, `test_rt_volume_make`, `test_rt_volume` | The fog volume's mapping, conversion and march on a CPU model with a synthetic lit slab; the store's making cannot fail silently; the shaders' text matches the model. |
| `test_rt_evidence` | The opening rule's decision table (a flat island of any size with sky behind is taken, with stone behind it is refused) and its bounded asking. |
| `test_rt_sunpass`, `test_rt_blas_compact`, `test_rt_cut_rules` | The logic of three parts that were built and never run (4.5, 4.11, 4.7). |

A test here proves the logic it drives. Twice the tested table was right and the code that feeds it in the game was not
(section 6).

## 3. What works

| Part | How it is known |
|---|---|
| The sun's direct light and shadow, full size, outside the denoiser | seen |
| Guide buffers (normal, roughness, albedo, F0) stored by the lit programs, in about 78 % of the cache's lit stages | measured |
| Layers over a surface: the terrain's blended ground layer and the depth-writing layers (the character's eyes) give the surface that is lit (`layerguides`) | seen (the field's ground, the eyes) |
| Flames as lights: the flame's own triangles in the emissive list with a record measured from the game's picture every frame, held while covered or out of view | seen (torch and stick) |
| No stand-in light reaches the mode; a surface whose emission cannot be evaluated is no light | measured (the census total reads 0), seen (no red cave from the unlit web) |
| The reflection's hits show the game's texture and are lit by the mode's own estimator; only the water asks for the pass | seen at the pond, measured |
| `view=reflection` | seen |
| The scene gate: the mode no longer takes a loading screen or menu for the scene | measured (no image set at the output's size in the last runs; three in a run before it), test |
| Flicker with the ground's guides on | seen gone |
| Captured cloth: slots returned, one entry a piece (`clothkey`) | seen (the tent's shadow with the word on), test; as the default it was not looked at again |
| Remembered models are visible to reflection rays (`keptclass`) | seen (at the pond) |
| Loading pipelines when the game makes the program instead of keeping all 33,091 alive | measured (a fresh start holds 3.7 GB, was 5.3 GB) |
| The emitter rule's cost bound | measured (about 2 ms a frame of per-draw work in the temple's hall with the rule on, was over 60 ms) |
| The fog volume's copy is correct | measured (ratio 1.03 to the game's composite, 4.2) |
| Pull request 727's headers kept byte-identical, with a test that holds it | test |

## 4. What does not work, and why

### 4.1 Interiors are dark

The mode removes the game's baked ambient and lights a surface only by what rays find. Indoors the game has no such
light. Its halls are lit by that ambient and by fog beams; the windows are opaque glass. Three things would have to
exist together, and none does:

1. openings that are open to rays (window glass and depth-only stand-ins close them, 4.5 and 4.6);
2. rays guided towards an opening, because a ray started at random almost never finds a small one (measured in 4.6);
3. the game's glowing window materials evaluated as lights (4.3).

In the Temple of Time's hall at midday the game's picture has a mean brightness of 59 of 255 and ours 33, with the
emitter rule on or off (measured on screenshots of the same view).

### 4.2 The fog volume as a light

The beams are the game's volumetric fog. Our copy of that volume is right: marching the eye's own segment through it
gives 1.03 of what the game's composite adds on the same pixels (bands: 1.27 under 6 m, 1.06 from 6 to 20 m, 0.92
beyond; measured). At that true strength it lights nothing visible: with the camera still, pictures with the volume on
and off differ by less than two pictures of the same setting do (measured).

In an earlier build the volume's light was multiplied by 16 and both halls looked lit and close to the game. That
factor was a stand-in for the ambient, not a unit: the fog scatters a small share of the light that passes through it,
and the room is bright in the game for other reasons. The march also cost 47 ms a frame at full size in the temple
(measured).

### 4.3 The emission guide

A patch lets a lit program store its own emission term per pixel, so a surface radiates what its shader says this
frame. Offline it stores an emission term in about 1,900 of 46,389 fragment modules, and the patched modules validate.
In the game it contributed on 2 to 3 % of the pixels in a cave and on none in the temple's hall (measured). It refuses
the burning web's program ("a load of memory the program writes") and measured neither of the two large glowing panes
in the temple. So the two cases it was built for are the two it does not cover.

### 4.4 The general emitter rule

The aim was that every glowing material becomes a light without being named. Its history is the main lesson of this
work:

- An older part gave window-type surfaces a **stand-in point light** (a colour times a share, with a range of 25 m)
  beside their triangles. It had been reaching the mode all along and lit a cave red from a web that was not burning.
  It is removed for the mode.
- The emission read from a program was an **upper bound** (textures and state taken as 1): the web's burn colour
  without its burn state.
- A **size cap** meant to keep stone out excluded the temple's windows, which are far larger than a pane.
- Candidates were **never measured** in the real game although the rule's test passed. In the last run 2,987 draws
  were asked in the temple's hall, 65 measurements were scheduled and no opening was taken.
- With the rule on, the render thread once spent over 60 ms a frame in it; that is bounded now.

With all of that corrected, the rule takes flames and lantern glass correctly and still finds no window in the
temple's hall (4.5).

### 4.5 The temple's windows

The glass is drawn by a lit program that writes no depth; in the ray scene the opening is closed by the same glass's
depth pre-pass model, which is solid, and by stone 12 to 16 cm away. The sun's ray from a pane is stopped there
(measured, with the hall entered from outside; in a run started inside the hall the glass was not in the ray scene at
all and the sun fell in). The hall's large panes are taken to be two glow-family materials of 37 and 10 square metres
whose emission only the emission guide could evaluate (read from the logs and the code, 4.3). Passing the sun through
a confirmed opening (`sunpass`) is built and tested as logic and was never run, because no opening was ever confirmed
in the game.

### 4.6 The Deku Tree's mouth and top opening

The bright mouth is not a glowing surface. The surface in it is a depth-only draw into another target; the brightness
is fog (measured: the emitters' intake names the target, the probe sees no emitter). With that surface left out of the
ray scene, the eye's ray reaches sunlit ground outside and the sun's ray reaches the sky, and the room still does not
get brighter (measured): too few rays find the opening. This is the missing ray guiding of 4.1. The top opening of
the tree's hall is the sky seen through a hole with a fog shaft under it (read from the code), the same case.

### 4.7 The tree's shadow in the Market

The shadow is leafy at the rim and a solid blob at the core. On the sun's ray stand the real leaves (a cut-out, right),
a 36-triangle depth-only proxy of the canopy drawn with a constant-white program (solid for rays), and the game's own
card for its shadow cascades. The game's shadow is leafy because its cascades draw the textured card and never the
proxy. Until the last build the probe listed cut-outs as whole triangles and could not say which instance stops the
ray; the probe that can was not run at the tree. Two rules (`hulls`, `cascut`) are off: switched on live, the first
left out 1,626 placements without changing the shadow, probably real casters among them, and the second never fired.

### 4.8 The water

Seen with `view=reflection`: the mirror's radiance is bright and textured, while the water in the final picture is
nearly black, so the water's own shading weighs the reflection down. Rays that leave the water returned black, not
sky. Things pop in and out at the edges of the water's plane. Consecutive frames differ about as much with the fix that
was tried as without (measured). Fixes for the sky and the split view were committed after the last look at the pond
and never run.

### 4.9 The hall's floor

The floor reflects in the game and with pull request 727's reflections, and is matte in the mode. The mode overwrites
the reflection pass on every pixel it lights and uses its own specular ray (about 400,000 a frame in the hall,
measured); what that ray hits is lit only by the mode, which indoors is nothing. With the reflection pass let through,
the reflection view shows the floor mirroring the hall and the picture does not change.

### 4.10 The burning web

Not a light. The flames on it are (small ones); its own surface is the case of 4.3.

### 4.11 Video memory

Measured at the Market, of about 13 GB the driver allows:

| | Used | Textures | Notes |
|---|---|---|---|
| Ray tracing off | 10.9 GB (84 %) | 6.5 GB | The game fills spare memory with textures up to its own budget. |
| The mode on | 11.7 GB (90 %) | 3.4 GB | Our parts hold about 2.2 GB of buffers (1.1 GB of it bottom-level structures); the textures are squeezed to make room. |

So memory does not leak; two budgets collide. The game's texture budget does not know what the mode needs, the squeeze
that should make room waits while there is free space in blocks that textures cannot use, and the total settles at the
line where the test launcher closes the game. (That line was set at 90 % after the test PC hit the same bug check three
times during this work; its cause was not established.) Two remedies are built and were never run: counting only the
image pools' free space (`roomrule`) and compacting the bottom-level structures (`blascompact`). The mode also costs
half the texture budget, which nobody compared by eye.

### 4.12 Frame rate

In the Deku Tree: 64 fps and 4 ms of render thread with the game's own picture shown, 22 to 27 fps with the mode's
(seen on the overlay). Our own work on the render thread was about 14 ms a frame and came down to about 10 (measured,
`rt cpu by part`): the top level, the per-draw notes, the reflection's per-draw hook. The GPU side is one path a pixel
plus the denoiser.

### 4.13 Quarter and half size

With the fog volume's light on, the reduced sizes of the indirect light looked unusable (seen). That light was added
at a block's one sample pixel and upscaled. It was moved to the full-size side afterwards; not looked at again.

### 4.14 The denoiser

Only the plug-in route with NVIDIA's Real-Time Denoisers (ReBLUR) exists, from a DLL outside the tree. DLSS Ray
Reconstruction and FSR Ray Regeneration were requirements of this work and were not started; the second has no Vulkan
interface.

### 4.15 The base

See section 1. The local merge with pull request 727's newer head changes the program cache's stamp (the pull request
itself moved it), so every shader cache is rebuilt on its first start. Its counter layout in `rt_pt.comp` differs from
this branch's (792 words against 797, the fog calibration's counters at another place); anything moved between the two
trees must settle that first.

## 5. What we learned about the game's rendering

- **The beams** in the Temple of Time and the Deku Tree come from the fog's composite (program `1a7482c0ec9991ea`),
  which runs with or without ray tracing: `scene * exp2(-optical depth) + in-scatter`, both read from 3D textures of
  128x72x96 cells in the camera's frustum, cumulative from the eye (measured: the bound textures and the calibration
  of 4.2). A third volume of the same size feeds the analytic fog beyond the far plane (read from the code).
- **Windows** are opaque: nothing is seen through them. A town's lit windows at night are glowing materials with no
  lamp behind them; in the temple's hall the light is ambient plus beams.
- **The glow family's words are upper bounds.** A material carries a colour such as 100 or 200 that the program
  multiplies by textures and state (a burn state, the frame's emission scale). Read without those it is not what the
  surface emits.
- **Three passes draw a model differently.** The camera's depth pre-pass draws many models with one constant-white
  fragment module and no texture (the same module under at least three program keys); the lit pass draws the textured
  program, often without writing depth; the shadow cascades draw their own cards. A ray scene built from the pre-pass
  gets solid stand-ins where the game shows cut-outs or glass.
- **Lantern glass and window panes** emit as lit plus an emissive term scaled by the frame's emission scale; flames
  are unlit blended meshes whose colour comes from a ramp over a screen-space density, so their radiance can only be
  measured from the picture.
- **Particles** such as embers are separate draws with a new place each; a light kept at one after its draw ends is a
  light the game does not show.
- **Video memory**: the game sizes its texture budget from what is free and uses it (4.11). Keeping every pipeline
  alive from the start costs about 2 GB against loading them when a program is made.
- **The game also renders a small 128x128 scene** in some frames and full-size screens while loading; anything that
  follows "the largest target with lit draws" will take those for the scene.

## 6. What we learned about the way of working

- **Fixes reasoned from the code did not hold.** On the last day seven builds were looked at on the GPU. Each carried
  fixes that had only been read from the code, and each look found some of them wrong and at least one thing worse than
  before: the eyes blanked by the new reflection way, the frame rate at 3 fps and then 10 fps from the emitter rule, the
  tent's shadow gone for good after a change of its key, the temple's hall darker than the build before. The first
  two days went the same way with smaller builds.
- **A counter per rule was what named causes.** Every cause that was finally found came from a status line that
  counted what a rule did and why: the cloth's slots refused, the piece swaps, the candidates asked and measured, the
  draws turned away at the intake, the fog's ratio. Where a rule had no counter, a look could only say "still broken".
- **Tests held what they tested.** The logic tests were right every time. Twice the game went wrong beside them: the
  tested table was fed by code the test did not drive (the opening rule, the unlit card route). A test of a rule needs
  the path that feeds it, or a recorded frame's draws.
- **The test set-up produced false alarms.** An empty control file reset a default and looked like a regression; a
  control file's presence switched the instance store off (33 ms of CPU a frame, not 3); test packs were built without
  FSR 4;
  a changed stamp dropped the program cache and looked like a broken feature; a start line lacked the reflection way;
  words were written to the wrong control file; the launcher kept every pipeline alive; a run with ray tracing off
  tripped the game's fallback to loading everything at the start. Read what a run actually had on before judging it.
- **Time on the GPU with a person present was the scarce resource**, and it was spent on builds that were not ready.
  One live reading with the right diagnostic settled more than a round of offline reasoning. The diagnostics should
  have come first and the features after.
- **A look that "looked good" misled once.** The fog's gain of 16 was liked and was wrong (4.2). A measured ratio
  against the game settled it in one stop.

## 7. If someone continues

1. **Sync the base first**: pull request 727's newest head, then `main`, and run the result before anything else.
2. **Decide what lights an interior.** Either keep the game's ambient indoors and trace only what can be traced, or
   build light through openings: open the openings to rays and guide rays to them. Without one of the two the mode has
   no interiors, whatever else is fixed.
3. **Evaluate emission exactly or not at all**: finish the emission guide for the programs it refuses (the web, the
   temple's panes), measured against the game's own picture.
4. **Memory before features**: make the texture budget leave room for the mode, run the two remedies that exist, and
   compare the picture with half the textures.
5. **The scene should follow what the game shows**, not its depth pre-pass: cut-outs and glass from the lit draws,
   casters from the cascades' own geometry.
6. **A real denoiser route**: Ray Reconstruction or Ray Regeneration, which was the reason for the guide buffers.

Before any of it: every new rule gets its counter and its live word, and nothing goes to a look that has only been
read from the code.

## 8. Pointers

- **How each part is built:** [ray-tracing.md](ray-tracing.md), sections "Path-traced mode", "Emitter lights",
  "Reflection buffer", "Guide buffers", "Textured hits" and the notes at its end.
- **This branch** is the one of [pull request 1151](https://git.magicbean.dev/MagicBeanDev/Longshot/pulls/1151). It
  was put together from three topic branches (the path pass, the emitters, the kept scene). Those, and the merge with
  pull request 727's newer head, are not part of the pull request.
- **Checks:** `python -I -B tests/run_all.py`; on the Windows machine used here 18 checks fail with or without this
  branch (the same ones fail in pull request 727's tree). There is no CI for this.
- **The lamp list's layout** used by the lamp shadows is from
  [pull request 815](https://git.magicbean.dev/MagicBeanDev/Longshot/pulls/815).
