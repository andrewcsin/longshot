# Camera: the game's view, and the mods' camera service

Where the game builds its view, how Longshot already changes it (the free camera, the field of view, native mouse look,
camera speed and centering), and what the script mods' camera service (`longshot/camera`, spec 9.10) is built on. For
contributors; mod authors want [the camera guide](../../../assets/modding/docs/camera.md). The code is `host/game/camera.c` (the hooks' side),
`host/game/pause.c` (the game held still and its HUD hidden), `host/modapi/camera.c` (the API), `host/modapi/services_input.c`
(between the two), and the hooks in `host/hos_main.c` (`hos_oot_free_view`) and `host/oot_fov.c`.

Only the supported game build is covered (the one `nx2/oot_patches.py` patches and whose table has the `camera.lens` hook site). Nothing here has been
run in the game yet; what a run has to confirm is [at the end](#what-a-game-run-has-to-confirm).

## The objects

The gameplay camera is reached through CameraMgr's singleton (`hos_main.c` `oot_gameplay_view`; the same walk is in
`host/oot_fov.c` and `host/oot_state_tap.c`):

```
manager = load64(load64(0x84ca6bc0));   cameras = load32(manager+32) ? load64(manager+40) : 0
camera0 = load64(cameras);              view = load64(camera0+120)   (a sead::LookAtCamera: its vtable 0x84c18a88)
```

The view, as the host uses it:

| Offset | What | Type |
|---|---|---|
| +0 | vtable | |
| +8 | the view matrix, world to view: rows right, up, back (it looks along -back); column 3 is `-dot(row, eye)` | 3x4 float, row-major |
| +96 | the eye | 3 doubles, metres |
| +120 | the target | 3 doubles, metres |

Angles as the host writes them: yaw `atan2(dx, dz)` of eye minus target (0 toward +z, pi/2 toward +x), pitch positive
looking up. No up vector is stored where the host looks; the view's matrix is built with the world's up.

The field of view is `camera0+0x13c`, a float, the vertical angle in radians; the projection takes it at the hook site
`camera.lens` (`0x804e52f8`, in the same view-building function), where `hos_oot_fov` sees it in `s0`.

The player camera Link's input turns is **another object** (its address changes), updated by `f_80644c80`, with yaw at
+0x1a4 and pitch at +0x18c in degrees and its state at +0x204 (3 auto-follow, 4 player-driven): `host/mouse_native.c`.

## How the engine changes the camera today

| Feature | Where | What it writes |
|---|---|---|
| Free camera (Debug tab, `HOS_OOT_CHEATS`) | `hos_oot_free_view`, called at the head of the view's loop in `f_804e48c0` (`nx2/oot_patches.py` `patch_view`), camera zero's view only | the 12 floats at view+8; never the eye, target or field of view |
| Field of view (Insert menu, 50 to 150%) | `hos_oot_fov` at the projection's angle load (the `camera.lens` site) | `s0`, the angle the projection is built from, clamped to 5..140 degrees; outside events, camera zero only |
| Native mouse look (`HOS_MOUSE_NATIVE`, option 6) | `hos_mouse_camera` at the start of `f_80644c80` | the player camera's yaw and pitch |
| Camera speed (option 48) | the sites `camera.yawSpeed`, `camera.pitchSpeed` and their level-2 twins (`host/game/sites.toml`, worker threads) | the turn speed returned, scaled |
| Disable camera centering (option 45) | `hos_disable_camera_centering`, patched into `f_80644c80` (`patch_camera_centering`) | skips state 3's follow |
| Invert camera X/Y (options 16, 17) | the controller's read (`host/nn_hid.c`, `pad_sdl.c`) | the right stick |

None of them writes the game's source camera, which is why turning one off restores the game's view at the next update.

## The mods' camera service

**Reading** (`camera.state()`): `hos_oot_free_view` records camera zero's eye and target (the doubles at +96 and +120,
checked finite) each time the game builds that view, and `hos_oot_fov` records the angle, while a running mod holds
`state.read`, `camera.write` or `ui.hud` (World roots are placed through the view; `game_camera_watch`, set by `modrt_input_settle` when such a mod starts and cleared after
the last one stops), so a mod's first `camera.state()` already sees the camera. The acquire phase reads the last record (under a sequence
count: those hooks may run on job workers; the free view already takes a lock there). A view not built for 250 ms means
there is no gameplay camera (the title screen, a load): `state()` is null; a copy torn by the game's threads keeps the
last one. `fov` is null until the game has built a projection since watching began.

**Overriding** (`camera.override()`): it takes the claim `camera` (`host/modapi/claims.c`), starts from the game's last
view, and publishes an eye, a target and an optional field of view (`game_camera_set`), each within 100 km of the world's origin and the eye never on the target. At the next view the game builds,
`hos_oot_free_view` writes the view matrix from them (`oot_mod_view`, the free camera's own matrix code, so culling and
the picture follow) instead of the game's or the free camera's; `hos_oot_fov` puts the override's angle in place of the
game's (after the menu's scale; not during events, as the menu's row). The game's camera keeps running underneath, and
the eye and target at +96/+120 stay the game's: releasing the override restores the game's view at its next build.

Unlike the menu's field of view, the view override applies in events too (the free camera does the same). A mod that
should not fly the camera in a cutscene releases it there.

With nothing watched or overridden, each hook is one relaxed load (`game_camera_active`).

**Projecting** (World roots and `ui.project`, assets/modding/docs/ui.md): once every writer of the view has had its turn in
`hos_oot_free_view` (the game's own matrix is there when the hook runs, since the free camera's and a mod's override
written there are what the game draws), `oot_record_matrix` copies the 12 floats at view+8 into the record
(`game_camera_matrix_hook`), while watched: a running mod holds `state.read`, `camera.write` or `ui.hud`. At the acquire
phase `host/modapi/camera.c` `modrt_camera_project` reads the record once a frame (`modrt_game_camera_view`,
`services_input.c`) and takes a world point through it:

```
view space   v = R p + t          R's rows right, up, back (the matrix as recorded; one the record lacks, or not a
                                   rotation, is built from the eye and target as oot_write_view lays the free camera's out)
depth        d = -v.z             (the view looks along -back); behind the camera when d <= 0.05 m
the picture  fx = 0.5 + v.x / (d tan(fov/2)) / (2 aspect),   fy = 0.5 - v.y / (d tan(fov/2)) / 2
```

`fov` is the angle `hos_oot_fov` recorded (the projection's vertical angle, after the Insert menu's scale and a mod's
override), and `aspect` the cameras' ratio: `hos_wide_ratio` (the `wide.*` hook sites give the game's 16:9 cameras the
picture's ratio, the vertical angle kept), 16:9 when it is 0. The renderer puts `(fx, fy)` on the picture as the present
fits it in the window (`gpu/vk/vk_present_rect.h`, `host->aspect_ratio`), so a pillarboxed picture is no error.

How the layout was checked, from the code that writes it: `oot_write_view` writes the rows `(cos yaw, 0, -sin yaw)`,
`(-sin pitch sin yaw, cos pitch, -sin pitch cos yaw)`, `(cos pitch sin yaw, sin pitch, cos pitch cos yaw)` with yaw
`atan2` of eye minus target: the third row is the unit vector from the target to the eye (back), the first is
`up x back` (right), the second `back x right` (up), and column 3 is `-dot(row, eye)`, sead's LookAtCamera layout. The
free camera (Debug tab) moves its eye along row 0 for the stick's right and the flight cheat reads row 0's x and z
(`view+8`, `view+16`) as the screen's right, both used in the game, so row 0 is the picture's right and row 1 its up.
Once a run, `modrt_game_camera_view` compares the eye the matrix holds (`-R^T t`) with the recorded eye and logs
`mods: camera: the view matrix's eye ... is not the recorded eye` when they are more than 0.5 m apart (three times at
most): the line a run looks for.

## Pause and the HUD

`game.pause()` and `longshot/ui`'s `hideGameHud()` (spec 9.10, a photo mode's) are built on two things of the game's
own, found by reading its code and data on a PC with the dump (nothing of either is in the repository but names,
addresses and the names' hashes). Neither adds a hook site: both are asked of the game by `game_call` on the main
thread at the acquire phase, and nothing of them runs while no mod holds one (parity gate 5).

### The game's pause manager

The game stops its world through one **pause manager** (its singleton at `0x84eb7e38`): a pause is asked for by its
type's name hash (MurmurHash3, as the flags') and counted, and while a type's count is above 0 the systems ("rows") its
column of the table `System/CombinationDataTableData/Default_engine__system__PauseConfig` (in `Pack/Bootup`) marks stop.
How it was found and what it is:

| Piece | Where | How it was found | Confidence |
|---|---|---|---|
| The request | `f_80b1b980(hash) -> was 0` | The event action `SeqOneShotRequestPause` (its name method `f_83bd43a0`, its execute 20 slots after it in the vtable, `f_83bd4260`) hashes its `PauseType` parameter and calls it. It finds the type's entry by binary search, adds 1 to its count (`ldadd` at +0x1c) and tells the manager's listener (+0x48, slot 0: `(hash, 1)`) | High |
| The release | `f_80b1ba70(hash) -> is 0 again` | `SeqOneShotRequestReleasePause`'s execute calls it; it takes 1 off the count (never below 0, a `cas` loop) and tells the listener `(hash, 0)`. The event actions `OneShotPauseMgrRequestPause` and `SeqOneShotReleasePause` do the same inline through the same singleton | High |
| The manager | `+0x00` count of types, `+0x08` entries of 0x20 bytes (the hash at +0x08, the rows' 128-bit mask at +0x0c, the count at +0x1c), `+0x10`/`+0x18`/`+0x24` the rows' hash table (keys, bit numbers, capacity; open addressing) | `f_80428cc0` (is a row paused: the OR of the masks of the entries whose count is not 0, the row's bit from the table) and the camera's own test in `f_82bab0f0` read it so | High |
| The game's pause menu uses it | `f_802f64c0`, `f_8340b360`, `f_8340c940` ask for `PreGamePause`, then `GamePause`, then `PostGamePause` (a table of the three hashes at `0x83f36804`, indexed by the menu's state) and release each in turn | The hashes against the table's names | High |
| The pause types | `ClickPause`, `DebugPause`, `EventBancChangePause`, `EventDisableController`, `EventDisableController_Camera`, `EventPlayMovie`, `EventSetupOrRestore`, `GameOverPause`, `GamePause`, `LoadingPause`, `PostGamePause`, `PreGamePause`, `ResetGimmick`, `ResetGimmickFromScript`, `SceneBeginning`, `SceneTransition`, `SystemPauseWhileLoading`, `UpdateBancResource`, `UpdateResourcePause`, `WarpPause` | The table's columns | High |

What the types stop, for the rows a photo mode cares about (`P`: stopped):

| Row | DebugPause | ClickPause | GamePause (the menu) | EventPlayMovie |
|---|---|---|---|---|
| Actor (every actor's update) | P | P | . | . |
| Camera (the camera manager's calc) | P | . | P | . |
| Graphics | . | P | P | . |
| Custom_SceneDraw, Custom_ActorDraw | . | . | . | P |
| Custom_PhysicsUpdateWorld, Custom_WorldMgr (the time of day) | . | . | P | P |
| Custom_EffectSystem, Custom_SoundPauseAll, Custom_TimerMgr, Event, UI, LOD, Resource, Scene | P | P | some | some |

**The type a mod's pause takes is `DebugPause`**, the developers' own: it stops the actors, the effects, the sound, the
game's timers, events and the UI's update, and leaves the 3D drawn (`Graphics` runs; `GamePause` stops it, which is
why the pause menu shows a still picture behind it). No code of the game asks for it (no hash of it is built anywhere in
the code; a type asked for by an event's data was not looked for in the packs), so the count is the mods' alone.

**But it stops the camera.** The camera manager's calc (`f_82bab0f0`) tests the row `Camera` first and returns when it
is paused, and it is what builds the gameplay view (`f_8022f9c0`, then `f_804e48c0`, the view's loop where
`hos_oot_free_view` and so a mod's override write the matrix). With it stopped, an override would have nothing to write
into and `camera.state()` would read null after 250 ms. So while a mod holds the pause, **DebugPause's entry is given the
camera back**: the `Camera` bit is cleared in its mask before the request and set again after the release, so the
manager sees the same rows go as it saw come. The camera then runs over a still world, as `ClickPause` (actors stopped,
the camera running) already has the game do, which says the engine allows it. Under it the right stick still turns the
game's camera, since `Controller` and `Custom_Controller_Camera` are not DebugPause's: a photo mode keeps the controller
with an exclusive `pad.intercept`.

`host/game/pause.c` does that (`game_pause_hold`), and `host/modapi/camera.c` counts every mod's pauses over it: the
first asks, the last release gives back, a mod's stop gives its own back. While one holds, `game.state().mode` reads
`paused` for play (`services_game.c`), so `after()`'s game time stands still from the first frame.

What was ruled out, and why:

- **The frame step's sites** (`frame.stepDivide`, `frame.globalStepDivide`, the `frame.whole*` cuts). Their value
  `frame.seconds` of 0 means "the game's own step", not a step of 0 (`host/nn_vi.c`), so a zero step is not even
  representable there without a new rule; and a step of 0 would reach every division by the step (physics, animation,
  the cloth) untested. The game has a pause made for this: the pause manager.
- **The Debug tab's frame step**: there is none for this game (`hos_frame_step_buttons` is a pass-through stub,
  `host/mkw_glue.c`).
- **`GamePause`** (the pause menu's): it stops `Graphics`, so the 3D is not drawn again and the camera cannot move it.
- **The game's world time scale** (the row `Custom_GameSpStepRateMgr`, a special step rate): a scale of 0 is the
  frame step's problem again, and DebugPause already stops it.

**The `paused` event** (`longshot/game`, `host/modapi/game_events.c` over `game_pause_types`) reads the same manager: one
pass over its entries (20 in this build, bounded by `game_peek`) once a frame at the acquire phase, while a running mod
with `state.read` listens, and nothing otherwise. A type is held while its count's low 31 bits are not 0, as the release's
`cas` loop keeps them. **The game's own pause is the pause menu's three types** (`PreGamePause`, `GamePause`,
`PostGamePause`, which the menu asks for in turn: so the item, map and equipment screens inside it read paused for as long
as the menu is open) **and `GameOverPause`** (`GAME_PAUSE_MENU_TYPES`): those make `game: true`. `ClickPause` (whose user
was not found), the loads', warps' and events' types do not: `mapLoading` and the state's `loading` and `movie` modes say
those. A mod's own pause is the mods' count (`camera.c modrt_pause_held`), not DebugPause's (no game code asks for it, but
a pack's event data was not searched). The first frame a listener is there is a baseline that tells nothing. Confidence:
**high** that the menu's types are held while it is open (the menu's own code asks for them); **medium** that nothing else
of the game holds `GamePause` (no other caller was looked for in the packs' event data) and that the game over screen asks
for `GameOverPause` (its name, not its caller, was read).

**Not stopped by DebugPause**: `Custom_WorldMgr` (the time of day may go on: the sky can move under a long photo mode)
and `Custom_PhysicsUpdateWorld` (the physics world steps, with its actors stopped). A game run says whether either
shows.

### The game's 2D layer

The game draws its UI in render layers named `Main`, `UI_3D`, `Layer3D` and `Layer2D` (the enum of the event action
`OneShotSetLayerVisible`'s `Layer` parameter, its names at `0x83f0f580`). That action's execute (`f_82959180`, the
name method `f_82959460` and the vtable's slot 20) maps the parameter to the layer's name hash (a table at
`0x83f05220`), finds the layer's index in the names at `[0x84eb50a8] + 0x38` (32 lists, live by the bits of +0x108,
each sorted hashes with the index at +0x38), takes the layer from `[0x84ea1cf0]`'s array, and sets bit 0 of its u16 at
+0x88 (shown) under the layer's lock. Cutscenes hide screens their own way (the table
`Game/UI/ScreenVisibleEventTable`, the screen's byte at +0x1a8, `OneShotSetScreenVisible`); no "hide the HUD" switch
of the game's was found, and the game's `HUDSetting` holds one value (`LineFeedWaitFrame`).

**`hideGameHud()` hides `Layer2D`** through that action, called as an event would call it (its parameters below the
caller's stack, as the item service calls `OneShotAddOrRemovePouchContent`), and puts back what it was after the last
hide: hidden by the game already, nothing is asked; shown by the game meanwhile (an event's action), it is hidden again
at the next frame and shown after. Confidence that `Layer2D` holds the HUD is **medium**: it is the only 2D UI layer by
name, the HUD is the game's NintendoWare UI drawn after the gameplay upscale ([upscalers.md](upscalers.md), "The HUD"),
and the UI system's code names `Layer2D` and `Layer3D` together (`f_80ec4b40`); that hiding it hides the hearts and
nothing of the 3D is for a game run. It hides all of the game's 2D (text boxes and menus too), not Longshot's own
overlay or the mods' UI, which the renderer draws.

**The game's own HUD, for the mods' HUD roots** (`longshot/ui` mount's `hideWithGame`, default true). A mod's HUD root is
left out of the UI snapshot (`host/modapi/ui.c surfaces_of`) while `modrt_game_hud_shown` (`services_input.c`) says the
game hides its own: an event or a movie plays (the state's `movie` mode, `host/game/state.h`: EventMgr's event, or a movie
player) or `Layer2D` is hidden as the game itself last had it (`game_hud_shown`: the layer's shown bit, or, while a mod's
`hideGameHud` holds it, what the game last asked). The renderer is not told anything new: a hidden root is not in the
snapshot, as a root whose permission was taken back is not, and the snapshot is built again only on the frames the
answer changes. Read once a frame while some running mod has a HUD root that follows the game's (a few bounded reads:
`game_state_read` and the layer's lookup), and nothing otherwise. Confidence: **medium**. Cutscenes hide their screens
one by one (`ScreenVisibleEventTable`, above), so whether a given cutscene leaves the hearts shown is not read: the rule
hides the mods' HUD for every event, small ones (a chest opening, a talk, if the game runs them as events) included. A
screen-by-screen read of the HUD's own screen (`OneShotSetScreenVisible`'s byte at +0x1a8) would follow the hearts
exactly; it needs that screen found in the UI's tables, not done.

The renderer could also hide the HUD itself: frame generation already copies the picture right after the gameplay
upscale (`framegen_hud_before`), before the game draws its HUD, and presenting that copy would leave the HUD out.
That needs a gameplay upscale in the frame (not in menus or movies), a copy every frame (today only with FSR 3.1 frame
generation), and a change to the renderer's interface; the game's own layer switch needs none of it, so it was not taken.

## What a game run has to confirm

- **The order**: that `f_804e48c0`'s loop head runs after the game has written the view for the frame and before the
  frame is drawn and culled (the free camera relies on it too, unproven by a comment), so an override has no frame of
  delay and culling follows it.
- **The record**: `camera.state()`'s position and target against the Debug tab's free camera start point, in play, in a
  cutscene and after a map change (null during the load).
- **The override** with `assets/modding/examples/photo-mode`: the view moves, the field of view changes, and the release gives the
  game's camera back at once; with the free camera on, the override wins and the free camera starts again after it.
- **Gate 5**: with no mod, both hooks are one load (a `measure` run against `main`).
- **The projection** with `assets/modding/examples/enemy-names` (and a widescreen window, and the Insert menu's field of view at
  another percentage): each label sits over its enemy as the camera turns and the enemy moves, none shows behind the
  camera, and the log has no `the view matrix's eye ... is not the recorded eye` line. In a cutscene the angle is not
  recorded (`hos_oot_fov` leaves events alone), so a label there uses the last gameplay angle; an event camera's view
  matrix is not camera zero's either: the run says what a label does there.
- **The pause** with `assets/modding/examples/photo-mode` in play (Hyrule Field with enemies, a waterfall, a fire): Link, the
  enemies, the effects and the sound stop on the first frame and the 3D keeps being drawn; the override flies and its
  field of view changes; releasing it, everything goes on from where it stood (an enemy's attack, a timer such as the
  Gerudo Training Ground's). Then: the pause taken during a cutscene, with the game's pause menu opened on top (Plus;
  the photo mode keeps the controller, so with another mod), and left held across a minute (does the sky move:
  `Custom_WorldMgr`). The log has no "pause could not be released".
- **paused** with `assets/modding/examples/map-journal`: the pause menu (Plus) opened and closed, its item and map screens
  inside it, says `paused (the game's menu)` and `running again after N s` once each; a door, a warp and a cutscene say
  nothing; the game over screen says paused.
- **hideWithGame** with a mod showing two HUD roots (one `hideWithGame: false`): a cutscene and a text box with an NPC
  (which the game may run as an event) hide the first and keep the second; the first is back with the hearts.
- **The HUD**: `hideGameHud()` hides the hearts, the buttons and the map and nothing of the 3D, and the release brings
  them back; during a text box, and with an event that shows the layer itself.
