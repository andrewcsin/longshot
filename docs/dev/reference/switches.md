# Switches

A switch is an environment variable the game reads: `RX_` names in the renderer, `HOS_` names in the host runtime, and a
few `LONGSHOT_` names. Every one has a row in [`gpu/vk/switches.def`](../../../gpu/vk/switches.def), which says what the game
does with it unset and what setting it does. That file is the full reference; this page explains how switches are read and
lists the ones developers use.

Build switches (read by `longshot-builder`, not the game) are in [the build](build.md#build-switches). Profiling
switches are in [profiling](profiling.md). When to add a switch and how to choose its default is in
[standards](../standards.md#switches).

## How the game reads them

At start the game takes switches from, in order:

1. **The environment.** A name already set when the game starts wins.
2. **One switches file.** An explicit `HOS_ENV_FILE` selects that file alone. Otherwise the game reads
   `<profile>/longshot_env.txt` when present, falling back to `config/longshot_env.txt` in an organized build or
   `longshot_env.txt` at the root of an older build when the profile has no file or the game starts without a profile. An empty profile file overrides the build file.
   The log identifies lines skipped because the environment already set their values.

Settings from the Insert menu live in the profile's [`settings.ini`](#the-options-file). A `player` switch that
stands in for a menu row overrides it for that run only; the options file keeps the player's own value.

### longshot_env.txt

- One `NAME=VALUE` a line. `#` starts a note, on a line of its own or after a value and a space. A UTF-8 BOM is fine.
- Players pass this file around, so it only takes the game's own names (`RX_`, `HOS_`, `LONGSHOT_`, `EDEN_`, `NVN_`,
  `SDL_`) and **no paths**. Left out:
  - any value with a `/`, `\`, drive letter or `~`;
  - switches ending in `_FILE` or `_DIR`, and those that write files or press buttons on a timer (`HOS_INPUT_SCRIPT`,
    `HOS_INPUT_LIVE`, `RX_VK_MENU_SCRIPT`, `RX_VK_SHOTS`, `RX_VK_DUMP`, `HOS_CRASH_TEST` and others: `env_line_allowed`
    in `host/hos_main.c`);
  - `HOS_ENV_FILE`, `HOS_CONTROL_PEER_SID` and SDL's library overrides.

  The one path it takes is `RX_VK_DLSS_DIR`'s, a folder on this PC (not a network share).
- The file `HOS_ENV_FILE` names has none of these limits: use it for a scripted or A/B run, so the player's file stays as
  it is. Its settings come from the run's own profile (`LONGSHOT_PROFILE`'s `settings.ini`), the only place the game
  reads them from.
- Lines left out are logged as `env: longshot_env.txt: <name> left out (...)`.

### On and off

An on/off switch is **off** when it is unset, empty, `0`, `false`, `off` or `no` (any case), and on for anything else
(`env_on` in `gpu/vk/compat/longshot_env.h`; `build_compile::options::on` in the builder). A switch that is on by default (`HOS_AUDIO=0`,
`HOS_VCORES=0`) is turned off by the same words (`env_on_or`). Some older `gpu/vk` switches are still read as numbers, where
only `0` is off. A switch that takes a number or a list reads its value as its row says.

### What the log says

- `vk: switches set (n): NAME=value (kind), ...` lists every switch the run set. A set `RX_` or `HOS_` name that is no
  switch (misspelt, from another build) gets a line of its own, and a removed one says what replaced it.
- `vk: policy:` lines show the hardware rules and mark with `*` any value a switch set ([architecture](architecture.md)).

## The switch table

Each row of `gpu/vk/switches.def` is `SW(name, kind, type, "unset", "set")`, sorted by name; a removed switch is
`GONE(name, "YYYY-MM-DD", "what a run that still sets it gets")`. The kinds (`gpu/vk/switches.h`):

| Kind | Meaning |
|---|---|
| `diag` | Logging, statistics, dumps, self-checks, fault injection: nothing changes unless set |
| `tune` | A number with one built-in default for every PC |
| `kill` | Turns off (or back to an older way) something that is on for everyone |
| `attempt` | Turns on something off for everyone: an experiment nobody ships |
| `hw` | Unset, it follows the PC (GPU vendor or driver, VRAM, CPU count, OS) |
| `player` | A setting the player has (Insert menu, options file), or one the launcher or `longshot-builder` sets |

The comment where a switch is read says how it works in detail.

## Adding or removing a switch

The rules (when, which default, when to remove) are in [standards](../standards.md#switches). The mechanics:

1. **Add a row** to `switches.def` for every new `RX_`, `HOS_` or `LONGSHOT_` name the game reads, sorted by name, with
   its kind. A default that depends on the PC is read in [device policy](architecture.md#device-policy).
2. **To remove one**, delete its reads and turn its row into `GONE(...)`.

`tests/test_switch_table.py` fails on a name read without a row, a row nothing reads, and a removed name still read.

**Switches the shader translator reads** are part of the program cache's stamp (`translator_stamp` in
`gpu/vk/vk_shader.cpp`; `tests/test_program_stamp_knobs.py`), so changing one translates every program again. The stamp
also covers the translator's sources (`builder/crates/build-compile/src/generated/shader_stamp.rs`:
`gpu/vk/{eden,sirit,compat}/`, `vk_shader.cpp`, `vk_bank.cpp`, `vk_state.h`, C and C++ by their tokens). A code change there makes every player translate every program at their next start, so code
the translator doesn't read belongs elsewhere.

## The options file

`longshot_options.ini`'s lines hold the Insert menu's settings. They live in the profile the game plays, with its saves
(`host/options_path.c`):

1. the profile's `settings.ini` (`LONGSHOT_PROFILE`, [profiles](profiles.md));
2. without a profile (a developer's game folder), `longshot_options.ini` beside the game.

No switch and no command line names another file: a scripted or test run plays a profile of its own, with the settings
it wants in its `settings.ini` (`scripts/longshot_bridge.py` `start_session(options=...)`).

The log's `options: the settings file is <path>` says which. Only `compile_shaders=`, the build's choice, stays in the game
folder's own file, where `longshot-builder --compile-shaders` writes it.

`gpu/vk/vk_menu.cpp` (`save`) writes the whole file at every change:

- Each row as `<key>=<number>`: its module's row's own `.key` (`frame_generation=2`, `invert_camera_x=1`;
  [the Insert menu](architecture.md#the-insert-menu)). Output resolution is `output_res=<width>x<height>`.
  `tests/test_menu_ini_keys.py` keeps the keys players' files hold.
- On/off rows are `0` and `1`. A value outside a row's range is clamped when read.
- Also `options_version=6`, `memory_budget=`, device choices by ID (`gpu_device_id=`, `audio_output_device_id=`,
  `microphone_device=`, `fullscreen_monitor_id=`), and the controls (`pad_<button>`, `key_<button>`, `toggle_<button>`;
  the settings page's [Controls](../../user/graphics-and-controls.md#controls)).

Keys whose numbers are not obvious from the row:

| Key | Values |
|---|---|
| `grass_distance` | The short decorative blades' reach: 0 Game's (default; radius 22 m, blades thinned from 12 m to about 20 m), 1 2x, 2 3x, 3 4x. The radius and both fades extend by that factor at once. It does not change the large-scale simulated turf, whose separate **Simulated turf** page uses adaptive record lists (`gpu/vk/vk_draw.cpp` `grass_reach`; `RX_VK_GRASS_DISTANCE` overrides the row) |
| `hud_layout` | HUD layout. 0 Screen's edges (default), 1 Middle 16:9, 2 Custom. Read at each present (`game/hos_wide_ui.c`). `HOS_WIDE_UI` overrides it |
| `hud_health_x/y/scale`, `hud_buttons_x/y/scale`, `hud_minimap_x/y/scale` | Custom HUD placement, with horizontal and vertical offsets in percent of the picture and scale in percent of the usual size |
| `key_toggle_hud`, `pad_toggle_hud` | Session HUD shortcut, unbound by default. Uses the Controls page's normal binding format |
| `walk_mode` | 0 Hold, 1 Toggle |
| `keyboard` | The Controls page's Keyboard row (`HOS_OPT_KEYBOARD`, `host/nn_hid.c` `keyboard_counts`): 1 On (the default: the keyboard's controls and the menu's keys count beside a controller), 0 Auto (they count only while no controller is connected, so Steam Input's Desktop layout on a Steam Deck in Desktop Mode does not double them), 2 Off. With no controller connected the open menu keeps the keyboard whatever the row says, so Off can still be undone without a mouse. Mouse buttons stay independent |
| `dlss5_detail`, `dlss5_colour`, `dlss5_intensity`, `dlss5_local_structure`, `dlss5_local_tone`, `dlss5_skin` | The DLSS 5 rows that show 0 to 2, in hundredths (`154` is 1.54); `dlss5_skin=-100` follows the local structure. `dlss5_highlight` is in tenths (`20` is 2.0x), `dlss5_resolution` a percent of the picture, `dlss5_style` 0 Standard, 1 Natural, 2 Cinematic, `dlss5_strengths` 0 As in OptiScaler, 1 Model defaults, 2 Applied |
| `threaded_rendering` | The Debug tab's Threaded rendering row (`gpu/vk/threaded_rendering.h`): 0 Auto (default), 1 On (`RX_VK_ASYNC=1` and `RX_VK_RECORDER=thread`), 2 Off. Auto goes by the physical cores the process may run on (`usable_cores` in `gpu/vk/vk_progcache.cpp`): 4 or more cores, the render thread and the recorder thread, as On; fewer, Off. Where only buffer-pool mirrors are absent (integrated GPUs where `!f.discrete()`, or `RX_VK_MIRROR=0`), Auto keeps the render thread off and runs the recorder thread alone with 6 or more physical cores (`kAutoRecorderOnlyCores`), and Off with fewer. Auto is also Off, whatever the cores, where the mode is not safe on the run (the capture off, `RX_VK_LOW_SPEC`, a frame dump, a benchmark replay). `threaded::kAutoEnabled` turned off makes Auto Off on every PC |

A new row on the Graphics, Audio, Gameplay, Controls or NFC tab needs its line in the settings table of
[docs/user/graphics-and-controls.md](../../user/graphics-and-controls.md#every-setting), in the menu's order
(`tests/test_settings_table.py`; the website builds its settings page from that table). Saved keys are names, independent of the option IDs in `gpu/vk/vk_api.h`, so
renumbering an option doesn't break a player's file.

## Switches developers use

The switches players are pointed to (`RX_VK_ASTC_RGBA8`, `RX_VK_MESH_NOCULL` on the Steam Deck, `HOS_DAV1D_THREADS`,
`HOS_OOT_CHEATS`) are explained on the player pages that need them
([advanced setup](../../user/advanced.md#switches-longshot_envtxt), [common problems](../../user/common-issues.md)).
Scripted input, screenshots, frame dumps and crash switches are in [developing](../developing.md#run-the-game-for-a-test).
Upscaler switches are in [upscalers](upscalers.md#switches).

### Game-free checks

| Switch | What it does |
|---|---|
| `LONGSHOT_CHECK_CACHE=<folder>\|0` | Where `tests/run_all.py` keeps compiled checks, shared across worktrees. Unset: `%LOCALAPPDATA%\Longshot\check-cache` on Windows when available, else `$XDG_CACHE_HOME/longshot-checks` or `~/.cache/longshot-checks`. Set a folder to move it, or `0` to turn it off. |

### Switches for test runs

| Switch | What it does |
|---|---|
| `HOS_HEADLESS=1` | No window: the renderer draws offscreen |
| `HOS_WINDOW_SIZE=<w>x<h>` | Window size (1280x720) |
| `HOS_WINDOW_NOACTIVATE=1` | The window opens behind the others without taking focus (Windows) |
| `LONGSHOT_BUILD_NAME=<text>` | Shown under the version at the menu's top right (F1) and on the start-up screen, so a screenshot says which change it was. `dev.py queue run --desc` sets it for a game run (default: the job's name) |
| `HOS_AUDIO=0` | Open no sound device (the mixer still runs). `HOS_AUDIO_MUTE=1` opens it at volume 0 |
| `HOS_CONTROL=<socket>` | Start the [control bridge](control-bridge.md) |
| `HOS_ENV_FILE=<path>` | A test's own switches file (its settings: its own profile's `settings.ini`) |
| `HOS_SKIP_OPENING=1` | Skip the new-game opening |
| `LONGSHOT_BUILDER_CHANNEL=<read>,<write>` | Set by longshot-builder's play: the descriptors (Windows: handle values) of the two pipes to the builder that started the game, which only that process has. The game opens them (host/builder_channel.c), makes them non-inheritable and takes the variable out of its environment ([the game's channel to its builder](build.md#the-games-channel-to-its-builder)). Environment only: `longshot_env.txt` cannot set it |
| `LONGSHOT_DEV_MODS=<folders>` | Set by `longshot-builder mod run`: mod folders linked in for this run beside the profile's mods, joined by the OS's path separator (`:` on Linux, `;` on Windows). The builder only passes it on; the Mod API's game side reads it ([the mod command](build.md#the-mod-command)). Environment only |
| `LONGSHOT_PROFILE=<folder>` | Play that [profile](profiles.md) (longshot-builder's play sets it, and so does `longshot_bridge.start_session` for a developer's run): the run keeps its saves in its `saves/` and its settings in its `settings.ini`, and starts on its `profile.json`'s `start_slot`. The one place of the three: no switch and no `--user` names another. A profile folder the game cannot write in is the builder's to say before the game starts ([an unusable profile folder](profiles.md#an-unusable-profile-folder)). Environment only (`longshot_env.txt` cannot name a folder). The game says it can (`longshot-builder info`'s `capabilities.game` lists `profile`) |
| `LONGSHOT_SAFE_START=1` | Set by `longshot-builder play --safe-start` for that play. The builder only passes it on; the Mod API's game side is to read it (no mod starts, and the Mods tab says why): this release's game does not read it yet. Environment only |
| `LONGSHOT_SHADER_CACHE=<folder>` | Keep the shader and pipeline caches (the prepared programs, the pipeline cache and its play files, the pipeline notes, the preparation's record, the driver's faults) in that folder instead of the game folder's `cache/`. longshot-builder sets it for the game it plays and for its shader preparation: `<the builder's cache>/shaders/<translator stamp>/<driver>/`, shared by every build of that translator on this driver ([where things are](build.md#where-things-are)). A whole path, made when missing. Environment only (`longshot_env.txt` cannot name a folder) |
| `HOS_START_SLOT` | Not a switch to set: the game sets it at the start from the profile's `start_slot`, for its own side (the Mod API's Skip title mod presses through to it), and takes away one the environment brought. A run that starts on a slot plays a profile whose `profile.json` names it |
| `HOS_OOT_CHEATS=1` | The Debug tab's tools (flight, free camera, teleport, inventory) |
| `HOS_FIXED_TIME=<POSIX seconds>` | The game's clock starts there, so runs compare |
| `HOS_LANGUAGE=<code>` | The game's language for this run |
| `HOS_DISPLAY_MODES=<w>x<h>,...` | Pretend the screen has these modes, to check the size rows for a screen you lack |
| `HOS_NO_SDL=1` | No SDL controller thread: no SDL pads |
| `HOS_TRACE=1` | Log every Horizon call (as `--trace`) |
| `HOS_FS_TRACE=1` | File opens and writable changes in call order: create, write offset/size/result, resize, delete, rename and close; save Commit counts, open writers, result and milliseconds |
| `HOS_TEST_ALLOC_REFUSE=<label text>` | Refuse host allocations whose label contains the text, to see what a player sees at the commit limit |
| `RX_VK_UI_GAME_FONT=0` | The menu, counter and start-up screen in the included Libertinus, even where the game's files have its own fonts |
| `RX_VK_UI_PROMPTS=pad\|keys` | The menu's button prompts for a controller or the keyboard, whatever was used last (screenshots) |
| `RX_VK_ACQUIRE_AHEAD=0/1` | Acquire ahead, for an A/B: the presenter thread asks for the window's next image right after each present instead of the render thread at the next one. On by default with every driver; `0` off (#1458's order, each image asked for at its present). `1` also logs `vk: the window's image (600 presents)`. It acts only where there is a window (not with `HOS_HEADLESS=1`), and not under frame generation or V-Sync On ([threads](threads.md#the-presenter-thread)) |
| `RX_VK_INDEX8_RAW=0` or `1` | On MoltenVK, a restart-off 8-bit indexed draw draws vertex 255 where an index is 0xFF, as NVN does: its indices are widened zero-extended by LS at the draw and bound as `VK_INDEX_TYPE_UINT16` (`widen8.h`). On by default |
| `RX_VK_INDEX8_SIZE=0` or `1` | On MoltenVK, a direct draw's 8-bit indices are bound with their own size (`VK_KHR_maintenance5`), so MoltenVK widens only those. On for MoltenVK's driver |

### Settings for one run

These override a menu row for the run only (kind `player`).

| Switch | Menu row |
|---|---|
| `HOS_FULLSCREEN=0/1` | Fullscreen |
| `HOS_OUTPUT_RES=<w>x<h>`, `HOS_ASPECT=<ratio>`, `HOS_HANDHELD=1` | Output resolution, Aspect ratio, handheld profile |
| `HOS_DYNRES=0/1`, `HOS_REALTIME_STEP=0/1`, `HOS_TEXT_SPEED=0..3` | Resolution (Auto), Game speed, Text speed |
| `HOS_FPS_MAX=<30, 45 or 61..1000>` | Game frame rate cap |
| `HOS_WIDE_UI=0/1` | HUD layout on a screen that is not 16:9 |
| `HOS_PAD_SPEAKER_VOLUME=<0-200>`, `HOS_PAD_SPEAKER_HEADPHONE_MODE=<0-2>`, `HOS_PAD_SPEAKER_<CLASS>=<0-2>` | Controller speaker: Speaker volume, Headphones on the controller (0 Off, 1 Controller sounds, 2 All sound), a kind of sound's row (`NAVI_VOICE`, `NAVI_SOUND`, `TARGET`, `OCARINA`, `PICKUP`, `ITEM`, `FAIRY`, `UI`, `AGONY`, `LOW_HEALTH`, `FISHING`, `BOTTLE`: 0 Off, 1 Controller only, 2 Controller + TV) |
| `RX_VK_DEVICE=<n>` | GPU device (the index of `vk: device <n>` in the log) |
| `RX_VK_FIFO=1`, `RX_VK_IMMEDIATE=1` | V-Sync on, off |
| `RX_VK_PACE=0/1`, `RX_VK_UPSCALE=0..2` | Frame pacing, upscaling filter |
| `RX_VK_DLSS=0/1/2`, `RX_VK_FSR4=0/1/2`, `RX_VK_XESS=0/1/2`, `RX_VK_FSR=0/1` | Upscaler: `0` never, `1` the upscaler, `2` its native AA |
| `RX_VK_FSR4_MODEL=auto\|lite` | The FSR 4 network for one run: Auto lets AMD pick, Lite forces the INT8 Lite provider |
| `RX_VK_FSR4_STANDIN=0` | No FSR 4 on a GPU AMD's library lists no FSR 4 model for (by default the INT8 Lite provider stands in there) |
| `RX_VK_FRAMEGEN=0`, `RX_VK_FRAMEGEN_MULT=2..8`, `RX_VK_DLSS_FG=0/1`, `RX_VK_FSR_FG=0/1`, `RX_VK_DLSSG=0` | Frame generation (`RX_VK_FRAMEGEN=0` keeps it off whatever the menu says; `RX_VK_DLSSG=0` keeps DLSS FG on NGX in a build with NVIDIA Streamline: [upscalers](upscalers.md#dlss-fg-through-streamline)) |
| `RX_VK_ASYNC=0/1`, `RX_VK_RECORDER=sync\|defer\|thread` | Threaded rendering: the render thread, the recorder (the parallel replay is gone: [threads.md](threads.md)) |
| `RX_VK_COMPILE_SHADERS=most\|all` | Compile shaders |
| `RX_VK_NO_INTEL_SERIAL=1/0` | Intel shader compiles: Side by side, One at a time ([below](#intels-compiler-on-windows)) |
| `RX_VK_ASTC_RGBA8=1` | ASTC as RGBA8 (Debug tab): ASTC textures decoded to RGBA8 instead of BC, which takes much more memory |

### The controller speaker

`host/pad_speaker.c`, `host/audio_source.c` (the Controller speaker page; its rows' own switches are under the next
heading).

| Switch | What it does |
|---|---|
| `HOS_PAD_SPEAKER=0` or `1` | `0` never opens a DualSense's audio endpoint (the pad keeps its sound); `1` opens it even with every kind of sound Off. `HOS_PAD_SPEAKER_TEST=1`: a tone on the pad when it opens |
| `HOS_AUDIO_SOURCE=0`, `HOS_AUDIO_SOURCE_TRACE=1` | No sound classed (nothing read from the game's sound archives: every sound stays on the TV), or each classed sound logged as it plays, `audio: voice N plays <checksum>: <class>` |
| `HOS_PAD_SPEAKER_GAIN=<0-7>`, `HOS_PAD_SPEAKER_PATH=<0-3>`, `HOS_PAD_SPEAKER_BUFFER_MS=<5-100>` | The pad's preamp gain (4), its output path for the speaker (3, the speaker alone; 2 speaker and jack; 0 the jack), the buffer before the sync (20 ms). While RenHDrum plays the pad on its cable, the game's sounds are added to its stream's first two channels (HD Haptics' taps on the second kept) and the speaker is opened and given back by RenHDrum's speaker block alone (`rh_usb_speaker`, with HD Haptics off too), at this gain while they play there; the path is then RenHDrum's (3) |
| `HOS_PAD_SPEAKER_HPF=0`, `HOS_PAD_SPEAKER_LIMITER=0`, `HOS_PAD_SPEAKER_LOW_LATENCY=0` | Each of the speaker's sound fixes turned back for a run: the bass kept, the earlier sample-by-sample curve, the earlier 40 ms buffer |
| `HOS_PAD_SPEAKER_TV_DELAY=0`, `HOS_PAD_SPEAKER_OCARINA_RUMBLE=<0-100>` | A Controller sync below 0 never holds the TV back (`host/nn_audio.c`); the vibration's strength while an ocarina sound plays on the speaker, in percent (50; 100 as it is) |
| `HOS_PAD_SPEAKER_HEADPHONES=0` or `1` | Headphones out of or in the pad's jack for a run, over what its input report says (`hos_sdl_pad_headphones`): for a pad or bridge that does not say |

On a cabled DualSense whose vibration plays its voice coils (`host/rumble_renhdrum.c`), the speaker's two channels ride on
the vibration's stream (`hos_pad_speaker_fill`); otherwise the speaker opens its own, the voice coils' channels silent.

### GPU debugging

| Switch | What it does |
|---|---|
| `RX_VK_VALIDATION=1` | The Khronos validation layer |
| `RX_VK_CHECKPOINTS=0` | No NVIDIA draw checkpoints (on by default: after a lost device they name the draw) |
| `RX_VK_FAULT_INFO=1` | At a device loss, also query the driver's fault info |
| `RX_VK_GPU_HANG_SEC=<s>` | GPU work that finishes nothing for this long (30) is a hang that ends the game; `0` only logs |
| `RX_VK_HANG_DUMP=<file>` | Every thread's stack to the file once no frame was shown for `RX_VK_HANG_SEC` seconds |
| `RX_VK_NOOPT=1` | Build pipelines without the driver's optimizer |
| `RX_VK_SKIP_PROG=<prefix>,...` | Leave out draws of these programs (`-`: none) |
| `RX_VK_SKIP_CODE=<prefix>,...` | Leave out draws of programs with a stage whose native code key (the log's "its code:") starts with a prefix. For a task + mesh program, its models go with it: to get past a hang in a culling task shader, `RX_VK_MESH_NOCULL` ([below](#mesh-shaders)) keeps them |
| `RX_VK_NAN_GUARD=0` | No NaN guard on float colour outputs |

### Shaders and pipelines

| Switch | What it does |
|---|---|
| `RX_VK_PRECOMPILE=0/1` | The shader preparation before the title (on in release builds, off in development builds) |
| `RX_VK_NO_PROGRAM_CACHE=1` | Neither read nor write `longshot_programs.bin` and the pipeline notes |
| `RX_VK_PCACHE_LOAD=0/1` | Never read or save the pipeline cache file (nor AMD FSR 4's own, `cache/longshot_fsr4_pipelines.bin`), or always read it |
| `RX_VK_LOAD=create\|start` | Load programs when the game makes them, or every listed one before the title |
| `RX_VK_PIPE_SKIP=0/1/2` | `1` (default): a draw waits for its translation; a pending pipeline is skipped only for draws that write no memory. `0` always waits for the pipeline too; `2` brings back the old skip of untranslated draws on persistent targets |
| `RX_VK_QUICK_MS=<ms>\|required` | Temporary unoptimized pipelines while the full one builds: `<ms>` a frame per recording thread, or `required` (default) only for draws that must wait (`0`: none) |
| `RX_VK_TRANSLATE_WAIT_MS=<ms>` | Bound the wait for translating shaders, then leave their draws out (off by default) |
| `RX_VK_DRIVER_FAULTS=0/2` | Ask the driver again for programs it faulted on (`0`), or build one at a time on every driver (`2`) |
| `RX_VK_PROGRAM_CACHE_ZSTD=1` | Keep translated programs zstd-compressed in `longshot_programs.zst.bin`, a file of its own: `longshot_programs.bin` is left alone, and the first run translates every program again. Its records are only read whole, so programs load before the title (`RX_VK_LOAD=start`'s way, `load_default.h`) |
| `LONGSHOT_SHADER_STORE=<folder>\|0` | Where the shader store keeps the programs' SPIR-V once for every game folder (`spirv.pack`, `spirv.idx`, `spirv.lock`; [architecture](architecture.md)). Unset: `%LOCALAPPDATA%\Longshot\shaders`, on Linux `$XDG_CACHE_HOME/longshot/shaders` (else `~/.cache/longshot/shaders`). `0`: none, each record keeps its SPIR-V as before. A cache written for another store starts over at the next start; one whose store did not open this run (a file held by another program) is kept for the next. With the variable unset, a direct start tries the store named in `longshot_shader_store_ref.txt` when the record matches the primary program cache. If the recorded custom store is unavailable within 750 ms, the game preserves the primary cache and uses a separate writable fallback with the standard store, or with inline SPIR-V if it cannot open the standard store. A missing standard store is recreated. Kept for the game `longshot-builder` and the launcher start (`build_driver::shaders::game_env`: the preparation at the build, the launcher's Play), so it is set where the build runs too. Not with `RX_VK_PROGRAM_CACHE_ZSTD` |
| `LONGSHOT_PREVIOUS_SHADER_STORE=<former path>` | Builder migration hint for a custom SPIR-V store moved before upgrading. Use the exact original path spelling alongside the current `LONGSHOT_SHADER_STORE`. The builder verifies the old cache's GPU/driver hash and the current store's pack and index. The old path is used only to reconstruct the key. After a successful preparation the hint can be removed. |

#### Intel's compiler on Windows

Intel's Windows compiler is entered by one thread at a time (`IntelDriverGate`, `vk_internal.h`): it faulted with two
in it. A draw that only asks whether its pipeline is ready never waits behind a worker's compile there: the answer is
"not yet", even for a pipeline already in a cache, and the draw is left out until a worker has made it. The log counts
these (`vk: asked cold: Intel's gate busy`, the first 8, then at each power of two).

The Debug tab's Intel shader compiles row lifts the gate after a restart: Auto (default) is side by side on the Arc
B-series (PCI device `0xE2xx`) with driver 101.9154 or newer, one at a time on every other Intel GPU
(`intel_compiles.h`). `RX_VK_NO_INTEL_SERIAL=1` is side by side for a run, `=0` one at a time.

The shader preparation (the launcher's Prepare shaders, and the start-up screen) goes further on Auto: from driver
101.9175 its graphics pipelines and shader modules go side by side on every Intel GPU (`IntelPrepareLane`,
`intel_prepare_side_by_side_chosen`), while its compute pipelines and everything play builds keep the row's choice. One
at a time, the preparation took hours on an Arc A730M and a Core Ultra's Arc iGPU (#1706, #2011). The fault the gate was
put in for was the pipeline cache's data fetched beside builds (#252), which `pcache_fetch_lock` keeps apart by itself.
Side by side there, the threads that build pipelines are held to the free memory, 768 MB each past 4 GB
(`intel_prepare_workers`): 16 on a 16 GB A730M ran into the commit limit (#1717). The log says it once a step
(`vk: preparation (...): Intel's compiler takes the graphics pipelines side by side on N threads of M`). One at a time
on the row, or `RX_VK_NO_INTEL_SERIAL=0`, keeps the preparation one at a time too.

### Mesh shaders

| Switch | What it does |
|---|---|
| `RX_VK_MESH_SHADERS=native\|compute` | The GPU's own mesh shaders, or the compute fallback, for every draw (Automatic otherwise) |
| `RX_VK_FORCE_MESH_FALLBACK=1` | The compute fallback on a GPU that has mesh shaders |
| `RX_VK_TASK_MESH_FALLBACK=0/1` | Task + mesh draws through the fallback (on by default for AMD Navi 21-23 on Windows) |
| `RX_VK_MESH_NOCULL=<prefix>,...` | Turn off culling in these task shaders, so every meshlet is drawn |

Changing any `RX_VK_MESH*` switch translates every program again.

Whether the driver offers mesh shaders is a separate question from whether this run uses them (`RX_VK_MESH_SHADERS`
above): the device line (`vk: <GPU>, Vulkan ...; mesh shaders ...`) says `used`, `offered by the driver but not used`
(a Steam Deck by default, with the reason) or `not offered by the driver`.

### Memory

| Switch | What it does |
|---|---|
| `RX_VK_MIRROR=0/1` | VRAM mirrors of the game's buffer pools (on for discrete GPUs) |
| `RX_VK_VRAM_MB=<MB>` | The texture budget, in place of the hardware rule |
| `RX_VK_TEST_VRAM_MB=<MiB>` | Treat the card as having at most this much VRAM, to play a smaller card |
| `RX_VK_TEST_ALLOWED_MB=<MiB>` | Cap the VRAM allowance the renderer sees, to exercise eviction |
| `RX_VK_LOW_SPEC=1` | A first run (no `longshot_options.ini` yet) starts on Minimum (4GB) with frame generation and the upscaling filter off, keeps no staging blocks and uses no capture copy helpers |
| `RX_VK_WB_MAX_KB=<KB>` | Size from which a GPU-written binding is written back only where the CPU reads or writes it (1024; `0`: every written binding written back whole) |
| `RX_VK_WB_PROBATION=<n>` | Submissions that write such a binding back whole before it may be left out (8) |
| `RX_VK_ASTC_BC7=1` | Re-encode big ASTC textures as BC7 instead of BC3: the same memory, better gradients and alpha. `RX_VK_ASTC_RGBA8=1` wins over it |
| `RX_VK_ASTC_CHUNK_MPX=<n>`, `RX_VK_ASTC_CPU=1` | Decoded megatexels per GPU ASTC upload submission before flushing (16; `0`: one submission), or decode ASTC on the CPU to RGBA8 instead |
| `RX_VK_LOW_VRAM_MIPS=0` | No smaller texture limits on low-VRAM PCs (below) |
| `RX_VK_TEX_MAX_DIM=<px>` | Width above which a big decoded ASTC texture leaves out top mip levels (2048; 1024 under the low-VRAM rule) |
| `RX_VK_TEX_SKIP_MB=<MB>` | Size as RGBA8 from which such a texture loses top levels (64; 8 under the low-VRAM rule) |
| `RX_VK_TEX_MAX_MB=<MB>` | Size down to which any texture leaves out top levels, whatever its width (1536) |
| `RX_VK_TARGET_REUSE_MEMORY=0/1/2` | A render target whose create info is not in the render target pool (OoT's shadow maps, their side new every frame) takes the memory of the smallest pooled image it fits in that has waited there a present: of a memory type it can use, aligned, up to 1.5 times its size (or its size class, which under 1 MB may be more), only a share of the targets' blocks (`RX_VK_TARGET_REUSE_MEMORY=1`, the default on a discrete GPU; `gpu/vk/target_pool.h` `verdict`, `takeable_by_size`; the log's `reused by size`, and `missed after their image was taken by size` for the shapes it took from). While it is on, on an integrated GPU, the pool holds its images 64 presents, not 8 (`idle_presents`): there each new allocation was a kernel call that compacts and swaps on a Steam Deck, and the held images are the next shapes' memory; the pool's byte cap and its pressure rules bound it. `=2`, the default on an integrated GPU (measured on a Steam Deck OLED, Minimum, Render 50%; `=1` with the hold there is less measured, not shown worse), also makes a target of the pooled kind, while the pool is not pressed, on an allocation of its size class (`class_bytes`: 64 KiB multiples in steps of a quarter, a block at most, no fewer to a block where fewer than 8 fit), so one a few percent larger takes it: at most a quarter over the requirement rounded to 64 KiB, 6-9% on average, counted in the budget and the pool's bound. A second status line every 600 presents says why the rest missed (`render targets not reused by size:`). `RX_VK_TARGET_REUSE_MEMORY=0` turns the take, the hold and the classes off: a new allocation of the image's size, as before; what stays on is the check that the targets' pool's memory type suits an image (VMA does not make it for a pool), which sends one that cannot use it to an allocation of its own |

**Written bindings** (`gpu/vk/wb_learn.h`): the game writes tens of MB of culling lists and per-frame buffers through
the GPU that the CPU never reads. A binding over `RX_VK_WB_MAX_KB` is written back whole for its first
`RX_VK_WB_PROBATION` submissions; after that, only the ranges the CPU read or wrote meanwhile (and its first and last
page when it shares them). A range the CPU first touches later gets the stale copy once, is written back from then on,
and is logged (`in a binding whose write-back was left out`). At start the log says
`vk: written bindings over <n> KB are written back only where the CPU reads or writes them`.

**The low-VRAM rule** (`low_vram_texture_mips` in `vk_texture.cpp`) lowers `RX_VK_TEX_MAX_DIM` and `RX_VK_TEX_SKIP_MB`
to 1024 and 8 when both hold:

- the driver's budget, sampled once at the first texture, is nonzero and at most 4.5 GiB, or the GPU is integrated and
  the PC has 16 GB of RAM or less;
- the settings are Minimum's: the Minimum (4GB) preset, Auto (this PC) at Minimum, Custom after either, or Custom with
  no preset behind it where Auto would pick Minimum. The preset is checked for each new texture.

Each of the two switches overrides only its own limit; both apply to decoded ASTC textures only. The switches are read
once: change them before a start.

The memory budget and its `vk: budget:` lines are in [architecture](architecture.md).

### Sun shadows

| Switch | What it does |
|---|---|
| `HOS_SHADOW_STABLE=0` | Fit the sun's nearest shadow cascade as shipped at every Shadow resolution, following the view each frame. `HOS_SHADOW_STABLE=1` uses the steady fit at every resolution. By default the steady fit runs only on Highest (3072 texels); below it the game's fit is kept because the steady square is coarser standing still. The steady fit (`game/oot_shadow_fit.c`, the hook sites `shadow.fitBasis` and `shadow.fitBox`) keeps its basis independent of the camera, following the sun by the smallest turn from a point moving in whole texels, and fits a steady square around the slice's bounding sphere on whole texels. The log says `shadow: the sun's nearest cascade is <n> m a side` when the size changes. |

### Threads and cores

| Switch | What it does |
|---|---|
| `HOS_VCORES=0` | No virtual cores |
| `HOS_CORES=<1..8>` | The cores the game sees (6) |
| `HOS_RESERVE_CORE=0/1` | Keep a core for the replay (one is kept with 8 or more logical processors, but none on Windows CPUs whose L3 caches differ, unless `=1`) |
| `HOS_AB=<switch>=<value>[,<s>[,<warm-up s>]]` | Alternate a switch within one run for an A/B ([developing](../developing.md#an-ab-within-one-run)) |

### Movies

| Switch | What it does |
|---|---|
| `HOS_MOVIE_PACE=0` | Leave pacing at the Game frame rate cap during movies instead of raising a 60 FPS cap to 240 for movie pictures (issue #73); explicit 30 and 45 FPS caps use the selected rate during movies |
| `RX_VK_MOVIE_UPSCALE=linear` | The movies' neural upscale always replaced by a linear one (by default only where the networks can't run or measure too slow). `RX_VK_NETWORK_KEEP=all` wins over it |
| `HOS_VIDEO_NO_CATCHUP=1` | Never skip pictures that are behind the movie's sound (by default they are, decoding ahead at most a picture's time in a frame, and not while the decoder is slower than the movie) |
| `HOS_VIDEO_NO_HOLD=1` | Hand a movie's next picture out whenever the game asks for it, even when it is ahead of the movie's clock (by default one more than 25 ms early waits, and the last picture is shown again: issue 1964) |
| `HOS_VIDEO_ACQUIRE_TRIES=1` | Wait for a picture by 50 sleeps of 2 ms (about 250 ms, as sleeps overrun) instead of about 100 ms by the clock. Either way there is no wait after a stop or flush with nothing submitted since |
| `HOS_DAV1D_THREADS=<n>` | The decoder's threads (one per logical core; 2 with 4 or fewer) |
| `HOS_VIDEO_LOG=1` | `video:` lines: how long each picture took to decode |

### Logging

| Switch | What it logs |
|---|---|
| `RX_VK_LOG_WB_SKIPS=1` | The written bindings left out of the write-back, by guest range, every 600 submits |
| `RX_VK_REFLEX_LOG=1`, `RX_VK_DLSS_LOG=1` | NVIDIA Reflex's latency timings, NGX's own lines ([upscalers](upscalers.md#dlsss-log-and-memory)) |
| `HOS_MIC_LOG=1` | Each microphone stream's frames read and its peak, once a second (`audio in:`) |
| `HOS_MOTION_DEBUG=1` | The motion sensors: what the game gets, twice a second |

### macOS: Metal's compiler service and preparation

| `RX_VK_BENCH_AB=<name>` | With `RX_VK_BENCH`: its replays in three blocks, A, B (the change `<name>` on: `pass_barrier` as `RX_VK_PASS_BARRIER=game`, `dedupe_off` as `RX_VK_BARRIER_DEDUPE_OFF=1`, `chunk:<n>` as `RX_VK_CHUNK=<n>`, `mesh_batch` as the mesh fallback's batches on MoltenVK, with `RX_VK_MESH_BATCH=0` for A), A again; each replay's GPU time and a hash of the window texture after it, and whether B's picture is A's bit for bit. Without it, the bench logs those for every replay too |
| `RX_VK_METAL_CACHE_DIR=<folder>` | macOS only, off by default: the folder Metal keeps its shader cache in (compiled functions, libraries, front-end modules), instead of its own per-user folder under `/var/folders`. An absolute path of at most 1023 bytes to a folder that exists: the game never creates it (whoever sets the switch does). The game asks Metal for it through `MTLSetShaderCachePath`, looked up with `dlsym`, as it starts: after `longshot_env.txt`, before SDL is loaded and makes the window, before the Vulkan library is loaded and before any other thread (Metal fixes its folder the first time anything in the process uses it; with a window, that was before the renderer started). After the device is made the renderer logs `vk: Metal shader cache: <folder>` when Metal took it. Anything else (a missing folder, a Metal without the call, a folder Metal had already chosen) is logged as `vk: RX_VK_METAL_CACHE_DIR NOT applied: ...` and the game goes on as without the switch. Unset or empty: nothing is loaded, called or logged. For runs whose sandbox denies Metal's own folder (`tools/ls-run.py`): there a pipeline compiled in about half the time with the folder writable, and in a later run that found it in the folder in about 1/80 of the time (M4 Max, MoltenVK 1.4.2, a synthetic compute pipeline). Metal caps each cache file at 1 GiB. `MTLSetShaderCachePath` is Apple's private interface, not documented (`host/posix/darwin_metal_cache.h`) |
| `RX_VK_METAL_ARCHIVE_DIR=<folder>` | macOS only, off by default: MoltenVK's pipelines kept in Metal binary archives (`MTLBinaryArchive`) in this folder, so that a start makes every pipeline an earlier start compiled without compiling it again. Metal's own cache (`RX_VK_METAL_CACHE_DIR`) holds at most 1 GiB per file and drops whatever a start compiles after it has touched that much; an archive has no limit. An absolute path of at most 1023 bytes to a folder that exists (whoever sets the switch makes it); the archives go in its subfolder `<macOS build>-<GPU name>`, because an archive serves only that pair. After the device is made the renderer replaces, on the class of Metal's device, the two calls MoltenVK makes its pipelines with (`newComputePipelineStateWithDescriptor:options:completionHandler:`, `newRenderPipelineStateWithDescriptor:completionHandler:`): each pipeline is looked up in the archives earlier starts saved, and one that is not there is, until the game shows its first frame, added to an archive of this start (its one compile, on its own thread at its requester's QoS class) and made from it; in play pipelines are only looked up. Each run archive (compute pipelines, render pipelines, and render pipelines without a fragment function apart) takes pipelines until it is estimated at 64 MiB (each kind's bytes a pipeline as this start's saves measured them, 64 KiB before the first), and is then saved once as `run-<time>-<pid>-<n>.metallib` and let go; the ones still open when the game starts are saved when the window closes. At most 16 take pipelines at once and those not saved yet hold an estimated 1 GiB at most; past either a pipeline is compiled without them. One saver thread, at utility QoS, saves them one at a time: it waits while a giant compile is in flight or the game is in play, unless 512 MiB or more wait. A failed save is logged with Metal's reason and tried once more 5 s later, then let go (the next start compiles its pipelines again); once an archive of render pipelines without a fragment function is let go for Metal's "stage in pipeline no.", those are compiled without the archives. Metal stages each archive's code in a `gpuarchiver-XXXXXX` folder of `MTLGetGPUArchiverCachePath()` (the `RX_VK_METAL_CACHE_DIR` folder when that is set), which a successful save leaves behind: the folder the archive names (`getArchiveIDWithError:`) is removed after its save. Logged: `vk: Metal binary archives: N from earlier starts ...` at the start, the first 3 pipelines compiled without them, every failed save, and at the close the counts and the time spent adding, making, looking up and saving. Anything missing or failing is logged as `vk: RX_VK_METAL_ARCHIVE_DIR NOT applied: ...` (or per pipeline) and the pipeline is compiled as without the switch. Unset or empty: nothing is loaded, replaced or logged. Not kept: the libraries (MSL to AIR) MoltenVK compiles before the pipeline, which stay in Metal's library cache (`gpu/vk/metal_archive.h`) |
| `RX_VK_PRECOMPILE_STALL_S=<s>` | How long the precompile waits with nothing finished before the game starts and the rest go on behind it (30; 0: wait for all). On every driver but MoltenVK and KosmicKrisp only once every item has been handed out (the last stragglers); with `RX_VK_COMPILER_SERVICE` whatever is left (`gpu/vk/precompile_handoff.h`) |
| `RX_VK_COMPILER_SERVICE=0` or `1` | Where Metal's compiler service compiles (on by default on MoltenVK and KosmicKrisp only, `gpu/vk/device_policy.h`): the preparation translates and keeps every compute program but compiles none of their pipelines, which the precompile does (every kept one on a first start; one it does not take is compiled at its first dispatch); the precompile takes the noted pipelines first and what an earlier run found slow (`cache/longshot_pipelines.bin.slow`) last, lets the game start once nothing has finished for `RX_VK_PRECOMPILE_STALL_S` or once only compiles running past `RX_VK_SLOW_COMPILE_S` are left, and builds the rest behind the game on a quarter of the workers, every item still built; a pipeline whose compile failed is compiled once more with a new pipeline cache (MoltenVK keeps a failed library in the cache it was compiled with; KosmicKrisp's failure code, `VK_ERROR_INVALID_SHADER_NV`, is read as MoltenVK's `VK_ERROR_INITIALIZATION_FAILED`, said once) and said made or not made. A giant compute compile of the precompile (`RX_VK_GIANT_WORDS`) that failed, as when the compiler service ended under it, is not tried again at once among the other giants: its place is given back and it is tried again alone, with a new pipeline cache, with the program's `RX_VK_ALONE_TRIES` (see there) |
| `RX_VK_SLOW_COMPILE_S=<s>` | A pipeline compile running longer is named in the log (`vk: compile running for …`, `vk: slow compile: …`: kind, program key and variant, stage, SPIR-V words, seconds) while it runs, at each doubling, and when it ends, and written to `cache/longshot_pipelines.bin.slow`. 10 with `RX_VK_COMPILER_SERVICE`, none elsewhere unless set; 0: none |
| `RX_VK_GIANT_COMPILES=<n>`, `RX_VK_GIANT_WORDS=<words>` | With `RX_VK_COMPILER_SERVICE`: at most `n` (4) of the precompile's compiles of more than `words` (100000) SPIR-V words in flight at once, and never as many as the workers of the phase: `n`, but at most one fewer than the workers and at least 1 (4 of the precompile's 16 workers before the game on an M4 Max, 3 of the 4 behind it), so one worker always stays on the smaller items. One more is deferred (`vk: precompile: … deferred: …`, once each, with how many so far) while the workers take the smaller items, and built as soon as one of those ends: never left out. `RX_VK_GIANT_COMPILES=0`: no bound |
| `RX_VK_HEAVY_WEIGHT=<n>`, `RX_VK_HEAVY_WORDS=<words>` | With `RX_VK_COMPILER_SERVICE`: a heavy compile runs alone. A program is heavy when one of its modules' local memory weight (its largest Private or Function array's access chains times the array's 32-bit words, noted for modules of more than 100000 SPIR-V words where the program cache writes or reads them) reaches `n` (10000000), or it has at least `words` SPIR-V words (1000000). Such a compile starts only once no other compile of the precompile is in flight (those in flight for `RX_VK_STALE_COMPILE_S` aside, never beside another heavy one, play's included), before the game or behind it, and none starts until it ends: Metal's compiler service keeps every compile of one instance in two pointer ranges of about 8 GiB together, and run 31's three giants (weight 18.2M and 18.5M) ended four instances in a row when three of them shared one (`reports/2026-11-15-giant-compile-2.md`). The log says how many there are, each one deferred to run alone (`… deferred: a heavy compile runs alone …`) and each one that begins. Behind the game, with no giant compile in flight one starts unless the memory pressure is critical; `RX_VK_GIANT_ROOM_MB` bounds only the second and those after it. `0`: none heavy by that measure |
| `RX_VK_STALE_COMPILE_S=<s>` | With `RX_VK_COMPILER_SERVICE`: a compile in flight for `s` seconds or more (240), unless it is heavy (`RX_VK_HEAVY_WEIGHT`), keeps nothing of the precompile's from starting any more: neither a heavy compile, which then begins beside it (`… a heavy compile begins, nothing else of the precompile starting beside it; still in flight, each for 240 s or more and none heavy: …`), nor a giant held back while play waits for that compile (`gpu/vk/precompile_handoff.h` Board, Giants). It counts from when a run of the precompile's was handed out, or play asked for or began its compile. A heavy compile of play's keeps the precompile's heavy ones back whatever its age, and critical memory and the giants' hold still do; tries alone (`RX_VK_ALONE_TRIES`) still wait for every giant compile in flight. Run 36 started one heavy compile of eight in a 15-minute hold behind play's compute `44511d69`, which takes about 15 minutes (`reports/2026-11-15-giant-starve.md`). `0`: a compile counts until it ends, as before |
| `RX_VK_SLOW_FIRST_S=<s>` | With `RX_VK_COMPILER_SERVICE`: the compute and mesh fallback programs that `longshot_pipelines.bin.slow` says took `s` seconds or more (240) in an earlier run, none heavy (`RX_VK_HEAVY_WEIGHT`), go first in the precompile's order, the longest first, at most the giant limit less one (3 of the 4 on an M4 Max), instead of last: each compiles beside the rest from the start (`vk: precompile: first: …`) instead of beginning when play first needs it, at the thread's own QoS class, as play's dispatch asks. Before the game each is a giant like any other (`RX_VK_GIANT_COMPILES`); at the hand-off the ones still in flight are play's (`vk: precompile: behind the game: N compiles begun first … play's from now on …`): no longer one of the giant compiles behind the game nor counted by the memory gate (`RX_VK_GIANT_ROOM_MB`), as play's own compile of the program is not; a try alone still waits for them, and a heavy compile while they are younger than `RX_VK_STALE_COMPILE_S`. Compute `44511d69`, about 15 minutes, began at play's first load in every run before (`reports/2026-11-15-slow-first.md`). `0`: none first (the slow list all last, as before) |
| `RX_VK_GIANT_HOLD_PRESENTS=<n>`, `RX_VK_GIANT_HOLD_S=<s>` | With `RX_VK_COMPILER_SERVICE` and a giant bound: behind the game no compile of more than `RX_VK_GIANT_WORDS` starts until the game has shown `n` frames since the hand-off (1), or for `s` seconds at most (120), so that a start that shows no frame still builds them; the ones in flight at the hand-off finish. Each giant claimed meanwhile is deferred (`… deferred: behind the game no compile … starts until the game has shown a frame`), and one line says when they go on. Metal's compiler service has a fixed number of connections (16 on an M4 Max) and a compile the game's thread asks for itself, such as the driver's blit programs at its first submit, waits for the one running on its connection: run 17's waited about four minutes behind giants. `n=0`: no hold |
| `RX_VK_COMPILE_QOS=utility`, `background` or `default` | With `RX_VK_COMPILER_SERVICE` on macOS: the QoS class the precompile's workers build every giant at (but one put first, `RX_VK_SLOW_FIRST_S`), and everything behind the game (`utility`); the rest, which the title waits for, at the thread's own (`QOS_CLASS_DEFAULT`, the game's threads' too). Metal's compiler serves higher classes first and its service compiles each request at its requester's class; MoltenVK's compile block runs at the class of the thread that asks. `default`: the thread's own for all |
| `RX_VK_GIANT_ROOM_MB=<MB>` | With `RX_VK_COMPILER_SERVICE` on macOS, from the hand-off on: the memory one giant compile (more than `RX_VK_GIANT_WORDS`) is given room for. Behind the game, with no giant compile in flight one starts unless the system's memory pressure is critical; another starts only while the pressure is normal and this many MB are available, and no more of them at once than fit beside the game (physical memory less the game's footprint, in rooms of this size; 1 at least, `RX_VK_GIANT_COMPILES`' bound at most); one held back is deferred and built once memory is back, never dropped, and the precompile's tries alone wait the same way. Play's own giant compile waits while the pressure is critical. The log says the gate once, and each pause and resume (`gpu/vk/precompile_handoff.h`, `gpu/vk/system_memory.h`). Unset: a quarter of physical memory, 16384 at most; `0`: no memory gate, the precompile's and play's |
| `RX_VK_ALONE_TRIES=<n>` | With `RX_VK_COMPILER_SERVICE`: how many tries alone a program has in all, the precompile's and play's together (2; `0`: none), in one place for both (`gpu/vk/precompile_handoff.h` Board): one try alone at a time, each with a new pipeline cache, once no giant compile is in flight and with none beginning beside it, while the precompile starts no giant. A failure that persists alone `n` times is the program's own: once its tries are used up, whichever path had them, it gets no more, and one line says so with its key (`vk: [precompile: ]compute <key> variant … not made alone either: its n tries alone are used up …`). Play's: a dispatch's compute pipeline goes ahead of every giant compile the precompile behind the game has not started (none starts while one is wanted), and one its build could not make while another giant compile was in flight (Metal's compiler service ending under it reaches LS as any failed compile) is tried again alone, ahead of the precompile's tries, while it has tries left; its dispatches are left out and counted as still compiling until then, and one not made alone either is left out as a failed one (`0`, or none left: failed at once). The precompile's: a giant compute compile that failed is tried again alone after play's, once the game has shown its first frame (`RX_VK_GIANT_HOLD_PRESENTS`) and while play waits for no compile; not made alone either, its first dispatch makes it, with no try alone left. The other lines: `… not made (r) …: tried again alone, at most m more times` and `… tried again alone (k of n, no other giant compile in flight, after S s waiting; RX_VK_ALONE_TRIES): made (0)`, k counting the program's tries on both paths |
| `RX_VK_SERVICE_BURST=<n>`, `RX_VK_SERVICE_FAST_MS=<ms>` | With `RX_VK_COMPILER_SERVICE`: Metal's compiler service is judged out of reach after `n` compiles in a row (8; `0`: never) failed in under `ms` milliseconds each (250), with nothing made between (`gpu/vk/precompile_handoff.h` ServiceReach; run N3 of 2026-11-15, `reports/2026-11-15-mtlcompiler-crash.md`: every lookup of the service failed, `Unable to reach MTLCompilerService …`). Until it answers, no compile goes to it but one at a time, after 1 s and then twice as long each time (30 s at most): the precompile's workers and the tries alone wait (the game starts once nothing has finished for `RX_VK_PRECOMPILE_STALL_S` all the same, and they go on behind it); the preparation's compiles and play's builds are not asked (`-78`), so the title never hangs on it: what the start did not make is left for its first draw or dispatch, a compute program's build is asked for again at its next dispatch and a graphics pipeline's once the service answers, and no try alone is counted for a compile that failed meanwhile. A compile made, or one that failed slower than `ms`, says it is back. The log says the loss (`vk: Metal's compiler service cannot be reached: …`) and the recovery (`… answers again after N s …`) |
| `RX_VK_SKIP_LOG=1` | Off by default. Each dispatch left out is named once per program key and reason: `vk: dispatch of <key> left out: <why> (RX_VK_SKIP_LOG)` (its program did not translate, its compute pipeline is still compiling or waits to be tried again alone, was not made, an earlier pass of a network left out here, ...), at most 512 lines (`gpu/vk/skip_log.h`) |
| `RX_VK_LMEM_LOG=1` | Off by default; macOS only (ignored on other platforms); log-only. What each SPIR-V module asks of memory a thread, for Metal's private memory (`gpu/vk/private_memory.h`, `reports/2026-11-14-metal-scratch.md`): the program's local memory is a Private array of the size it declares, which SPIRV-Cross makes a thread array. One `vk: private memory: <kind> <key> variant … , <stage> stage: …` line per module (translated or read from the program cache) of at least `RX_VK_LMEM_LOG_MIN` bytes a thread in Private and Function variables, with its largest variable and how many of that variable's access chains use a computed index, its workgroup memory and a compute module's local size, at most 2000 lines; a count of all modules by size every 4096. And once a second at most, `vk: private memory: first binds in … s: …`: the pipelines bound for the first time since the last line, naming the ones whose programs ask for at least the minimum, with the driver's memory in use (on MoltenVK the Metal device's `currentAllocatedSize`) |
| `RX_VK_LMEM_LOG_MIN=<bytes>` | The bytes a thread from which `RX_VK_LMEM_LOG` names a module or a first bind (1024) |
| `RX_VK_MESH_BATCH=0` or `<n>` | MoltenVK only, read once: on by default. The mesh fallback's draws of one render pass drawn in that pass, their dispatches first (`gpu/vk/mesh_batch.h`): the pass is recorded in secondary command buffers and begun in the recording's own once it ends, each later fallback draw that may join recording its argument conversion and dispatches before it, into a records set of its own (one records area each, made as runs need them within the renderer's allowance). The same draws in the same order with the same results; a pass break and a load and store of every attachment fewer for each draw that joins. `0`: off, each fallback draw ends the pass as before. `<n>` (2-64): the fallback draws a batch holds, the first included (default 8); anything else is ignored with a warning. Off with dumps, probes, `RX_VK_DRAW_STATS`, `RX_VK_BARRIER_EVERY_DRAW`, the recorder thread and the parallel replay. The `vk: mesh batch` line (frame statistics) counts what it did |
| `RX_VK_WORKER_CACHES=0` or `1` | 1: each worker of the start's shader preparation and precompile compiles with a pipeline cache of its own, asked after the start's cache and merged into it (`cache/longshot_vk_pipelines.bin`) when the workers are done, and in play a compile goes into a cache of its own merged into the play generation's at once; 0: every compile with the one shared cache, as before (`gpu/vk/worker_caches.h`, `gpu/vk/device_policy.h`). On by default on MoltenVK only, where the device has `pipelineCreationCacheControl`: MoltenVK holds one lock per pipeline cache across each SPIR-V to MSL conversion and Metal compile, so the workers sharing one cache compiled one pipeline at a time (5 compute variants a second in the Mac's first start; a cache per thread measured 3.0× the pipelines a second at 8 threads and 4.7-4.9× at 16 in a synthetic MoltenVK benchmark on an M4 Max). The pipelines built and the cache file's format are the same either way. Never where `RX_VK_PCACHE_FETCH_LOCK` is on (Intel's Windows driver by default), whatever this says: a merge reads its caches' data as a fetch does, and Intel's compiler is entered by one thread at a time there anyway. Off, none of the caches' locks is taken. On macOS the preparation's first part also runs on every usable CPU instead of half of them (`gpu/vk/prepare_workers.h`; the `vk: preparation:` log line says which, and whether the caches are per worker) |
| `RX_VK_NO_WARM=1` | A start makes no compute pipeline in its preparation (`prepare_run`'s compute warm off); the precompile or the first dispatch makes them instead. Unset: the compute warm runs as before |

## DLSS 5

| Switch | Use |
|---|---|
| `RX_VK_DLSS_NR=0/1` | DLSS 5 (NVIDIA's neural rendering after the upscaler) off or on for one run, over its row; NVIDIA's `nvngx_dlssnr.dll` and a temporal upscaler are still needed ([DLSS 5](../../user/dlss5.md)) |
| `RX_VK_DLSS_NR_DEBUG=0..5` | A view of DLSS 5 for one run, never saved: 1 its input, 2 the model's raw output, 3 the difference x20, 4 depth, 5 motion vectors |
| `RX_VK_DLSS_NR_LINUX=1` | Linux: the DLSS 5 rows shown and the native NGX asked for neural rendering (an experiment; a Windows DLL cannot be used there) |
| `RX_VK_DLSS_NR_MODEL=auto/nvidia/fp16` | Windows, an RTX 50 with both DLSS 5 files: which one runs for one run, over the DLSS 5 model row (Auto is NVIDIA's). With one file, that file runs; RTX 20, 30 and 40 run the community FP16 file ([DLSS 5](../../user/dlss5.md)) |
