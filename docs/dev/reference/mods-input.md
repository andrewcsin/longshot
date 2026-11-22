# Input: the controller's path, and the mods' input service

How the controller reaches the game in Longshot, where the engine already changes it, and what the script mods' input
service (`longshot/input`, spec 9.9) is built on. For contributors; mod authors want
[the input guide](../../../assets/modding/docs/input.md). The code is `host/nn_hid.c` (the game's reads), `host/game/pad.c` (the mods' side
of those reads), `host/modapi/input.c` (the API) and `host/modapi/services_input.c` (between the two).

Nothing here has been run in the game yet: it is read from Longshot's own code. What a game run has to confirm is
[at the end](#what-a-game-run-has-to-confirm).

## The game's reads

The game asks for the controller through `nn::hid::GetNpadStates` (FullKey, Handheld, JoyDual, JoyLeft and JoyRight all
go to one HLE, `npad_states` in `host/nn_hid.c`). Each state is 0x28 bytes: a sampling number, a button word, two sticks
(±32767 an axis, y up) and the attributes (connected only for npad No.1; the style is always FullKey).

**It is not read once a frame.** `npad_states` builds the state anew at every call (`read_input`), and the game calls it
from its main thread and from its job workers, in the middle of a frame (docs/dev/reference/control-bridge.md). Only the raw pads are cached,
for 2 ms (`pads_read`). So there is no one "frame's controller" in the game; there is every read.

`read_input` puts together, in this order (buttons ORed, each stick axis the largest deflection):

| Source | Where | Notes |
|---|---|---|
| Scripted input | `scripted_input`: `HOS_INPUT_SCRIPT`, `HOS_INPUT_LIVE`, `hos_hid_tap`, `hos_hid_stick`, the menu's drag | wall-clock times |
| The autoload | `hos_oot_autoload_input` | `hos_hid_tap`'s presses; held only while the Insert menu itself is open (`HOS_OPT_INSERT_MENU`), not while a mod window has the input |
| The control bridge | `hos_control_input` (`host/control.c`) | an exclusive input skips the player's devices |
| Ocarina notes | `oc_notes` | |
| The background gate | `game_in_front` | the player's devices only while the game is in front |
| Pads | `pads_read`: SDL (`host/pad_sdl.c`, its own thread every 4 ms) and XInput, through the player's bindings | |
| Keys | `bound_down` (`GetAsyncKeyState`; on Linux `hos_posix_keys`) | none while the Insert menu or a mod's window has the keyboard (`key()`, `rx_option(1)`) |
| Mouse | `mouse_stick`, or native mouse look (`host/mouse_native.c`) | |

Then, in `npad_states`: hold-to-toggle (`hold_toggle_apply`), the free camera and flight cheats (they take the sticks and
L/R), `hos_title_input` and `hos_frame_step_buttons` (both pass-through stubs in `host/mkw_glue.c` for this game), the
stick directions as pseudo-buttons (`stick_buttons`, bits 16 to 23), and the write into the game's buffer.

Button bits (`host/nn_hid.c`, the same order as `HOS_SW_*` in `gpu/vk/vk_api.h`): A 0, B 1, X 2, Y 3, LS 4, RS 5, L 6, R 7,
ZL 8, ZR 9, Plus 10, Minus 11, D-pad left 12, up 13, right 14, down 15. ZL and ZR are digital (an analog trigger counts past
64/255 on XInput, 8000 on SDL).

## Where the mods' service hangs off it

**One hook in the read**: `game_pad_hook(connected, &buttons, stick)` in `npad_states`, after the frame-step stub and
before `stick_buttons`. That is after every one of the player's own settings (bindings, hold-to-toggle, the cheats), so
what a mod sees is what the game would read, and what a mod changes is what the game reads. With no mod using input,
the hook is one relaxed load (`active` in `host/game/pad.c`) and returns.

The hook does three things (`host/game/pad.h`):

1. **Records** what the player holds, while a running mod holds `input.read` or `input.write` (`modrt_input_settle`, when
   a mod starts and after each reap): the last read, copied whole under a sequence count (one reader thread at a time
   writes it; the others skip that read; the acquire phase retries a torn copy, and keeps the last frame's when every try
   is torn). A mod's first frame may see no controller (the game has not read it since watching began).
2. **Replaces** it with what the mods' filters left, and clears the buttons an action consumes. These were set at the
   last acquire phase (`game_pad_set`), under another sequence count, and lapse 250 ms after they were set
   (`GAME_PAD_SET_LIVE_NS`), so if the acquire phase stops running the player's own read is back.
3. **Adds** timed presses: a button held until a time (`game_pad_press`, by `hos_now_ns`), so a press lasts its seconds
   however often or seldom the game reads. `host/modapi/input.c` keeps each mod's presses, and a stopped mod's are taken
   back (`game_pad_press_set`); when the last press ends, the hook is one load again.

When the last mod that used input stops, `modrt_input_settle` (after the reap, and in `on_update` with no mod left) gives
the game its own read back, stops recording, and gives the mouse back to the game's mouse look.

**The script side runs once a frame**, at the acquire phase after `update` (`host/modapi/loader.c` on_update calls
`modrt_input_frame`): it reads the last recorded state (once a frame, so `pad.state()` and the frame's work agree), fires
the actions' `pressed`/`released`, the pointer's `moved`, then runs the filters on a draft of the state and hands what
they leave to the hook. So **a filter adds up to one frame of delay** to the controller (what the game reads between two
acquire phases is what the filters made of the state at the first), and only while a filter is on. That is the price of
running script only in serial phases (spec 7.4): the hook itself, on the game's threads, never runs script.

A cancelled draft (`draft.cancel()`) gives the game nothing: every button up, the sticks at rest.

## Actions and keys

An action is a keybind setting of the mod's manifest (`settings`, `"type": "keybind"`): its key is the setting's value
(the key names the `Keybind` element gives: `F6`, `A`, `Num1`, `Space`; `host/game/pad.c` `game_pad_key_vk` maps them to
virtual keys), and its `pad` is a chord of `PadButton` names. `host/modapi/loader.c` `modrt_keybind_setting` reads it:
the value the player chose on the mod's page in the Mods tab (`host/modapi/settings.c`), else the setting's `default`,
with the manifest's `pad` beside it when the chosen value has no button. The key is read through
`hos_hid_key` in `host/nn_hid.c`, which is the game's own `key()`: never while the Insert menu or a mod's window has the
keyboard, never while the game is in the background. A mod never sees any other key. While the input is not the game's
(`modrt_game_input_taken`: option 1, or the game in the background) no action is held, and a key or chord still held
when the game has the input back is no press until it is let go (`host/modapi/input.c`, its `wait_up`): the key that
closed a mod's window (the renderer closes one by any key its mod binds, `gpu/vk/vk_modui.cpp`) would otherwise press
the action that opened it again.

The log says what holds each action as it is made (`mods: local/link-hud: action rupee_log on key F7 and pad L+R`,
`on key F7`, `on pad L+R`, or `on no key and no pad`) and its first press (`action rupee_log pressed, its first time (by
key F7)`), once an action: a run where a key "did nothing" shows whether the key reached the mod. When neither line
comes and the mod's listener should have run, look for `stopped after 3 faults in a minute` first: a stopped mod's
listeners, its actions' too, never run again.

An action needs `input.read` (it reads a key: spec 9.9 has actions need nothing, the reason in the reference), and a mod
has at most 16 (every mod together 64). Chord names are matched in any case (`"L+R"`).

`consume` clears the chord's buttons from what the game reads while the chord holds the action (not while only its key
does), from the next read after the frame that saw it held: the chord reaches the game for at most one frame first.

## Rumble

The game's vibration (`SendVibrationValue` and its kin) goes through `vibration_send` and `rumble_map` to `pad_sdl.c`'s
level (`hos_sdl_rumble`), which the pads' poll applies with the player's Vibration strength and mode. A mod's
`input.rumble` is `hos_sdl_rumble_mod(strength, ms)`: a level until a time, over the game's own (the same pattern as the
menu's rumble test), scaled by the player's strength in the same place. HD rumble pads play the game's HD values meanwhile:
a mod's rumble reaches their plain motors only.

## The mouse

The captured mouse's movement is `hos_mouse_take` (`host/display.c`: Raw Input on Windows, SDL's relative mode on Linux),
which the game's mouse look (`mouse_stick` in `host/nn_hid.c`, or `host/mouse_native.c`'s native look in the player
camera's update) takes on the game's threads. While a pointer capture applies (a mod with an open window or the camera
claim), `host/modapi/input.c` sets `game_pointer_hold(1)`: both takers then leave the motion alone (`mouse_stick` reads no
movement, the native look does not take it), and the acquire phase takes it for the capture's `moved`
(`modrt_game_pointer_take`). The flag is cleared when no capture applies, so the game's mouse look has every count back.

## The Insert menu

`rx_option(1)` is `menu_is_open() || modui_captures_input()` (`gpu/vk/vk_replay.cpp`): while it is set, no key reaches
the game (or a mod's action), and the pads are held back until released after the menu closes. The menu reads the
keyboard and the pads itself on the renderer's thread (`menu_tick`), never through the game's read, so no mod's filter can
operate the menu or answer a prompt (spec 9.9, 12.4): a filter changes the game's read only.

Option 1 holds the player's devices back, never the host's own presses (`hos_hid_tap`, which `npad_states` ORs in after
hold-to-toggle). What asks whether to press at all asks for the menu alone, `HOS_OPT_INSERT_MENU` (`menu_is_open()`): the
title skip (`host/oot_autoload.c`) waits while the Insert menu is open, and carries on with a mod window that has the
input (the mod inspector opened on the title, a fullscreen mod window), so the save still loads.

## What a game run has to confirm

- **Each piece once in play** (a mod from `assets/modding/examples/turbo-remap`): an action's key and chord fire `pressed` and
  `released`; `consume` keeps the chord from Link; a filter's remap (L+R to ZL) and a cancel reach Link; `input.press`
  holds a button for its seconds; `input.rumble` is felt, and the game's own rumble comes back after it.
- **The delay**: with a filter on, the controller is at most one frame late (a 60 fps run and a run above 60 fps, where
  the game reads more often than the acquire phase runs).
- **The job workers' reads**: the record and the replacement are made on whichever thread reads; that the sequence counts
  hold up (no torn state, no stuck button) needs a long run with a filter on (`tests/game_pad_test.c` checks them under
  threads, game-free).
- **A mod stopping** with a filter, a consuming action, a press and a pointer capture on: the controller and the mouse
  are the player's again at once.
- **Gate 5**: with no mod, `game_pad_hook` is one load (a `measure` run against `main`).
