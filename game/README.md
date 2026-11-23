# game/: Ocarina of Time

Everything of Longshot's that is about the game, rather than the Switch it ran on. The host (`host/`) is the generic
Horizon OS layer: memory, threads, files, input, audio, video. The renderer (`gpu/`) is the generic NVN-to-Vulkan
replay. Neither names the game's code: they reach it through `game/game.h`. This folder is the one that knows which
game runs. (Some of the game's settings are still carried out host-side, by generic hooks the game sets: Text speed's
scale and Camera speed in `host/nn_vi.c`, the ocarina's note controls in `host/nn_hid.c`, the wide screen's
sizes in `host/hos_main.c`.)

The line is two headers, one each way. `tests/test_game_boundary.py` checks it.

| Header | What it is | Who includes it |
|---|---|---|
| [`host/game_host.h`](../host/game_host.h) | What the host gives the game: guest memory and `Ctx`, calling guest code (`game_call`), the RomFS and the file readers, logging, the options (`rx_option`), input, the frame's clock, the input recordings, the button prompts | `game/` only (with the lift's runtime, `a64.h`) |
| [`game/game.h`](game.h) | What the game gives the host and the renderer: its start (`game_init`), the frame's hooks, input hooks, the control bridge's game commands, the Mods and Cheats pages, the performance summary, the files mods replace, the game's rows of the Insert menu | `host/` and `gpu/` (with [`game/options.h`](options.h), the game's option ids) |

A file of `host/` or `gpu/` names no `oot_` or `hos_oot_` symbol: the game's hooks go by `game.h`'s generic names.

## What is here

- **The hook sites** ([docs/dev/reference/hooks.md](../docs/dev/reference/hooks.md)): `sites/sites.toml` (what each
  site is), `sites/<build id>/locations.toml` (where it is in a build), `sites.def` (each site's flag and slot), and
  their C (`sites.c`, `sites.h`). The lift reads the tables; the game binary holds the slots.
- **The game's services**: its flags (`flags.c`, GameDataMgr), the points of its frame where host code runs
  (`phases.c`).
- **The features**: every `oot_*.c` (sprint, Field of view's callers, the heart containers, high frame rates, the
  game's own menus, the text, the barrier, the state tap...), the Debug tab's tools (`oot_tools.c`: the cheats,
  inventory, teleports, the bridge's game commands), the cheats of mods (`cheats.c`), the Discord status, the HUD's
  layout on wide screens (`hos_wide_ui.c`), the game folder's layout (`game_layout.c`).
- **The mods' loader** (`mods.c`, `mods_list.c`): what a mod may replace, and in which order.
- **The game's Insert menu rows** (`menu/rows.c`): rows of game features (Field of view, Text speed and size, Skip
  title screen, Skip opening, Discord status, Ultrawide menus), as data (`GameMenuRow`, `game.h`) the menu adds to its
  table ([the game's rows](../docs/dev/reference/architecture.md#the-games-rows)).
- **The game's Rust** (`crates/`): `guest` (the guest as Rust sees it: a thread's registers, checked guest memory and
  its atomics, calls into the game), `host-sys` (`host/game_host.h` bound by its own names, with thin safe wrappers),
  `oot` (the game typed, its services and the core fixes, safe code) and the rest in the table below. They are linked
  into the game through [`longshot-rs`](../longshot-rs), the one staticlib.

## What does not belong here

- Anything a second game would need the same: the Horizon layer, the file system, the threads, the renderer's
  passes. Those stay in `host/` and `gpu/`, and the game reaches them through `game_host.h`.
- A row of the Insert menu that changes the picture, not the game (upscalers, HDR, the frame rate cap): the renderer's,
  in `gpu/vk/menu/`.
- Anything made from the game's files: no game files, keys or anything built from them go in this repository
  ([CONTRIBUTING.md](../CONTRIBUTING.md#the-rule-with-no-exceptions)). The tables hold names, offsets and a few masked
  words per site, nothing else of the game.

## The Rust

Ported code keeps the C's symbol while a C caller is left, so the site and the lift do not change. The pattern is
Field of view: `game/oot_sites.c`'s `camera.lens` still calls `hos_oot_fov` (`crates/oot/src/fov.rs`, which replaced
`oot_fov.c`), which hands the site's registers to the Field of view system mod's logic (`oot::sysmods::fov::lens`):

- the `extern "C"` callback takes `Option<&mut Ctx>` and the site's arguments, makes a `GuestCtx` and calls a safe
  function;
- the guest's addresses and the fields' offsets are named constants (`oot::layout`), never numbers in feature code;
- every access is checked (`GuestPtr::read` and `write`: not in the null page, aligned, inside the guest window) and
  copies the bytes in place through the host's range of the window; a write marks its pages, so the renderer's
  captures and the watches see it;
- `tests/test_oot_fov_rust.py` runs the C it replaced (kept under `tests/fixtures/`) and the Rust on the same
  made-up guest memory, case for case, and must fail on a change planted in the Rust.

A player's build compiles no Rust: the release builds `liblongshot_rs.a` for each platform and carries it, keyed by
these sources (`builder/crates/build-compile/src/rust.rs`). A developer's build, whose checkout has no prebuilt library,
runs cargo every time (quick once built): mise.toml's Rust, with its Windows target (`x86_64-pc-windows-gnullvm`).

## The game side in Rust

Everything about Ocarina of Time rather than about the Switch lives here: the hook sites and what runs at them, the
player features, the game's settings, mods and the whole mod API. The host (`host/`) emulates the Switch, the
renderer (`gpu/`) draws; neither knows the game. The rules and the reasons are in [DESIGN.md](DESIGN.md); this page is
where things are.

| Path | What |
|---|---|
| `DESIGN.md` | The contract the code follows: crates, threads, the journal, settings, site chains, what moved where |
| `game.h` | What the game side gives the host and the renderer (exported by `crates/longshot-game`) |
| `sites.def` | Every hook site the host knows: its flag and slot, values, tables, outcome sites |
| `sites/` | The site tables (`sites.toml`, `<build>/locations.toml`), read by the builder |
| `modapi/` | The mod API's schema (`schema/*.toml`, the source of `longshot.d.ts` and the reference) and the JavaScript Longshot ships to mods |
| `crates/guest` | Guest memory and registers: the only `unsafe` for them |
| `crates/host-sys` | The host's side of the boundary (`host/game_host.h`), as Rust |
| `crates/game-sites` | The hook-site runtime and the frame phases |
| `crates/oot` | The game, typed: addresses, structs, game calls, game services, the core fixes |
| `crates/content` | What mods add to the game's files: RomFS layers, texts, packs, patches |
| `crates/api` | The mod API: services, permissions, the undo journal, storage, settings, the loader |
| `crates/script` | Script mods: QuickJS-ng, budgets, TypeScript |
| `crates/schema`, `tools/schema-gen` | The schema read, and everything made from it |
| `crates/longshot-game` | `game.h`'s functions; wires the crates and lists the native system mods |
| `mods/<name>` | The system mods: a Rust crate each, or TypeScript (`discord`, `mod-inspector`) |

## What belongs here, and what doesn't

- **Here:** code that knows the game: an address, a struct of the game's, a site, a flag's name, what a feature does
  to the game. A player feature is a system mod when turning it off leaves the game as shipped, else core.
- **Not here:** emulation of the console (threads, file system, input devices, audio output, the GPU replay). A
  feature that needs something of the host goes through `host/game_host.h` (`crates/host-sys`), never past it.

## Building it

One Cargo workspace at the repository's root; `liblongshot_rs.a` (the crate `longshot-rs/`) is the one static library
the game links. Players link a prebuilt one; developers build it with `cargo build -p longshot-rs`. The schema's
outputs are written with `cargo run -p schema-gen` (`--check` compares).

## Stand-ins

What stands in for something not in this tree yet, or binds what will move:

- `crates/host-sys/src/ffi.rs` binds `host/game_host.h` by its own names (no stand-in names). What the header has no
  function for answers as a host without it: the network engine (never available, every open refused), the mod
  API's controller watch, presses, rumble and pointer capture (no read, nothing applied); BC7 blocks are encoded in
  Rust (mode 6: the C's bc7enc is not in this tree). `ffi::game_host_free` is a deprecated Rust forward to `hos_free`
  for `longshot-game/src/host.rs`, until that caller moves to `host_sys::mem::free_host`.
- `hos_site_callee` is a C thread-local the lifted code writes, defined by `game/sites.c`; the chains read and set it
  through `hos_site_callee_get` and `_set` (`host/game_call.c`). When `game-sites` replaces `sites.c`, the definition
  moves into the host (or the lift's runtime).
- `host_sys::sites` binds `game/oot_sites.c`'s renderer callbacks (`hos_site_*`: the scene format, dynamic
  resolution, the fixed scale), not `game_host.h`'s; they move into the renderer's C when `oot_sites.c` goes.
- `game.h` is one header for both: where a function is still the C's, its line says `(C)` (the Mods page's list in
  `mods.c`, the Insert menu's `GameMenuRow`s in `menu/rows.c`); every other function is `longshot-game`'s.
- `sites.def` here is the union of `host/game/sites.def` and the mod API's sites; the builder still reads the host's
  copy until the boundary moves it.
- The root `Cargo.toml` leaves `builder/` out (it keeps its own workspace) until the two are joined.
- Host functions the Rust needs that the host's C did not have, in `host/game_host.h` (or the host headers it
  re-exports): `game_run` (`host/game_call.c`, a call on a hook's context with no registers put back); a weak
  `hos_locations_resolved` returning NULL (`host/game_call.c`: the lift writes no table of named locations yet, so
  every `oot` location is 0 and every feature that needs one stays off); `hos_input_movie_clock`
  (`host/input_movie.c`), `hos_mouse_left_held` (`host/display.c`, Windows only), `hos_note_slept`, `hos_wait_bound`,
  `hos_wait_on`, `hos_wake_all` (`host/hos_thread.c`, a wait on a word of host memory: the job barriers'), declared in
  `host/hos.h`; `hos_guest_bytes`, `hos_free` (`host/game_guest.c`), `hos_site_callee_get`/`_set`,
  `hos_thread_cpu_ns`, `hos_thread_major_faults` (`host/hos_thread.c`), and `hos_game_folder`, `hos_switch`,
  `hos_write_whole`, `hos_options_save`, `hos_input_taken`, `hos_key_down` (`host/game_host.c`).
- `longshot-game/src/host.rs` declares the host calls `host-sys` does not mirror yet (`hos_zs_read`,
  `hos_fs_save_root`, `hos_fs_save_end`, `hos_mem_region`, `hos_game_language`); `hos_game_language` is a new export of
  `host/nn_applet.c` (the language it already worked out). They move into `host-sys` with the boundary.
- `game_set_confined` stands in for the host's sandbox telling the game it is confined: until the host calls it, a
  player's script mod starts only with `HOS_SANDBOX=0`.
- The game's memory for the mod API (`longshot-game::hosts::Memory`) is `hos_mem_region` and the guest window: the
  image is its code and, after it, data (the host's map does not tell read-only data apart); the heap's and regions'
  extents are not listed; a read of an uncommitted page is not refused without a fault on Windows (the mod API
  branch's `hos_mem_copy_out` is not in this tree).
- No sound decoder is given to the audio service: WAV plays, Ogg is refused (the C's stb_vorbis is not in
  `third_party/`). The game's sub mixes are not known as groups.
- The renderer reads `game_post_passes` and `game_world_draws` once its effects and world layer join this tree (they
  are on the mod API's branch); the reports come back through `game_post_report`.
- The mod runtime is made at the first acquire phase, not in `game_init` (it belongs to the main thread); `game_shutdown`
  writes the mods' stores but does not tell the mods (no main thread there). Workers get services of their own over
  the same folders (their `longshot/files` sees no mod roots); the script host has no `HostHooks` yet (claims a filter
  takes are refused, watched events are not checked by the service).
- `game_control_mods`'s `mod_reload` is refused (hot reload is not ported); its list is made every 15 frames.
- `NATIVE_MODS` (`longshot-game/src/lib.rs`) lists every native system mod's `ctor`; a new one joins it with its crate.
