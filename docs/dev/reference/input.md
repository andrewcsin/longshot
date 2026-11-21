# Input

The game sees one Pro Controller on Npad No. 1. [`host/nn_hid.c`](../../../host/nn_hid.c) builds it by merging every
source: SDL controllers, XInput, the keyboard and the mouse. Buttons map by position (the bottom face button is the
Switch's bottom one, B). The player's bindings come from the Insert menu's Controls page and are saved in
`longshot_options.ini` (`binds_load`). Player-facing controls are in [Settings](../../user/graphics-and-controls.md).

| Source | Code | Notes |
|---|---|---|
| SDL controllers | [`host/pad_sdl.c`](../../../host/pad_sdl.c) | SDL3, else SDL2, loaded at run time. Its own thread polls every 4 ms (on Linux, the window's thread). Also motion and rumble |
| XInput | `nn_hid.c` | Polled only while SDL has no controller open (`HOS_XINPUT=1` polls it always) |
| Switch 2 Pro Controller | [`host/pad_switch2.c`](../../../host/pad_switch2.c) | Windows, USB only. Read through WinUSB and given to SDL3 as a virtual gamepad (needs SDL3) |
| Steam Input | [`host/steam_pads.h`](../../../host/steam_pads.h) | Under Steam, Valve's pads are opened too; while Steam's stand-in pad is open they give only their motion. The Steam Deck's built-in controls stay ignored |
| Keyboard, captured mouse | `nn_hid.c`, [`host/mouse_native.c`](../../../host/mouse_native.c) | Only while the window has the focus. Mouse motion drives the right stick, or the camera directly with Mouse camera set to Native |

Controllers also count while the window is in the background when Controller in background is on
(`HOS_INPUT_BACKGROUND`).

## Vibration

The game sends a value per side: a low and a high band, an amplitude and a frequency each.
[`host/vibration.h`](../../../host/vibration.h) picks what plays each controller, and `host/pad_sdl.c` plays it:

| Vibration row | Plays |
|---|---|
| Auto (default) | Through RenHDrum, every pad it plays: a DualSense's voice coils (on a cable its own sound card, over Bluetooth HID report `0x36`), an Xbox One or Series pad's four motors, a Switch Pro Controller's or Joy-Con pair's HD rumble, a Steam Controller (2026)'s grips (HID report `0x88`, experimental in RenHDrum). Without RenHDrum, or what it needs: a Switch pad (and a Joy-Con alone, always) its own HD rumble, every other pad its two motors (`rumble_map` in `nn_hid.c`) |
| Basic | Every pad's motors |
| Off | Nothing |

DualSense HD Haptics (`dualsense_hd_haptics=`, on by default, `HOS_OPT_DS_HD_HAPTICS`) is RenHDrum's for a DualSense
it plays: its speaker taps (channel 1 of the cable's sound card, or Opus inside Bluetooth report `0x36`) and a held L2 or
R2 kicks back (`rh_ds_triggers`, effects blocks through SDL's `SendGamepadEffect` on the cable, inside `0x36` over
Bluetooth), the motors' heavy hits a little deeper. Off: the speaker at 0, the triggers released and Bluetooth's plain
`0x32`, as RenHDrum 0.4 played.

Vibration strength (`rumble_strength=`, 25 to 200 %) applies to every backend. RenHDrum
([`host/rumble_renhdrum.c`](../../../host/rumble_renhdrum.c), source in
[`third_party/renhdrum`](../../../third_party/renhdrum)) is loaded by full path from beside the game (`renhdrum.dll`,
`renhdrum.so` on Linux); without it, every pad keeps its motors or its own HD rumble. `python -I scripts/renhdrum.py
build` makes it; `nx2/build.py` copies it beside the game from `third_party/renhdrum/`.

## Sticks

1. The Stick dead zone applies to each stick as a pair, as a circle (`hos_filter_stick`).
2. (SDL controllers) An axis steers only once it has been seen at rest since the pad was opened: inside the dead zone, or pushed past its
   centre the other way (a worn stick). This stops a device whose axis reads held for good (a trigger mapped onto a
   stick, a second virtual pad) from moving Link or the camera. Rest is judged per axis, with a fixed orientation.
3. Camera inversion is applied after rest detection (SDL controllers; XInput pads get only the dead zone and
   inversion), to the output only. Inverting before it would let a settings change
   look like movement and permanently admit a phantom axis.

## The free pointer

While the Insert menu (or, on Windows, one of the game's own menus) is open, the mouse is released and the renderer
reads a pointer sample instead of the window system. [`host/display_pointer.h`](../../../host/display_pointer.h) holds
it: position and window size in physical pixels, held buttons, pending presses and wheel motion.

- The window thread publishes (`hos_pointer_publish`); the renderer consumes (`hos_pointer_take`). The lock is a short
  SRW lock (a pthread rwlock on Linux), and no window or SDL call runs while it is held.
- A take consumes presses and whole wheel notches once and keeps fractional notches. The first pending press keeps the
  position and size of its own event, so a later move or resize cannot move the click.
- Reset (focus loss, minimise, mouse capture) discards input but keeps the window size, which the renderer's
  drawable-size callback reads.
- Windows samples on its DPI-aware window thread; button messages publish their own client coordinates. The game's
  menus get a separate mailbox, so they never drain the Insert menu's input. The Insert menu has wheel priority.
- SDL (Linux, [`host/posix/display_sdl.c`](../../../host/posix/display_sdl.c)) queries window size, pixel size and the
  cursor on the main thread only. Coordinates are scaled to pixels before rounding down, so fractional and negative
  positions survive. A zero or invalid size accepts no input. Linux has no game-menu pointer.

The Insert menu works in swapchain coordinates, independent of the game's letterbox (`vk_menu_hit.h`).

## Input recordings

`HOS_INPUT_RECORD=<file>` writes down what the player's input does to the game, where it reaches it
([`host/input_movie.h`](../../../host/input_movie.h) the format and its logic, [`host/input_movie.c`](../../../host/input_movie.c)
the switches and the file):

- each read of controller No.1 (`npad_states`): the button word and the sticks after every source and filter (pads, keys,
  the mouse as a stick, the script, the bridge, the toggles, the menus' filters), and the flight and free camera cheats'
  inputs;
- each motion read (`GetSixAxisSensorStates`): the gyroscope's readings the game is handed;
- each player camera update (`hos_mouse_camera`, `host/mouse_native.c`): whether the native mouse camera was on, whether
  the camera was free, whether a stick turned it, and the mouse's turn in degrees;
- the mouse in the game's menus (`host/oot_menu.c`, Windows): the focus changes and Items page choices it makes by
  calling the game (its clicks and scrolls are the controller's). A replay hands a focus only to one of the screen's
  buttons then, and an item only when it is one of Key Items'; any other is counted as not met.

`HOS_INPUT_PLAY=<file>` gives it all back in place of the player's devices, the script, the bridge and the mouse until the
recording ends; then the input is the player's again.

```
HOS_INPUT_RECORD=run.jsonl HOS_REALTIME_STEP=0 HOS_FIXED_TIME=1767225600 ./longshot      # play, then quit
HOS_INPUT_PLAY=run.jsonl   HOS_REALTIME_STEP=0 HOS_FIXED_TIME=1767225600 ./longshot      # the same input again
```

- **Frames.** `f` is the game frame, by the game clock, in every line. The game reads the controller twice in most
  frames, from its jobs, while Link updates on another worker, so a frame has one pad: recording, its first read takes
  the input and its later reads get the same; a replay gives every read of a frame that frame's pad. The reads each frame
  had are written down (`frames` lines), and a replay counts the frames whose count differs. So a recorded run is not
  quite an unrecorded one: a frame's later reads skip the merge, and the script, the hold toggles and `HOS_INPUT_LIVE`'s
  file move on once a frame instead of at every read.
- **Frame 0** is the frame after Link's first update, so a load that takes more or fewer frames does not move the input.
  `HOS_INPUT_FROM=boot` starts at the game's first read instead (two runs of one nightly took 768 and 551 frames to load).
- **Fingerprints.** After each of Link's updates the recording notes his position when it moved (`mark`), and at each
  camera update its state block (`view`: 14 words from `+0x178`) and inputs (`in`: 13 words from `+0x45c` of the object
  at `0x84c9ede0`). A replay holds each update to them exactly, by its frame and its call within the frame (`i`), so
  one more or one fewer camera update, motion read or Link update in a frame (the jobs' race) leaves the frames after it
  alone. It logs the first that differs, and ends with `input:
  playback over at frame N of N: ...`. `HOS_INPUT_RECORD` beside `HOS_INPUT_PLAY` records the replay's own fingerprints,
  to another file: one that is the file played (its name, another spelling of it or a link to it) is refused, so the
  recording is kept, and the replay goes on unrecorded.
- **`HOS_INPUT_SNAP=1`.** Where a replay leaves a fingerprint, the camera's block is written back and Link is moved to the
  mark through the game's own move of his character controller (`OneShotPhysicsCctChangePosition`, as Mark and Return
  do), each counted. Velocities, other actors and timers stay the replay's own: a snapped replay follows a route, it
  doesn't prove the run.
- **An exact replay** needs the same game: the 60 cap with Per frame (`HOS_REALTIME_STEP=0`), `HOS_FIXED_TIME`, the same
  save, settings and build. The game's jobs and loads still run at the PC's pace, so a replay can leave the recording
  where the game itself does not run the same twice; the fingerprints say where.
- **Format:** ls-input-recording/1, the JSON lines of mooki's [ls-workbench](https://github.com/mooki000/ls-workbench)
  (`play/pilot/inputlog.py`): a header, then one object a line with its frame `f` and `cmd` (`pad`, `cam`, `gyro`,
  `motion`, `focus`, `itemkey`, `frames`, `view`, `mark`). A replay passes over that format's bridge commands (`press`,
  `stick`, `sequence`, `live`), and refuses a file with a NaN or an infinity in it. A recording is made from the game: it
  stays on the PC.
- **Without the switches** every hook returns after one load of the run's mode, decided once: nothing is locked, read
  from the game or copied for a recording.

## Switches

| Switch | Effect |
|---|---|
| `HOS_NO_SDL=1` | No SDL controllers, XInput only |
| `HOS_XINPUT=1` | Poll XInput as well as SDL |
| `HOS_SWITCH2=0` | Leave a Switch 2 Pro Controller to a bridge program |
| `HOS_INPUT_BACKGROUND` | Controllers count in the background (1) or never (0), over the menu |
| `HOS_RUMBLE_BACKEND` | `renhdrum`: also a Joy-Con alone, and a DualSense whose connection SDL can't tell, through RenHDrum; `motors`: every pad's motors; `hd`: no RenHDrum (a Switch pad its own HD rumble) |
| `HOS_MOUSE_NATIVE`, `HOS_MOUSE_SENS`, `HOS_MOUSE_INVERT_X`, `HOS_MOUSE_INVERT_Y` | Mouse camera settings over the menu |

Scripted input for test runs (`HOS_INPUT_SCRIPT`, `HOS_INPUT_LIVE`) is in [developing](../developing.md#scripted-input). The full list is in
[`switches.def`](../../../gpu/vk/switches.def).

## Checks

| Check | Covers |
|---|---|
| `tests/test_stick_rest.py`, `tests/test_stick_inversion_rest.py`, `tests/test_stick_dead_zone.py` | Rest detection, inversion and dead zones |
| `tests/test_display_pointer.py` | Pointer sampling and consumption on both hosts, DPI ratios, concurrent samples |
| `tests/test_menu_hit.py`, `tests/test_game_menu_mouse_buttons.py` | Menu hit regions and the game-menu mailbox |
| `tests/test_steam_pads.py` | Steam's ignore list |
| `tests/test_input_movie.py` | Input recordings: the format, the recorder, playback, the frame alignment and the drift reports |

None of these needs a controller; check a physical device in the game.
