# Camera: the game's view, and the mods' camera service

Where the game builds its view, how Longshot already changes it (the free camera, the field of view, native mouse look,
camera speed and centering), and what the script mods' camera service (`longshot/camera`, spec 9.10) is built on. For
contributors; mod authors want [the camera guide](../../modding/camera.md). The code is `host/game/camera.c` (the hooks' side),
`host/modapi/camera.c` (the API), `host/modapi/services_input.c` (between the two), and the hooks in `host/hos_main.c`
(`hos_oot_free_view`) and `host/oot_fov.c`.

Only the supported game build is covered (the one `nx2/oot_patches.py` and `nx2/oot_fov.py` patch). Nothing here has been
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

The field of view is `camera0+0x13c`, a float, the vertical angle in radians; the projection takes it at the site
`nx2/oot_fov.py` patches (`0x804e52f8`, in the same view-building function), where `hos_oot_fov` sees it in `s0`.

The player camera Link's input turns is **another object** (its address changes), updated by `f_80644c80`, with yaw at
+0x1a4 and pitch at +0x18c in degrees and its state at +0x204 (3 auto-follow, 4 player-driven): `host/mouse_native.c`.

## How the engine changes the camera today

| Feature | Where | What it writes |
|---|---|---|
| Free camera (Debug tab, `HOS_OOT_CHEATS`) | `hos_oot_free_view`, called at the head of the view's loop in `f_804e48c0` (`nx2/oot_patches.py` `patch_view`), camera zero's view only | the 12 floats at view+8; never the eye, target or field of view |
| Field of view (Insert menu, 50 to 150%) | `hos_oot_fov` at the projection's angle load (`nx2/oot_fov.py`) | `s0`, the angle the projection is built from, clamped to 5..140 degrees; outside events, camera zero only |
| Native mouse look (`HOS_MOUSE_NATIVE`, option 6) | `hos_mouse_camera` at the start of `f_80644c80` | the player camera's yaw and pitch |
| Camera speed (option 48) | the sites `camera.yawSpeed`, `camera.pitchSpeed` and their level-2 twins (`game/<build>/sites.toml`, worker threads) | the turn speed returned, scaled |
| Disable camera centering (option 45) | `hos_disable_camera_centering`, patched into `f_80644c80` (`patch_camera_centering`) | skips state 3's follow |
| Invert camera X/Y (options 16, 17) | the controller's read (`host/nn_hid.c`, `pad_sdl.c`) | the right stick |

None of them writes the game's source camera, which is why turning one off restores the game's view at the next update.

## The mods' camera service

**Reading** (`camera.state()`): `hos_oot_free_view` records camera zero's eye and target (the doubles at +96 and +120,
checked finite) each time the game builds that view, and `hos_oot_fov` records the angle, while a running mod holds
`state.read` or `camera.write` (`game_camera_watch`, set by `modrt_input_settle` when such a mod starts and cleared after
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

**Pause and the HUD**: no safe point is known yet. There is no debug pause or frame advance in the host (the frame-step
hook `hos_frame_step_buttons` is a pass-through stub), and the game's pause state is only inferred (`host/game/state.h`:
Link not updated for 250 ms in a map). The sites `frame.stepDivide` and `frame.globalStepDivide` scale the game's step
by `hos_frame_seconds_bits` and might hold the world still, but whether the game runs correctly with a zero step is
unverified. There is no HUD visibility flag either (`HOS_OPT_HUD_LAYOUT` only places the HUD). So `game.pause` is in the
API with its feature absent (`has("game.pause")` is false, the call throws `NotAvailableError`), and `longshot/ui`'s
`hideGameHud()` throws `NotAvailableError` until the host gives it a `native.hideGameHud`. Both have their shape and their
fake-game behaviour already (`new FakeGame({ pausable: true, hudHidable: true })`), so a photo mode written now works
when they arrive.

## What a game run has to confirm

- **The order**: that `f_804e48c0`'s loop head runs after the game has written the view for the frame and before the
  frame is drawn and culled (the free camera relies on it too, unproven by a comment), so an override has no frame of
  delay and culling follows it.
- **The record**: `camera.state()`'s position and target against the Debug tab's free camera start point, in play, in a
  cutscene and after a map change (null during the load).
- **The override** with `modapi/examples/photo-mode`: the view moves, the field of view changes, and the release gives the
  game's camera back at once; with the free camera on, the override wins and the free camera starts again after it.
- **Gate 5**: with no mod, both hooks are one load (a `measure` run against `main`).
- **A pause point**: the frame step sites with a zero step, or another hold, before `game.pause` gets its feature.
