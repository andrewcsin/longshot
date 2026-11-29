# The game side in Rust: the design

This is the contract the Rust code under `game/` follows. It is short on purpose: what each part owns, the rules
between parts, and where every piece of the C went. Read it before you change a crate's public items, and change it in
the same commit when you do.

The game side is everything that is about the game rather than about the Switch: the hook sites and their
callbacks, the player features, the game's settings, mods and the whole mod API. The host (`host/`) and the renderer
(`gpu/`) are generic Switch emulation. The two sides talk through two C headers and nothing else:

- `host/game_host.h`: what the host gives the game (guest memory, calling guest code, logging, options, input, the
  frame clock, the RomFS, the network engine, the audio bus);
- `game/game.h`: what the game gives the host and the renderer (start-up, frame and input hooks, the control bridge's
  game commands, the sites' slots, the menu rows, the post-process passes).

Both headers are #2411's (`game-boundary`). The crate `host-sys` binds `game_host.h` by its own names: every host call
goes through that one place, and every declaration in it is a function or a global the host defines. What the Rust
needed that the header lacked was added to `game_host.h` with its C in the host, one small commit each.

## Core and system mods

One test decides where a feature lives: **if turning it off leaves the game as Nintendo shipped it, it is a system mod;
if the game needs it to run correctly on a PC, it is core.**

| | What | Where |
|---|---|---|
| Core, always on | the heap retry, the job barriers, the high-fps correctness fixes, the damaged files, the texture compaction, the OCB preload hold, the state tap, boot and save plumbing, the site runtime, the mod runtime | `game/crates/*` |
| System mods, shipped, can be turned off, never deleted | text speed and size, Field of view, Damage taken, sprint and walk, widescreen UI, Skip title and autoload, cheats, heart containers, scene, shadows, grass and simulated turf, Voice language, OCB hold's switch, area names, Discord, the mod inspector, the CRT and colour-vision shaders, the game's settings menu | `game/mods/<name>/` |

A system mod is either native (a Rust crate implementing `api::Mod`) or a script (TypeScript, as `discord`,
`mod-inspector`, `menu` and `mods-tab` are today). Both kinds use the mod API and only the mod API. (The one
exception to the folder-per-built-in-mod rule below: the Insert menu's fallback, `longshot-game/src/menu_fallback.rs`,
is no mod at all but engine code, with a UI tree of the engine's own, `engine:menu-fallback`, shown only while
`system/menu` or `system/mods-tab` fails to load or start; a player never sees it listed and cannot switch or remove
it.) Each is one self-contained folder, laid out
as a player's mod: its `mod.toml` in the player's format (a native one is the folder with a `Cargo.toml`; its
`mod.toml` names no code, and is checked by `api::manifest::native` when the game is built), and the hook sites it
alone handles in its own `sites.toml`: each site's row and where it is in each supported game build (`builds.<id>`), in
the one format of every owner's sites (the core's `game/sites/sites.toml`, a player's mod's), read by one reader
(`game/crates/site-table`) for the lifter and for `game-sites`' `build.rs`. Each site has one owner, and a mod uses only
the core's sites and its own. A build with no place for one of a mod's required sites leaves that mod out, and the
loader holds it back with why (`game_sites::placed_in_build`); it never fails the build. Their callbacks are in its
`src/hooks.rs` ([system mods](../docs/modding/system-mods.md#built-in-rust-mods)); Text speed and size
(`game/mods/text`, TypeScript) holds all of its own (its site, and its `rules.toml` over it) and is named nowhere
else. `game-core` keeps the guest
helpers more than one user shares and the core's sites.

## The crates

One Cargo workspace at the repository's root. One staticlib, `longshot-rs`; everything else is an `rlib`. The game and the builder are built in separate cargo invocations, never together (`cargo build -p longshot-rs`
alone): the builder's `mod test` links `modtool`, which turns on host-sys's stand-in host (`fake`), and Cargo would turn
it on for the game too. `host_sys::FAKE` says which a build has, and `game_init` refuses to start a game built with it. (The hook-site
runtime is `game-sites`, since the builder has a crate `sites` already: the tables' reader.)

| Crate | Path | Owns | `unsafe` |
|---|---|---|---|
| `guest` | `game/crates/guest` | `GuestCtx` (a guest thread's registers, borrowed for one call), `GuestPtr<T>` (a checked guest address of a `Pod` type), `GuestAddr`, vector registers. The only crate that touches guest memory. | yes, each block with `// SAFETY:` |
| `host-sys` | `game/crates/host-sys` | The FFI to `host/game_host.h`: raw `extern "C"` declarations by the header's names, the `Ctx` layout, and thin safe wrappers (log, options, clocks, input, keys and input movies, the menus' mouse, RomFS and `.zs` reads, named locations, the host's features and C site callbacks on game sites, guest ranges, words and marks, a read that cannot fault, system-region allocations, word waits and virtual cores, folders and switches, the trust file's change through the sandbox's broker, the mods' network engine, the run's switches set and its quit), each with a `fake` branch for tests. The mods' controller (its watch, presses, rumble and pointer capture: `hos_pad_*`, `hos_pointer_*`, `hos_rumble_mod`). The mods folder's change notices (`host_sys::watch`, over `host/mod_watch.h`). | yes, FFI only |
| `game-core` | `game/crates/game-core` | The game itself, typed: named addresses and field offsets, `#[repr(C)]` mirrors of the game's structs, `game_call` bindings, and the game services the API reads through (flags, actors, items, camera, pad, player, state, texts, pause, spawn, attach, rays, rewards, watch). Also the core fixes. No raw offset outside `game_core::layout`. | no |
| `game-sites` | `game/crates/game-sites` | The hook-site runtime: each site's flag and slot (exported to the lifted code), handler chains, data-rule values and tables, outcome sites, retiring and reclaiming, the frame phases and the `MainThread` token. | yes: exports read by the lifted code |
| `api` | `game/crates/api` | The mod API: the `Mod` trait, the value model, the bindings generated from the schema, every service, permissions, the undo journal, storage, settings, events, claims, the mod registry and loader, hot reload's watch. Without its `runtime` feature (default on), the manifest's reader alone, for `longshot-game`'s build. | no |
| `content` | `game/crates/content` | What mods add to the game's files: the RomFS layers over the host's index and the resource size table fitted to them, the text layer (MSBT and the named tags), content packs, archives, patches, behaviour-tree edits, the BNTX textures and their BC7 blocks (bc7enc's port). | no |
| `script` | `game/crates/script` | Script mods: the `Engine` trait, QuickJS-ng behind our own small FFI (`third_party/quickjs-ng`, compiled by the crate's `build.rs`), budgets and faults, the TypeScript compiler (oxc), source maps, workers. | yes: the QuickJS FFI |
| `schema` | `game/crates/schema` | The API's schema (`game/modapi/schema/*.toml`) read and checked, and every output made from it: the Rust bindings (used by `api`'s `build.rs`), `longshot.d.ts`, `reference.md`, `permissions.md`, `schema.json`, the guide's generated blocks. | no |
| `ts-transform` | `game/crates/ts-transform` | The game's TypeScript compile (oxc): `script::ts`'s, re-exported, and the `api` build script's, which compiles the script system mods' TypeScript ahead into the program (`api::system::precompiled`). | no |
| `mods-stamp` | `game/crates/mods-stamp` | The mods a build took (the build record's `"mods"`): the canonical list, its hashes and what changed since; SHA-256 and hex (`api::system` re-exports them). Shared with the builder (`game_files::code_mods`), so both sides make the stamp by one code. | no |
| `profile-mods` | `game/crates/profile-mods` | The Mod API's part of a launcher profile (docs/dev/reference/profiles.md's Mods), over the builder's `launcher-profile` (`profile.json` v1 kept whole, the folder's layout): `"mods"` read and written in place, the profile's trust file and `mods/`, the mods' switches `LONGSHOT_PROFILE` stands for, and its mods' stamp (over `mods-stamp`). For the game (`api`'s list, `longshot-game`'s start) and the builder (`play::mods_stamp`). | no |
| `mod-format` | `game/crates/mod-format` | `mod format`: a mod's JavaScript and TypeScript formatted with oxc's formatter, for the builder's `modtool`. | no |
| `schema-gen` | `game/tools/schema-gen` | The dev tool that writes the schema's outputs into the repository (`--check` compares). Replaces `modapi/generate.py`. | no |
| `longshot-game` | `game/crates/longshot-game` | `game/game.h`'s functions, `extern "C"`: start-up (the loader's scan), the frame, input hooks, the control bridge, the input movie's hooks, menu rows, the Mods tab's rows and edits, the options file's game lines, post-process passes, the world layer, the mods' UI (UI: `game_ui_present`), the mods' audio mix and its Ogg Vorbis decoder, the readers the sandbox's broker process asks for (`broker`: manifests, packages, the trust file). Wires the crates together (the services' host parts, the loader's packages, `content.read`'s reader, the effects' SPIR-V check) and registers the native system mods (its `build.rs` makes their registry from `game/mods/*`). | yes: exports |
| `game-ui` | `game/crates/ui` | UI, the mods' UI (`longshot/ui`; "The mods' UI in Rust" below): the channel's ops checked, its trees, styles resolved into taffy's and parley's, taffy layout, parley text, the glyph atlas (skrifa's outlines rasterised by zeno), the behaviour widgets and the focus model, the draw list (the renderer's contract) and the UI thread; its reference renderer for the tests. | no |
| `longshot-rs` | `longshot-rs/` | The one staticlib linked into the game binary. Depends on `longshot-game`; later on the host's and renderer's crates. | no |
| system mods | `game/mods/<name>` | One crate (or TypeScript folder) a mod. | no |

Dependencies point one way:

```
host-sys  <-  guest  <-  game-sites  <-  game-core
host-sys  <-  content
game-core, game-sites, content  <-  api  <-  script
api (and guest, for a site handler's registers)  <-  game/mods/*
everything  <-  longshot-game  <-  longshot-rs
schema: a build dependency of api, the library of schema-gen
ts-transform  <-  script, and api's build script
mods-stamp  <-  api, and the builder's game-files
mods-stamp, launcher-profile  <-  profile-mods  <-  api, longshot-game, and the builder's build-driver
```

The loader in `api` starts script mods through a trait of its own (`api::script::ScriptHost`), which `script`
implements, so `api` does not depend on the interpreter. A system mod depends on `api` (and `guest`) alone; never on
`game-core`, `game-sites`, `content` or `host-sys`.

**Libraries.** serde, serde_json, thiserror and toml, as the builder. Also:

- `oxc_*` =0.157.0 (`ts-transform`, for `script` and `api`'s build): the TypeScript compiler the C build already linked, the same release and options.
- `cc` (`script`'s and `cloth`'s build dependency): compiles the vendored QuickJS-ng C, and the cloth kernels' C++
  (`game/crates/cloth/kernels`), for each target with the right compiler and flags (`x86_64-pc-windows-gnullvm`
  included), which a hand-written `build.rs` would get wrong.

- `oxc_formatter` and `oxc_formatter_core` (`mod-format`): oxc's formatter, oxfmt's engine, so the builder's `mod format`
  needs no Node. oxc does not
  publish it, so it comes from oxc's repository at `crates_v0.157.0`, the compiler's release, and the oxc crates both
  use are patched to that tag (`[patch.crates-io]`): one copy, the same source as crates.io's 0.157.0.
- `miniz_oxide` (`content`): inflate for mods' zip packages and PNGs, the Rust port of the miniz the C used.
- `lewton` (`longshot-game`): the mods' Ogg Vorbis sounds, decoded whole and streamed a packet at a time, in place of
  the C's stb_vorbis: pure, safe Rust, no C to vendor ("Still to port", 6).

- `taffy` =0.16.0, `parley` =0.13.0 (its `complex-scripts` a `game-ui` feature), `skrifa` =0.49.0 (parley's own),
  `zeno` =0.3.3, `lyon_tessellation` =1.0.20 (`game-ui`): UI's layout, text, glyph outlines and rasteriser and Canvas
  tessellator (MIT or Apache-2.0, their data crates Unicode-3.0); `png` for the reference renderer's pictures only (`game-ui`'s `reference` feature, not the game's).

Nothing else. The oxc crates come from crates.io, pinned by checksum in `Cargo.lock` as the builder's are, not from
`third_party/oxc/vendor`: players no longer compile Rust (they link the `liblongshot_rs.a` their builder carries), so the offline
vendor folder has no reader left.

**Settings.** The builder's edition (2024), `rust-version`, `rustfmt.toml` (`max_width = 120`) and lints, with clippy's
pedantic group on in the game's crates (`missing_errors_doc` and `module_name_repetitions` allowed). `unsafe_code` is
`deny` for the workspace; the five crates in the table that need it allow it at their root, and every `unsafe` block
has a `// SAFETY:` line. The profile that links into the game has `panic = "abort"`; nothing unwinds across
`extern "C"`.

## Threads

| Thread | What runs there | What it may touch |
|---|---|---|
| the game's main thread, at the acquire phase | the mod runtime: every script callback, every native mod's `frame`, the services' frame steps, settings and permission changes, the journal | everything, through `&MainThread` |
| the game's main thread, at a serial hook site outside the phase | a mod's own serial site's listeners, in place ("Serial in-place listeners" below) | everything, through the `&MainThread` `phase::in_place` lends |
| any game thread, at a hook site | site handlers | its own `GuestCtx`, atomics, a handler's own `Sync` state, published tables |
| host threads (the decoders, workers, the folder watch, the TypeScript compile at start-up) | what a service hands them | channels and `Arc`s only |
| the renderer's threads (the menu) | reading published snapshots, setting a setting | `api::settings::Published`, atomics |

`game_sites::MainThread` is a zero-sized token that is neither `Send` nor `Sync`. Only the frame phase creates one, on the
main thread, for the length of the phase (and `phase::in_place`, for a serial site's visit on that same thread);
tests make one with `MainThread::for_tests()` (feature `test-support`).
Every service method that needs the main thread takes `&MainThread` (or a `ModCx`, which holds it), so calling one from
a site handler or a host thread does not compile. State that the main thread owns lives in a `MainCell<T>`, which is
`Sync` but lends its value only to a holder of the token.

A site handler gets a `&mut GuestCtx` and nothing else. What it reads is either its own atomics or a table published
whole (an `Arc` swapped in, the old one retired). Rules a script sets reach the game this way: never a script call on a
game thread, but a mod's own serial site reached on the main thread.

## Site chains

The site tables are the one list of every site the host knows (`game/sites/sites.toml`, then each built-in mod's
`game/mods/<name>/sites.toml`): every row that is not a data rule is a site with a flag and a slot, an engine
feature's when its row names its callback (`engine`), an outcome site when its keys say it changes the outcome on a
worker thread; the core's `[[value]]`s and `[[table]]`s are what the data rules read. `game-sites`' `build.rs` reads
them with site-table, the lifter's reader, and generates, besides each supported build's placed sites (`PLACED`), for each site, the two symbols the
lifted code names (`hos_site_on_<ident>`, a byte, and `hos_site_fn_<ident>`, the slot), its dispatcher, and its entry in
the table. The lift and its key do not change.

- **A site's own callback** (an engine feature's, or one set at run time) runs last, innermost.
- **Handlers** (`Sites::add(site, priority, handler)`) run lowest priority first, the earlier added first among equals.
  Each runs the rest with `cx.next()` and returns the site's answer. One that does not call `next` stops the chain.
- **A handler is Rust** (`fn(&mut SiteCx<'_>) -> i32`) or C (`unsafe extern "C" fn(*mut Ctx) -> c_int`, for the host's
  own features that sit on sites: zstd, prompts, the mouse look, the scene format).
- **The callee.** A replace site's hook stores the function it wraps in the thread's `hos_site_callee`. The chain keeps
  the site's own and puts it back before each handler, since a handler's own calls into the game reach other replace
  sites, which store theirs.
- **The cursor is the guest context's,** not the OS thread's: a fiber can resume on another OS thread in the middle of
  a handler, and its chain goes on there. A context claims a place at its first chain and keeps it.
- **Outcome sites** (a branch, allow, jump, replace or can-return site on a worker thread) take no
  handler and no callback at run time: `add` and `set` refuse them with `SiteError::Outcome`. Their engine callback
  alone answers, since nothing would order a run-time answer with the game's other threads.
- **A system mod on an outcome site** answers through an engine callback of its own crate (Voice language's
  `options.voiceWritten`, in the mod's `sites.toml`): `longshot-game` installs it at start after the core's
  (the registry's `NATIVE_ENGINE`, each crate's `hooks::ENGINE_CALLBACKS`), whether the mod runs or not, and it reads a value the mod sets while it runs and puts back when
  it stops. Turning the mod off is a change of that value, never a change of the chain.
- **Removing a handler** returns at once; a hook already in the chain on another thread may still run it. The removal
  hands back a `Retired` guard: what the handler uses is let go only once the site's readers have been seen at zero
  after the removal (the grace period), at the next reclaim (the acquire phase).
- **Tables.** A data rule's table is published whole (`Tables::publish`, one atomic exchange); the old one is retired and
  freed once its readers have been seen at zero. Publishing the live table again is a no-op, not a retirement (a
  republished live table was freed under its readers before).
- **A mod's own sites** (its namespaced `sites.toml`, placed at build time) get slots of the `HOS_MODSITE` pool; a mod
  holding `hooks.unsafe` handles them through `api::hooks`.
- **Every mod by the same tiers.** A handler, a rule or a listener at a site needs the tier of what it reaches
  (`hooks.observe`, `hooks.change`, `hooks.unsafe`: docs/dev/reference/hooks.md#permissions), a built-in mod's native
  handler too (`ModApi::site_handler`: `hooks.change` at the core's sites, `hooks.unsafe` at its own, never another
  mod's). No hook gate asks whether a mod is a system mod.
- **The site runtime is a script mod's.** A mod's TypeScript handlers (`src/sites.ts`) are made a site runtime by the
  script host as the loader starts the mod from its folder. A native built-in mod has neither at run time (its code is
  in the game, its folder is not shipped), so it cannot start one: a built-in mod whose handlers are to run in the site
  runtime is a TypeScript mod. Shadows' fit is measured there game-free (`game/mods/shadows/tests/site_runtime.rs`)
  and stays native until its port is the mod.

## The `Mod` trait

```rust
pub trait Mod: Send + 'static {
    /// Called once when the mod starts, on the main thread, with its permissions granted.
    fn start(&mut self, cx: &mut ModCx<'_>) -> Result<(), ModError>;
    /// Called at each acquire phase while the mod runs.
    fn frame(&mut self, cx: &mut ModCx<'_>) {}
    /// One of its settings changed (the player, the mod itself, a save).
    fn setting_changed(&mut self, cx: &mut ModCx<'_>, key: &str) {}
    /// Called once before the mod stops. What it registered is undone by the journal afterwards, whatever it does here.
    fn stop(&mut self, cx: &mut ModCx<'_>) {}
}
```

`ModCx` holds the `MainThread` token, the mod's id and grants, and its journal, and gives its manifest
(`cx.manifest()`). Every service is reached from it
(`cx.settings()`, `cx.hooks()`, `cx.flags()`, `cx.gfx()` ...) and checks the mod's permissions exactly as the script
bindings do: the bindings call the same typed methods. Script system mods are found in the game folder's
`system_mods/`, trusted only when their files hash to the build's table.

**The native mods' registry.** Native system mods are registered at compile time, by a generated list:
`longshot-game`'s `build.rs` walks `game/mods/*/`, and each folder with a `Cargo.toml` is a built-in Rust mod (crate
`sysmod-<name>`). For each it reads `mod.toml` with the game's own reader (`api::manifest::native::parse`, a
build-dependency on `api` without its `runtime` feature: the manifest's code alone), so a bad file fails the build with
the mod's name and the reader's error, and it writes `registry::NATIVE_MODS: [api::mods::NativeMod; N]`: the folder's
name, the `mod.toml` embedded (`include_str!`), that text parsed once at its first use into a `&'static Manifest`, and
the constructor. The loader, the menu's start-up rows and the input movies' old option numbers read the parsed
manifest; the constructor runs only when the loader starts the mod, which gets its manifest from `cx.manifest()`.
Each crate's `lib.rs` has one entry point, `api::native_mod!(<the mod>, keys: [<the setting keys its code reads>])`:
it is `pub fn new() -> impl Mod`, checks at compile time that each key is one its `mod.toml` declares
(`api::manifest::native::declares`), and gives the crate's tests `manifest()`. The game reaches a mod's crate only
through the registry, but for a few named bridges to the host (`longshot-game/tests/registry.rs`).

Adding a built-in Rust mod: its folder `game/mods/<name>/` (`mod.toml` with `id = "system/<name>"`, `Cargo.toml` with
`name = "sysmod-<name>"`, `src/lib.rs` with its `api::native_mod!` line), and its crate in three lists cargo needs and
a build script cannot write: the workspace's `members`, its `[workspace.dependencies]` and `longshot-game`'s
`[dependencies]` (`tests/registry.rs` holds the three to the folders).

**TypeScript unless native code is needed.** A built-in mod is TypeScript, a script system mod over the public API
(the CRT filter, Colour vision, Area names, the Discord status, the menu and its Mods tab, the mod inspector), unless
it truly needs native code: speed on a game thread, or native work on the same hit, that the public API cannot give a
script yet. Its settings are no reason: `store = "options"` and a `"place"` are any mod's. Those that stay Rust, and
why:

| Mod | Why it is Rust | What moves it |
|---|---|---|
| `shadows` | Its fit runs in place on the game's worker threads at `shadow.cascadeSize`, `shadow.fitSplits`, `shadow.fitBasis` and `shadow.fitBox`, about 7 to 9 hits a frame, each reading and writing floats over 4 to 6 args: a script listener there is told a frame later and changes nothing | The site runtime (hooks step e), once it measures close enough to native there: shadows' fit is its first measured case |
| `grass` | The simulated turf: each area's turf resource found through the named locations `turf.sceneManager` and `turf.resourceVtable` (`game_core::locations`, the build's addresses) and its words written by address; a script has neither the named locations nor writes by address short of `memory.write`, the unsafe tier. (Grass distance alone is `gfx.programs.scaleConstant`, any script's.) | Named locations and a checked write of a game resource's words in the public API |
| `scene` | The present reads its world flag on the presenting thread, each present, to tell the renderer (`hos_wide_ui_tick`'s `GameWideSides.world`); a script's state is not reachable there | A per-present tick as public API, with widescreen's |
| `sprint-walk` | A synchronous filter of the controller's input on the input thread (the walk stick, the sprint button) and in-place handlers on `sprint.link` and `sprint.stance`, worker sites, on the same hit as the game reads them | Mod-declared input actions with a synchronous pad filter, and in-place handlers on worker sites (hooks steps c and g) |
| `widescreen` | The per-pane UI: it calls game functions and wraps them (the HUD's panes moved and scaled each), ticks at each present, and sizes the picture at start; none of it is in the public API | Calling and wrapping game functions, a per-present tick and the start-time picture size, as public API |
| `voice-language` | It answers an outcome site (`options.voiceWritten`), an engine callback installed at start on a worker thread that changes the game's outcome; outcome sites take no handler at run time, so no script can answer one | Outcome answers on serial outcome sites (hooks step c), if the site can be made serial; else it stays |
| `camera-centering` | As `voice-language`: it answers an outcome site (`camera.followYaw`, a jump on a worker thread) from its setting | As `voice-language`'s |
| `prompts` | The host's events as the game makes and finalizes its NVN memory pools (`game_prompts_pool`, from `host/nvn_native.c`'s HLE), on the game's render threads: the button prompts' textures are GPU data no site sits over, written in place (and the layouts) when the face or the controls change | A host event for a memory pool made, and writes of GPU memory, as public API |
| `graphics`, `audio`, `controls`, `interface`, `gameplay`, `developer` | The area mods: no code, the declarations of the renderer's and the host's settings (#2434), which the game owns and the renderer and the host read as a snapshot made from them at the build (`game/settings_abi.h`, `schema-gen`); the native readers need it before any script runs | Nothing: their settings' effects are the renderer's and the host's |
| `cheats` | Its Atmosphere cheat VM writes the game's memory at once and in the VM's order (`memory_write_now`, a read seeing the run's own writes), reads the bases and the raw controller (`pad_hid`) and other mods' `cheats/*.txt`: none of it a script may do, and the VM runs every cheat's program each frame | Immediate memory writes, the bases and raw HID as public permissions; the VM's cost per frame measured in a script first |

Heart containers is TypeScript: `romfs.load` reads the eight dungeons' map files on Longshot's reader thread (zstd
with the game's dictionaries, `bcett.byml.zsdic` for a frame that names none), its own BYML reader finds each one's
`Obj_Heart_Container` placement id, `game.flags.placement` reads their flags every 2 s, and `player.provideStat`
gives the count to the core's map refresh (`game_core::travel`), which makes the pieces of heart from it; its BYML reader
and count are the native ones', their tests its parity test (`test/parity.test.ts`, the native tests' cases and
fixture). Skip title screen is TypeScript over the engine's title skip, armed at `game_init` by its manifest's `system.titleSkip` (`api::title_skip`: the title graph served changed by
`content::ainb::title`, the save picked by `game_core::title`, #2464's and #1577's way): no presses, no sites. Its Skip opening is two `rules.skips` of the
opening's events, which leave their timelines (`Dm_Kokiri_0000`, `Dm_Kokiri_0030`, the only ones they start) unstarted
as the core's own opening skip did. Damage taken is TypeScript over one last rule of `rules.damageTaken` (`last`: after the other mods' rules, at both of
the game's writes of Link's life; its parity with the native mod on written hits in the commit before its crate went),
gated on the Cheats mod's Debug tools through `"reads"`. Field of view is TypeScript over `longshot/camera`'s `setFovScale`, a factor the core's lens at `camera.lens` applies
(`game_core::camera::lens`; its parity with the native lens on written hits in the commit before its crate went). Text speed
and size went first: `rules.toml` on
`text.letterStep` (a scale and a keep), its parity with the native handler on written hits in the commit before its
crate went, and kept by game-sites' tests of the same file.

**No back doors.** A system mod reaches the game only through `api` and the permissions it declares. When one needs
something the API lacks, the API grows: a service method with its schema entry, so a script mod can do the same.

## The undo journal

One journal, `api::journal::Journal`, records every effect of every API call that changes something outside the mod
itself, for every mod, system mods included. **Turning a mod off undoes everything it did.** An entry is one of two
kinds:

- **A write to the game's saved state** (a flag, an item, a placement's flag, a memory write): its place, the value
  before and the value the mod wrote. These follow the game's saves as the C journal did: a save asked marks what was
  made so far, written makes it saved, and a save loaded drops what was not saved. Turning the mod off puts back its
  unsaved writes at the next frame's writes, each only where the game still holds what the mod wrote. Every stop does
  so (the player's switch, faults, a failed start, a reload); the Mods tab's page of a mod that is off says what its
  stop undid, left and kept (`Counts::undone`, `left`, `saved`: `loader::tab::changes_text`).
- **A live effect** (a site handler, a data rule, a published table's part, a setting row, a post-process pass, a
  claim, a camera override, a pause or HUD hide, a UI tree, a world shape, a timer, a subscription, a spawned actor):
  a typed `Live` value whose undo is total. Turning the mod off undoes them all at once, newest first.

A service never keeps a mod's effect anywhere but in the journal and in its own per-mod state that the journal's undo
clears. Hot reload is a stop and a start through the same path, so it is uniform: every mod, every kind of effect.

## Settings

Every setting, the game's own included, is declared in a mod's `mod.toml` (`settings`), read by one reader
(`api::manifest::setting::read`, the fields of `docs/modding/settings.md`) and made a `SettingDecl`
(`api::settings::decl::decl_of`): a script mod's at its start, a built-in Rust mod's at its registration. There is no
built-in-only path: `store`, `place`, `presetExempt`, `shownIf`, `hints` and `defaultText` are any mod's, so a TypeScript
mod's row in the Insert menu, kept in `longshot_options.ini`, is a Rust mod's (a button, and until input movies name
settings by key `legacyId`, are a system mod's alone):

```rust
pub struct SettingDecl {
    pub key: &'static str,          // the line in longshot_options.ini, or the id in mod.toml
    pub kind: SettingKind,          // Toggle, Choice{choices}, Slider{lo, hi, step}, Number, Text{max}, Color, Keybind
    pub default: SettingValue,
    pub label: &'static str,
    pub help: &'static str,
    pub section: Section,           // its place: tab, heading, after/before a key, order
    pub restart: bool,
    pub preset_exempt: bool,
    pub store: Store,               // Options (longshot_options.ini), Run, or the scope's: global, profile or save
    pub legacy_id: Option<u16>,     // the old HOS_OPT_* number, for input movies recorded before
    pub shown_if: Option<Cow<str>>, // shown only while this other setting is on
    pub format: Format,             // a slider's text: its unit ("%"), the default's own text ("100% (original)")
}
```

- **Keys never change.** A system mod's setting keeps today's key exactly, so `longshot_options.ini` reads the same and
  `tests/test_menu_ini_keys.py`'s FROZEN stays as it is. Settings with `Store::Options` are kept in the options file
  through the host, as today.
- **The `HOS_OPT_*` ids go away** on the game side: code reads a typed setting by key (`cx.settings().get::<bool>("sprint")`).
  `legacy_id` is kept only so an input movie that recorded an option change by number still replays.
- **The menu.** Each game row's declaration says its place (tab, section, `after`/`before`, order); each row's
  data (key, label, help, kind, range or choices, section, `after`/`before`) goes to the renderer through `game.h`
  (`GameSettingRow`, `game_setting_row`, its default included for the bug report's changes), with a getter, a setter
  and the value's text in the setting's `Format`. (#2411's `GameMenuRow`s,
  `game/menu/rows.c`'s static rows with an option id, are gone: those rows are the system mods' settings.) The renderer
  only draws, through `MkwVkHost`'s game entries (version 49). A row that needs ImGui of
  its own (the Mods page's list) stays drawn by the renderer, its data through `game.h`.
- **The renderer's own settings, declared.** The other way round, the renderer declares every row of its Insert menu
  (`MkwVkRenderer`'s `renderer_setting_*`, version 57: key, kind, label, help, range or choices, page and section, in the
  menu's order, the game's rows among them) and keeps each row's effect; the **Menu** system mod (`mods/menu`, TypeScript, through
  `longshot/settings-host`) draws them with the mods' UI and sends the player's changes back by key, as the Insert
  menu's body; the contract and what is left are
  [docs/dev/reference/settings-declarations.md](../docs/dev/reference/settings-declarations.md).
- **The engine's settings, the game's (#2434).** The renderer's and the host's settings are declared by the area mods
  (`game/mods/<area>`, [settings.md](../docs/modding/settings.md#the-engines-settings)) with their FROZEN keys; the game
  reads and writes `longshot_options.ini` (`longshot-game` `options_store`: lines kept in place, values by codec, the
  old files' moves); the renderer reads a typed snapshot, `LsSettings` (`game/settings_abi.h`, generated by `schema-gen`
  from the built-in native mods' `mod.toml`: every setting with an `"abi"`, the area mods' and an optional mod's such as
  `system/hdr`'s, which read their declared defaults while that mod is off), through one call (`MkwVkRenderer.settings_apply`, version 71), and reports what it
  alone knows (`capabilities`, `renderer_status`: `game/settings_caps.h`). Steps a to c are in; the switch of the file's
  owner and the menu's reading (d to f) follow, then input movies by key and texts as fields (g, h): until then
  `api::settings::AREA_SETTINGS_LIVE` is off and the renderer's rows stand.
- **Published values.** Site handlers on other threads read a setting through a `Published<T>` (an atomic the settings
  service stores on each change), never through the service.

## The script engine

`script::Engine` is the boundary between the API and an interpreter:

```rust
pub trait Engine {
    type Runtime: Runtime;
    fn create(&self, limits: &Limits, host: RuntimeHost) -> Result<Self::Runtime, EngineError>;
}
pub trait Runtime {
    fn run_entry(&mut self, path: &str, deadline: Deadline) -> Result<(), Fault>;
    fn call(&mut self, callback: CallbackId, args: &[Value], deadline: Deadline) -> Result<Value, Fault>;
    fn heap(&self) -> HeapStats;
    fn collect(&mut self);
    fn interrupt_handle(&self) -> InterruptHandle;   // Send: the watchdog asks the interpreter to look at its deadline
}
```

The only engine is QuickJS-ng, reached through our own bindings (`script::qjs::sys`, plus a small C shim for the
header's inline functions), so we control the heap limit (our allocator, charged per mod), the interrupt (a CPU-time
deadline, polled every 10,000 steps, with a watchdog for long builtins), stack limits and source maps. The API's
functions reach a script through the generated tables in `api::bindings`: the engine converts its values to
`api::Value` and back, and never knows a service. Every budget and limit of the C (`modrt_internal.h`) keeps its value.

TypeScript is compiled with oxc 0.157.0 with the C build's options (ES2023, JSX automatic from `longshot/ui`, a source
map), behind `script::ts::compile`, and the builder's `mod test` compiles with the same module.

## Mods need no Node

A mod's author needs the builder and nothing else: its `mod` command (the crate `modtool`, `Longshot.exe mod ...`)
makes, checks, formats (`mod-format`), types, tests, packs, publishes and runs a mod, and installs mods from sources, on
the game's own crates (`api`'s manifest reader, `script` for TypeScript and the engine, `content` for packages and
assets). `mod test` runs a mod's tests on the game's own script engine and API services, with the game under them faked
in Rust (`modtool::testing_game`), so a test runs on the engine the mod will run on. Node is never needed; a package
from npm is vendored into the mod (`mod vendor`). A new tool goes into `modtool`, not into Node.

## The post-process interface

The renderer draws post-process passes; the game decides which. Every one is a mod's: a screen effect at a point of the
gameplay upscale (`gfx.effect`) or an output effect at present (`gfx.outputEffect`), Longshot's own CRT filter and
colour-vision correction among the latter. `game/game.h`:

```c
typedef enum { GAME_PASS_SHADER = 3, GAME_PASS_OUTPUT_FX = 4 } GamePassKind;
typedef enum { GAME_PASS_BEFORE_UPSCALE = 0, GAME_PASS_AFTER_UPSCALE = 1, GAME_PASS_OUTPUT = 2, GAME_PASS_PRESENT = 3 } GamePassPoint;
typedef struct {
    uint64_t id;                 /* stable while the pass lives */
    uint32_t kind, point;        /* GamePassKind, GamePassPoint */
    int32_t order;               /* lower first at one point */
    const char *code;            /* its GLSL fragment source (UTF-8) */
    const uint32_t *spirv;       /* its SPIR-V, checked against the effects' template */
    const uint8_t *block;        /* its params' push constant block */
    /* ... */
    uint32_t step, steps, hdr, when;   /* GAME_PASS_OUTPUT_FX: one entry a pass, listed together under the effect's id */
    const GameOutStep *out;      /* GAME_PASS_OUTPUT_FX: the pass's image (size, format), its inputs, the renderer's params */
} GamePass;
typedef struct { uint64_t generation; uint32_t count; const GamePass *passes; } GamePassList;
/* The passes to draw this frame. Any thread; the list stays valid until the generation changes twice. */
const GamePassList *game_post_passes(void);
```

The CRT and colour-vision system mods (`game/mods/crt`, `game/mods/colour-vision`) are output effects through the public
`longshot/gfx` (`ModApi::gfx`, the code a script mod's `gfx.outputEffect` reaches), their shaders in their folders
(`effects/*.glsl`; their `.glsl.spv` compiled when Longshot is built, `scripts/shaders.py mods`, into `gen/shaders/mods`,
and installed beside them under the system mods' trust hash). They stay Rust mods only because
their settings are Insert-menu rows with options-file lines (`crt_filter`, `crt_lines`, `colour_vision`, frozen in
`tests/test_menu_ini_keys.py`), which a script mod's settings have not. The renderer has no CRT or colour-vision pass,
and no fixed pass kind of a system mod's.

**What stays the engine's**, and why:

- **Present and capture routing** (`gpu/vk/vk_replay.cpp`'s present, the headless frames and shots, the bridge's
  captures; `vk_framegen.cpp` `framegen_scale`): where the finished picture goes is the renderer's, and it routes through
  the output effects generically (`fx_output_on`, `fx_output_any`, `fx_output_run`), not by any mod's setting. A mod
  cannot place a pass at the swapchain itself, nor change what a shot or the bridge captures: it gets the stage.
- **The HDR pass's nits stage** (`framegen_hdr`: `hdr_encode.comp`'s `HDR_NITS` variant, the output effects that take
  nits, `hdr_pq.comp`): the SDR-to-HDR expansion, the contrast grade, Native's decode and the PQ encode are the
  renderer's HDR rows'. Colour vision's correction in nits is no longer fused into it: it is the mod's pass over the
  nits image, so Expanded and Native HDR are corrected by the same shader the SDR picture is.
- **The Insert menu's own palette correction** (`vk_paint.cpp`, `gpu/vk/colour_vision.h`'s CPU `correct_srgb`): the
  menu is drawn after every output effect, by the renderer, so no mod's pass can reach it; it reads the colour-vision
  mod's `colour_vision` setting (`menu_colour_vision_mode`) while that mod's effect runs (`fx_output_ran_of`).
- **Bypassing an SDR effect on Native HDR**: an output effect without `hdr` is not run on the game's own PQ codes
  (`unsupported`, saying so); the CRT mod reads `gfx.renderer().nativeHdr` to put its "Bypassed: Native HDR" hint on
  its row (`settings.setHints`, any mod's).
- **A picture the game presents in an sRGB format** reaches the scale pass and the output effects decoded (as it reached
  the renderer's CRT filter); the game presents UNORM pictures, which they see as the display shows them.

## Still to port (now built)

The parts of the mod API the first port left out, designed here before they were built. All nine are built now; each
part's design stays as it was written, with what was built (and what changed from it) in its *Built* lines and in the
"Changed from the C" notes. What a part still lacks is a stand-in in `game/README.md`. The players' guides
(`docs/modding/`) are the contract: every limit, error and order below is theirs or the C's, unless a line says
"Changed from the C". Each part names its module, its state, its threads, its new `game_host.h` and `game.h`
functions (exact C), and what it deletes. The C named is the mod API branch's (`host/modapi/`, `host/broker_net.c`,
`host/mod_watch.c`, `host/game/pad.c`), read for the behaviour; only host C (the network engine, the folder watch, the
pad hook) comes into this tree, and then as the host's.

What the parts share:

- **The engine's new methods** are `api::script::ScriptHost`'s, each with a default that does nothing (as the ones
  there), so `api` builds before `script` takes them. `NativeSpec` members are added to `script::NATIVES` as their
  service side lands; the sources' tests for a missing member then pass by themselves.
- **`CallHost` grows two methods**, which the engine implements for the running call: `fn charge(&mut self, bytes:
  usize) -> Option<HeapCharge>` (bytes counted against the calling mod's heap, `None` when they do not fit; the
  `HeapCharge` gives them back when dropped, from any thread: it holds an `Arc` of the mod's `HeapCounter`) and `fn
  fault(&mut self, at: &str, what: &str)` (a fault of the calling mod's, counted as a thrown error is, without
  throwing).
- **A native member that answers with a promise** (`load`, `call`, `netConnect`, `netFetch`) makes it with
  `cx.host.promise()`, and the together step settles it. `NativeSpec` gains `rejects: bool`: set, an `Err` the call
  returns is a promise rejected with it in the caller's runtime (its reactions this callback's jobs), not a throw, so a
  `mod:` import's function always answers a promise, as `together.c`'s `rejected_now` did.
- **The together step** (`Services::together_step`) runs in `Services::frame` after `game_events_step`, and the UI's
  `ui_update_end` after it. *Changed from the C's Rust port:* the writes, memory and actor-writes steps and the
  journal's frame move to after `ui_update_end`, where the C's `on_update` had them, so what an export, an event's
  listener or a flush asks to write is made in the same frame.
- **A mod's stop** (`Services::mod_stopped`) calls each new service's `*_gone(id)`, which clears its per-mod state;
  everything a mod set up that outlives the call is a journal `Live`, undone with the rest.

### 1. Mod-to-mod exports and calls

*Ported* (`api::services::together`, `script::export`, `script::natives`, `script::modules`), as below but for these
departures, each for the reason given: `ScriptHost` also gains `heap_charge(id, bytes)` (an answer queued is charged to
its caller's heap, as `together.c`'s `q_charge` did, and the service has no heap of its own to reach) and `workers`
(the step delivers the workers' messages, which `QuickJsHost` had only as an inherent method); `together_answer` takes
the answer's `HeapCharge` as a third argument (the reaction that answers runs in the callee's runtime, which finds the
caller's heap; the service cannot); `import_ok` takes the importer's `Context` (the worker's and the content module's
refusals are the service's, as the rest); `HeapCounter` moved from `script` into `api::call` (`HeapCharge` holds one,
and `api` does not depend on `script`); a `mod:` module is `ModuleKind::Own` (the qjs layer's name for a synthetic
module with no `default`). A native member's object or list argument is a structured value (`Value::Json`, a list's
trailing `undefined`s left out); one the adapter refused reaches the service as `Value::Text` with why, which the
service refuses in its own words (`ModCallError` `value` for a call, `ArgumentError` for an event or an entry).
`netLimits`, `ipcLimits` and `ipcPid` are the engine's own members, as `caller`: a worker's together source reads them
when it is made, with no services.

`api::services::together` (`together.rs`), its state `TogetherService` in `Services::together`
(`RefCell`, main thread):

```rust
pub(crate) struct TogetherService {
    queue: VecDeque<Queued>,                 // calls, answers and loads, in the order made
    later: VecDeque<Queued>,                 // those whose caller's frame budget was spent: first next frame
    emits: VecDeque<Emit>,                   // events emitted, in order
    registries: Vec<Registry>,               // by name; Longshot's seven made at the start
    awaiting: BTreeMap<u64, Awaiting>,       // exports whose answer is a promise still pending, by key
    mods: BTreeMap<ModId, ModTogether>,      // listens, emits this frame, live keys of its entries
    resolved: BTreeMap<ModId, Arc<ModManifest>>,   // what an import or a call links against (below)
}
pub enum Queued {
    Call { caller: ModId, callee: ModId, name: String, args: Json, promise: u64, raw: bool,
           charge: Option<HeapCharge> },
    Answer { caller: ModId, callee: ModId, name: String, promise: u64, result: Result<Json, ApiError>, raw: bool,
             charge: Option<HeapCharge> },
    Load { caller: ModId, callee: ModId, promise: u64 },
}
```

A failed call's `ApiError` is a `ModCallError` (fields `mod`, the callee, and `reason`: `not-running`, `no-export`,
`value`, `threw`, `refused`; `ApiError::mod_call(callee, reason, message)`), or the API's own error the export threw
(by its `name`, but `HostError` and `ModCallError`), its class and fields kept.

**Values cross as JSON text.** A call's arguments (an array, a trailing `undefined` left out, at most 16), an answer
(`undefined` is `null`), an event's data and a registry entry are converted by the adapter as any API value (the
storage's rules: no function, class instance, `Map` or `undefined` inside) and written as `api::value::Json`, at most
`VALUE_BYTES` (256 KiB). The receiving runtime parses the text itself (`JS_ParseJSON`): no `Value` tree is built on the
way. A value refused is `ModCallError` `value` for a call or an answer, `ArgumentError` for an event or an entry.

**The native members** (group `Together`, each refused in a worker with `ContextError` "longshot/mods X: a worker has
no mods API", as `CallCx::main` does): `load(id)` and `call(id, name, args)` return a promise (`cx.host.promise()`);
`listen(name, on)`, `emit(local, data)`, `regAdd(name, entry)` (the entry's number), `regRemove(name, n)`,
`regList(name)` (`[{mod, entry}]` in load order, then the order added), `regWatch(name, on)`. The engine's own
`caller()` is the calling mod's id while an export runs (`ModState::caller`, set for its synchronous part), and
`callerHas(p)` asks `Services::holds_by_name(caller, p)` (a `net:<origin>` too); both answer as now outside a call.

**`mod:` imports.** `script::modules` resolves `mod:<id>` through `Services::import_ok(importer, id) ->
Result<Vec<String>, String>`: refused in a worker and in the content module, and unless `id` is a required or unordered
dependency of the importer's manifest, or an optional one on a system mod (the build's table: its exports are known
while it is off); the answer is the callee's `exports`. The module is synthetic (`ModuleKind::Synthetic`), each export a
function of the import's id and name over the `call` path. `resolved` holds the manifest of every mod the resolver
chose and of every system mod of the build's table, set by the loader after each resolve
(`Services::set_resolved`).

**Two runtimes on one thread.** The step crosses runtimes through these new `ScriptHost` methods; the service holds no
borrow across them:

```rust
/// What is left of a mod's budget for what it asks of other mods: min(CALLBACK_NS, MOD_FRAME_FAULT_NS - its frame's
/// time), 0 when spent.
fn caller_left_ns(&self, id: &ModId) -> i64 { 0 }
/// An export called in the callee's runtime, under `budget_ns`, with `caller` set; its time moved from the callee's
/// frame to the caller's, and a fault for time or memory (in the call or in its answer's conversion, at least 1 ms
/// left for that) charged to the caller ("a call of another mod's export").
fn export_call(&mut self, main: &MainThread, services: &mut Services, call: &ExportCall<'_>) -> ExportOutcome {
    ExportOutcome::NotRunning
}
/// A promise of `id`'s settled now (a `Value::Json` parsed in its runtime, `Value::Bytes` made a `Uint8Array`), its
/// reactions run under the callback budget. `false`: `id` is not running.
fn settle_now(&mut self, main: &MainThread, services: &mut Services, id: &ModId, promise: u64,
              result: Result<Value, ApiError>) -> bool { false }
/// `ns` of CPU time moved onto `id`'s frame (what the step spent on its behalf: an emit's copies).
fn charge_ns(&mut self, id: &ModId, ns: i64) {}

pub struct ExportCall<'a> {
    pub caller: &'a ModId, pub callee: &'a ModId, pub name: &'a str, pub args: &'a Json,
    pub key: u64,          // names the call while its answer is a pending promise
    pub budget_ns: i64,    // caller_left_ns(caller)
}
pub enum ExportOutcome { Answered(Result<Json, ApiError>), Pending, NotRunning }
```

`ExportCall::key` names the call when its answer is a promise still pending: the engine attaches `then` reactions in
the callee's runtime that call `Services::together_answer(key, result)` when it settles (a job, on the main thread, the
services lent), which queues the answer while `awaiting` still has the key. The export is read from the entry's
namespace (`ModState::exports`); none there is `no-export`, a throw is `threw` (or the API's own class it threw), a
fault of the callee's own is `threw` with its stop's reason.

**The step** (`together_step`): the network's events (§2), then the workers' messages (`scripts.workers`, moved here
from `runtime::frame`), then at most 8 rounds while anything waits. Each round delivers the emits in order
(`scripts.deliver(to, "event", [name, data, from])`, the listeners in load order), tells each watcher of a registry
that changed (`"registry", [name]`), then runs the queue: a call goes to `export_call` with `caller_left_ns(caller)`
(0: it waits in `later`), an answer to `settle_now` (its caller's budget spent: `later`), a load settles with the
callee's export names or `null`. What a round's callbacks emit, change or call is the next round's.

**Fault charging.** The caller pays: an export's CPU time, its answer's conversion (a getter, a `then`), and the copy
of an emit to each listener (the step times each `deliver` and gives it to the emitter with `charge_ns`). A call or an
answer of a caller with no budget left waits for its next frame. What waits in the service (a call's arguments, an
answer, an event's data) holds a `HeapCharge` of its sender's, given back when it is delivered or dropped.

**Game data stays on the PC** (spec 12.5). `Services::raw_data(id)`: its manifest holds `memory.read` or `romfs.read`
(in either list). `Services::has_net(id)`: granted any origin, `net:*`, or a permission whose `off_pc` is set. A call
from a raw mod to a net mod, its answer or error to a net caller (text and fields dropped), its events to a net
listener and its entries to a net lister are refused (`ModCallError` `refused`, or not delivered).

**A mod's stop.** `regAdd`, `listen(on)` and `regWatch(on)` each make a journal `Live` whose undo takes the entry, the
listen or the watch away (marking the registry changed); `regRemove`, `listen(off)` and `regWatch(off)` end it with
`live_done`. So the journal takes a stopped mod's registrations down with its other effects. `together_gone(id)`
clears what is queued: its own calls, answers and emits dropped (their charges with them), calls to it and awaited
answers from it answered `not-running` ("X stopped before it answered"), its `mods` entry gone. Its exports go with
its runtime: a later call is `not-running`. A registry it made stays (other mods' entries in it).

| Limit | Value | Error |
|---|---|---|
| a call's arguments, an answer, an event's data | 256 KiB as JSON | `ModCallError value`, `ArgumentError` |
| a registry entry | 64 KiB as JSON | `LimitError` |
| calls, loads and connections waiting for an answer, a mod | 256 (`script::limits::PROMISES`) | `LimitError` |
| events a mod emits a frame; event names it listens to | 256; 256 | `LimitError` |
| registries in all; made by one mod | 4096; 16 | `LimitError` |
| a mod's entries in one registry; in all registries | 256; 1 MiB as JSON | `LimitError` |
| arguments of a call | 16 | `ArgumentError` |
| rounds a step | 8 | (the rest wait) |

Names: an event's or registry's own part is a lower-case letter, then letters and digits, at most 64; a full name is
`<owner>/<name>:<local>`; Longshot's registries are `keybinds`, `hud`, `markers`, `commands`, `items`, `locations`,
`actors`. A mod's registry exists once it adds to it or watches it (`ArgumentError` "no such registry" before).

The engine reads four of Longshot's (`api::services::shared`, spec 9.8's "The game resolves"): `keybinds` with every
running mod's keybind settings (their clashes by key or by chord as a set), `commands` (the palette: a command run is an
`Edit::Command` from the Mods tab, checked against the entry as it is and delivered first in the next together step,
`"command", [id, args]`), `hud` (labels for the mods' HUD roots; the player's place for a root is kept in its mod's store
as the host setting `$hudLayout` and applied where the UI's snapshot is built) and `markers` (the marker layer, made into
world-layer shapes when its entries or the map change and published with the mods' shapes by `gfx_step`). The Mods tab
sees them in `TabSnapshot::shared`, built at each publish of the tab. A malformed entry is left out of what the engine
resolves, never refused at `add()`: the registries stay lists of values any mod reads.

### 2. The together step's network and IPC

*Ported* (`api::services::net`, `host_sys::net`, `host/net_link.c`, `host/broker_net.c`), as below. The IPC endpoint
grammar and match are `host/ipc_endpoint.h`'s, ported into `manifest::permission` (`ipc_pattern_ok`,
`ipc_endpoint_check`, `ipc_endpoint_matches`), with `headers_ok` and `method_ok` beside `origin_of`: the manifest
reader, the service and the engine agree. `hos_net_finish` (`host/net_link.c`, host-internal) is what
`hos_close_finish` calls to close the link and wait for the engine.

`api::services::net` (`net.rs`): the game's side of `longshot/net` and `longshot/ipc`, over the host's engine.
`NetService` in `Services::net` (main thread):

```rust
pub(crate) struct NetService {
    conns: BTreeMap<u32, Conn>,              // by the game's number (never 0), every mod's
    mods: BTreeMap<ModId, NetMod>,           // its number for the engine, granted, the rate windows, ipc tries
    gone_until: i64,                         // the engine went: no link before this (now + 10 s)
}
struct Conn { owner: ModId, kind: Kind, promise: u64, opened: bool, dead: bool, url: String, fetch: Option<Fetched> }
struct NetMod { no: u32, granted: bool, second: i64, sent: usize, ipc_second: i64, ipc_sent: usize,
                tries: VecDeque<i64> }   // the last 40 connects' times (ms)
```

Its natives (group `Together`, refused in a worker with `ContextError`): `netConnect(url, protocols)` and
`netFetch(url, method, headers, body, timeout)` (promises), `netSend(conn, data)`, `netClose(conn, code, reason)`,
`netLimits()`, `ipcConnect(endpoint)` (a number at once, no promise), `ipcSend(conn, bytes)` (`false` once closed),
`ipcClose(conn)`, `ipcConnected(conn)`, `ipcLimits()`, `ipcPid()` (`std::process::id()`). `has("net")` is
`hos_net_available(HOS_NET_WEBSOCKET)`, `has("ipc")` is `hos_net_available(HOS_NET_IPC)`. The checks are the C's
(`net.c`): the origin granted (`permission::origin_of`; else `PermissionError` with `net:<origin>`), the scheme
(`wss:` for connect, `https:` for fetch; else `ArgumentError`), the headers and method (`bnet_headers_ok`,
`bnet_method_ok`, ported beside `origin_of`), the limits, `ipc` held with the endpoint declared
(`permission::ipc_pattern_ok` and its match). A grant is sent before a mod's first connection and again when its
grants change (`Services::net_regrant(id)`, from the permission service).

At the together step `net_step` polls at most 512 events (`hos_net_poll`), settles promises with `settle_now` and
delivers the rest (`net-message` (conn, text, bytes), `net-close` (conn, code, reason, error), `ipc-open`, `ipc-data`,
`ipc-closed`), as `net.c`'s `on_event`. The engine gone (`-1`): every connection ends (`net-close` 1006 or a rejection
`unavailable`, `ipc-closed`), every grant is marked unsent, and no link is asked for for 10 s. `net_gone(id)` closes
its connections (1001, "the mod stopped") and withdraws its grant (`hos_net_grant` with nothing).

| Limit (per mod) | Value | Error |
|---|---|---|
| sockets and requests at once | 8 | `LimitError` |
| a message, a request's or a response's body | 1 MiB | `LimitError` |
| bytes sent a second | 1 MiB | `LimitError` |
| a URL; request headers | 2048 bytes; 16 KiB | `ArgumentError` |
| a fetch's timeout | 30 s by default, at most 120 s | (clamped) |
| a protocol | a token of at most 63 bytes, 16 of them | `ArgumentError` |
| IPC connections; a send; bytes a second | 4; 64 KiB; 256 KiB | `LimitError` |
| IPC connects | 40 in 10 s; each waits 2 s | `LimitError` |

`NetError`'s fields are `url` and `reason`: `refused`, `address`, `redirect`, `failed`, `timeout`, `limit`,
`not-text`, `unavailable` (`HOS_NET_E_*` by name).

**The host's side.** `host/broker_net.c`, `broker_net.h`, `broker_net_frame.h` and `ipc_endpoint.h` come from the mod
API branch unchanged but for one line: `bnet_ipc_allowed` reads the build's system mods' endpoints from
`game_system_ipc` (below) instead of `modapi/system_mods.h`. `broker_grants.c/h`, the bound of a grant by the mod's own
`mod.toml`, came with the process sandbox (`docs/dev/reference/sandbox.md`): it reads the manifests and packages through
the game side's readers (`game.h`'s `game_manifest_net`, `game_package_manifest`, `game_mod_id_valid`), and calls
`bnet_origin_of` once `broker_net.h` is in the tree. `host/broker.c` and `broker_windows.c` serve the net channel only
then (`BROKER_HAS_NET`, from `__has_include`: drop it once the engine lands). The engine reads the game's
messages on one thread and runs each connection on a thread of its own: TLS by the system's libcurl on Linux (loaded
with `dlopen` at the first use, curl 7.86 or later for WebSockets; each host's checked address pinned with
`CURLOPT_RESOLVE`), WinHTTP on Windows (8 or later); IPC over `AF_UNIX` sockets on Linux and named pipes on Windows,
with no TLS library. It checks every rule again whatever the game asks. When the sandbox confines the game the engine
runs in the broker process and the game has no network; otherwise on a thread of the game's. A new
`host/net_link.c` holds the one link and gives the game these (`game_host.h`):

```c
/* ---- the mods' network and local IPC (host/net_link.c, over host/broker_net.c's engine). Called by the game side at
   the acquire phase, one call at a time; none waits on the network. The link to the engine is opened at the first
   grant or open (the broker's channel in a confined game, else the in-process engine's thread), never before. Strings
   and bytes given are copied before the call returns */
enum { HOS_NET_FETCH = 0, HOS_NET_WEBSOCKET = 1, HOS_NET_IPC = 2 };
enum { HOS_NET_OK = 0, HOS_NET_E_REFUSED = 1, HOS_NET_E_ADDRESS = 2, HOS_NET_E_REDIRECT = 3, HOS_NET_E_FAILED = 4,
       HOS_NET_E_TIMEOUT = 5, HOS_NET_E_LIMIT = 6, HOS_NET_E_UNAVAILABLE = 7 };
enum { HOS_NET_EV_OPENED = 1, HOS_NET_EV_DATA = 2, HOS_NET_EV_CLOSED = 3 };
typedef struct HosNetEvent {
    int type;                  /* HOS_NET_EV_* */
    uint32_t conn;
    int result;                /* HOS_NET_OK or HOS_NET_E_* */
    int status;                /* (OPENED, a fetch) the HTTP status */
    int code;                  /* (CLOSED, a WebSocket) the close code, 1006 when not closed cleanly */
    int binary;                /* (DATA) a binary message (an IPC connection's bytes always are) */
    char *url, *headers, *protocol, *reason;   /* the host's, or NULL: headers "name: value\n", names lower case */
    uint8_t *data;             /* (DATA) the host's */
    size_t len;
} HosNetEvent;
/* Whether that kind can be had here: 1 or 0 (a fetch or a WebSocket needs libcurl or WinHTTP, or the broker) */
int hos_net_available(int kind);
/* What mod (the game's number, never 0) may reach: its id ("owner/name"), any origin, net.lan, its granted origins
   ("wss://host[:port]", lower case) and its IPC endpoints' patterns; n 0 and any 0 withdraws it. The broker holds it to
   the mod's own mod.toml (a raw-data manifest is granted nothing). 1 sent, 0 no engine */
int hos_net_grant(uint32_t mod, const char *id, int any, int lan, const char *const *origins, int norigins,
                  const char *const *ipc, int nipc);
/* A connection: kind, url (an endpoint for IPC), a fetch's method, headers and body, a WebSocket's protocols ("a, b"),
   timeout_ms (a fetch's whole request, a handshake, an IPC connect). 1 sent (an OPENED event answers), 0 no engine */
int hos_net_open(uint32_t mod, uint32_t conn, int kind, const char *url, const char *method, const char *headers,
                 const char *protocols, const uint8_t *body, size_t body_len, uint32_t timeout_ms);
/* A WebSocket message or an IPC connection's bytes, queued in order: 1, 0 no engine */
int hos_net_send(uint32_t conn, int binary, const uint8_t *data, size_t n);
/* A connection closed (a WebSocket with code and reason, at most 123 bytes; a fetch abandoned): a CLOSED follows */
int hos_net_close(uint32_t conn, int code, const char *reason);
/* The next event without waiting: 1 (*ev filled: free it with hos_net_event_free), 0 none now, -1 the engine went
   (once: every connection with it, and no new link for 10 s). Every connection's events end with one CLOSED */
int hos_net_poll(HosNetEvent *ev);
void hos_net_event_free(HosNetEvent *ev);
```

The game side copies an event's strings and bytes and frees it at once. `hos_close_finish` closes the link and waits
for the engine's threads (at most 2 s, `bnet_shutdown`): the game side has no shutdown call. `host-sys` binds them as
`host_sys::net` (`available`, `grant`, `open`, `send`, `close`, `poll -> Poll::{Event(NetEvent), None, Gone}`), its
`fake` an in-memory engine a test scripts.

**The sandbox's rule.** A manifest holding raw game data (`memory.read`, `romfs.read`) with a way off the PC (`net:`,
`net.lan`, `ipc`, `discord.status`) is refused by the manifest reader (as now); values never cross from a
raw mod to a net mod (§1); the broker's engine, reading each mod's `mod.toml` itself, grants such a manifest nothing.
A confined game reaches the network only through the broker.

`game.h` gains, for the engine (the broker too: it is the same binary, and reads the table, not the game's memory):

```c
/* The build's system mods' IPC endpoints' patterns (their mod.toml's "ipc"), the only endpoints the network engine
   opens: pattern i (static), 0 past the last. Any thread, any process */
int game_system_ipc(int i, const char **pattern);
```

### 3. The UI channel, the inspector and the switches

**The UI.** The first port's UI service (`api::services::ui`, its snapshot block `gpu/vk/modui_snapshot.h` and
`game_ui_snapshot`/`game_ui_post`, drawn by the renderer's `vk_modui.cpp`) is gone: UI replaced it ("The mods' UI in
Rust", below). Its natives (group `Ui`: `commit`, `onEvents`, `requestFlush`, `measure`, `project`, `hideGameHud`) are
UI's (`api::services::ui`).

**Images.** An Image's `src` or a canvas's image names a PNG of the mod's folder. One decoding thread
(`lsmod-images`, made at the first image, `hos_thread_background()` at its start) reads and decodes with
`content::assets::png::decode_rgba` (`api::services::images`); the main thread takes results at the frame's end, so a
frame's view of an image never changes. A file past 4 MiB, a side past 2048, an image past 4 MiB decoded, a missing file or not a PNG fails
(its place shown, logged once), not refused; 64 files a mod, 16 MiB decoded a mod (the image that would pass it fails).
The frame that lists an image holds its pixels (`Arc<[u8]>`) until it is let go. `game_host.h` gains:

```c
/* (host/hos_thread.c) The calling thread runs below the game's: below normal priority on Windows, nice 10 on Linux */
void hos_thread_background(void);
```

**The inspector, `logs`, `restart`, `setEnabled`, `reload`.** `api::services::inspect`, natives of group `Together`:
`inspect()` and `logs(id)` (`mods.inspect`), `restart(id)`, `setEnabled(id, on)` and `reload(id)` (`mods.control`);
both permissions are a system mod's alone (`PermissionError` otherwise; the loader refuses a player's mod that asks).
Its state:

- **the last lines** (`LogRings`, an `Arc<Mutex<..>>`, any thread: a worker's lines are its mod's): 64 mods, 50 lines
  each (4000 in the test mode), 240 bytes a line cut at a character's start, at most 100 a second a mod; fed by the
  `log` service and the engine's `InspectLog` (faults and stops). The control bridge's `mod_logs` reads the same rings.
- **the view** (`InspectView`): each row of the loader's (state, why, system, required, live, `canRestart`,
  `canReload`), the script's numbers (`QuickJsHost::stats` and `inspect`: frame times, history, faults, warnings,
  `lastSlow`, heap, subscriptions), its UI's nodes and its claims, set by `longshot-game::runtime` after the loader's
  frame, and only while a mod holding `mods.inspect` runs. `inspect()` gives the same frozen value for the rest of a
  frame (`cx.result_key`).
- **the asks** (`ControlAsk::{Restart(id), SetEnabled(id, on), Reload(id)}`), queued and taken by
  `longshot-game::runtime` after the services' frame: `Loader::restart`, `Loader::control_set`, `Watch::request`
  (§4). An id the loader has no row of is `ArgumentError`; a reload of what is not a folder script mod is refused with
  why.

*Built:* `api::services::inspect`, `longshot-game::inspect`, the natives in `script::NATIVES`. Where it differs from the
design above:

- The log's rings (`LogRings`) replace the log service's own 200 kept lines: one set, shared with the workers' services and
  the engine's `InspectLog`, read by `logs()` and the control bridge. *Fixed on the way:* an eval's reply counted the
  mod's lines by the ring's length, so with a full ring it showed none of the lines the eval wrote; they are counted by
  how many were ever pushed (`LogRings::count`, `lines_since`).
- `reload(id)` queues `ControlAsk::Reload`; `longshot-game::inspect::reload` asks hot reload's watch for it
  (`Loader::watch().request(id)`, made at the next frame's end), a refusal said in the log.
- The World roots' depth test and the world layer's labels are the renderer's (`gpu/vk/vk_world_depth.cpp`,
  `vk_world_layer.cpp`): a World root is tested against the scene's depth at its point (hidden or dimmed behind it), or,
  with `occlude="depth"`, drawn in the scene pixel by pixel. A World root needs `gfx.world` (the spec's 11.6), not
  `ui.hud`: it is drawing in the scene, the world layer's. The Mods tab's page answers `menu_mod_keys` (a mod's keybind
  settings and its debug key) and `menu_mods_debug_closed` (back to the mod's page).

### 4. Hot reload and settling in parts

**The watch.** `api::watch` (`watch.rs`), from `host/modapi/watch.c`. `HOS_MODS_WATCH` stays a switch (an A/B one,
`gpu/vk/switches.def`): `0` off, `poll` a walk every 2 s, else the system's notices. One thread, `lsmod-watch`, made
at the loader's start (with no mods too, so a mod the launcher adds is found), waits on the notices of the profile's `mods/`
and its `profile.json` and sleeps while nothing changes (2026-11-24: the profile's, `LONGSHOT_PROFILE`; the
development mods' folders, `LONGSHOT_DEV_MODS`, are outside it and walked every 2 s: their scripts, served files and
each one's shape; the source mods in the builder's cache never change in place and are not watched, an install or an
update reaching the game through `profile.json`). It places each notice by its path in a table under a
`Mutex` (256 folders): a script folder mod's files (`dev.md`'s rule: not dot files, `node_modules`, nor `src/` or
`test/` at the top unless the entry is there; due once quiet 0.3 s and its files' hash (name, size, time; 4096 files)
changed); a served folder's `romfs/` or `patches/`, or any file of one with a content module (the layers rebuilt);
anything else (a folder made, moved or deleted, a package, `mod.toml`, `exefs/`, `native/`, `sites.toml`, `cheats/`:
the mods looked at again: their code checked against the build's, `code_status`, so a changed code mod asks for
acceptance again or waits for a build, and the Mods tab offers Restart to apply); `profile.json` (read again: the
switches it changed applied while the game runs, mods it adds or removes at the next start). The builder channel's
`profile_changed` event is not read: the game side reads no channel events (only `bc_restart_to_apply`,
`bc_has_channel`), and the watched `profile.json` covers it. An overflow is a look at everything once.
`Watch::frame(&self, main) -> Due` hands the main thread what is due; `Watch::request(id)` (the inspector's Reload,
`mod_reload`), `Watch::all()` (Shift+F8: every watched folder mod; read at the acquire phase from `key_down`, an edge,
never while the input is not the game's) and `Watch::hold(on)` (a co-op room holding the mods) are any thread's.

The OS part is the host's: `host/mod_watch.c` and `mod_watch.h` from the mod API branch, unchanged (inotify on
Linux, `ReadDirectoryChangesW` on Windows; game-free), re-exported by `game_host.h` (`#include "mod_watch.h"`) and
bound by `host_sys::watch`. Its functions, as that header has them:

```c
typedef struct ModWatch ModWatch;
enum { MOD_WATCH_ROOT, MOD_WATCH_LIST, MOD_WATCH_OVERFLOW };
typedef void ModWatchFn(void *user, int what, const char *rel);
typedef struct ModWatchStats {
    int root_notify, list_notify, dirs, overflows;
    int64_t notices, wakeups;
    size_t bytes;
} ModWatchStats;
ModWatch *mod_watch_open(const char *root, const char *list_file, int max_dirs, int force_poll);   /* max_dirs 8192 */
int mod_watch_wait(ModWatch *w, int timeout_ms, ModWatchFn *fn, void *user);   /* the watch thread's alone */
void mod_watch_wake(ModWatch *w);                                                /* any thread */
void mod_watch_stats(const ModWatch *w, ModWatchStats *out);
void mod_watch_close(ModWatch *w);
```

**A reload** (`Loader::reload(main, services, scripts, id, Reason::{Files, Request})`), at the end of a frame: the
mod's `dev.reloading` (order 18, to it alone, `{reason: "files" | "request"}`); its `dev.keep` values taken as JSON as
the instance holds them now (a new `ScriptHost::take_kept(&mut self, id) -> Vec<(String, Result<Json, String>)>`: a
value that cannot be JSON keeps its last copy, logged); then the stop of a switch, without `stopping`, its
writes asked by the `dev.reloading` listener dropped (`writes_drop(id)`); then at the next frame a start from its
files in a new runtime (`script runtime: <id>: reloading (its files changed)`), its manifest not read again, with the
grants of now. `dev.keep` hands the values to the new instance (`Dev::kept`). A failed or stopped watched mod starts
again at its next change. A package replaced is unpacked again and reloaded when its switch is live and its
`mod.toml` the same; otherwise its row says to restart. The layers' rebuild is `content::layers`' (a copy
published), and offers the map's reload: `api::services::reload` (from `reload.c`: the map entered again through its
destination and Link put back; dev mode does it at once).

The control bridge's `mod_reload` (`{"cmd":"mod_reload","mod":id}`) answers `{}` when queued, or `{"code":"refused",
"why"}` for no such mod, one that is no folder script mod (a package or a system mod), or 32 waiting already.

**Settling in parts.** `api::call::Settlements` takes an answer in parts, so no one large answer (a map's placements)
is parsed whole on the main thread:

```rust
impl Settlements {
    /// A part of `id`'s answer, from any thread: `json` is a JSON array whose members follow the parts before it; at
    /// `last` the promise resolves with every part's members. A rejection after parts drops them.
    pub fn part(&self, id: u64, json: Json, last: bool);
    /// The bytes settled and not yet handed to the mods (a reader waits past its own bound).
    pub fn pending_bytes(&self) -> usize;
    /// Told on the main thread: `gone(id)` when a promise is let go unsettled (its mod stopped), `taken()` after a
    /// settle took answers. One pair (the content reader's).
    pub fn set_hooks(&self, gone: Box<dyn Fn(u64) + Send + Sync>, taken: Box<dyn Fn() + Send + Sync>);
}
```

The queue holds `Settled::{Whole(ApiResult<Value>), Part { json: Json, last: bool }}`. The engine's `settle` parses
each part in the mod's runtime and appends its members to the promise's array (defined, not set: no setter runs); each
part counts as one settlement in the frame's 64 or 2 ms. A part that does not fit in the mod's heap rejects the
promise with `LimitError` ("the answer does not fit in the mod's heap (64 MB): ask for less") and lets the parts go.
`longshot-game::reader` sends a map's placements in parts of 64 KiB, waiting while `pending_bytes` is past 8 MiB
(woken by `taken`), and stops a read whose promise is `gone`.

*Built:* `api::watch` (the table, the debounce, the thread over `host_sys::watch`), `Loader::reload` and the engine's
`take_kept`, the control bridge's `mod_reload`, and the parts (`api::call::Settled`, the engine's `settle`, the
content reader). What the design said and the build does otherwise:

- **The public calls.** `Loader::watch() -> Arc<Watch>`; `Watch::request(&self, id: &str) -> Result<(), RequestError>`
  (any thread; `RequestError::NotWatched(id)`, code 1: no folder script mod the watch knows, which covers no such mod,
  a package and a system mod; `RequestError::Full`, code 2: 32 waiting; asking again for one that waits is `Ok` and
  one reload). The inspector's `ControlAsk::Reload` calls it, after its own `ArgumentError` for an id the loader has no
  row of. `Watch::all()`, `Watch::hold(on)`, `Watch::has(id)`; `Watch::frame(&self, main) -> Due { reloads:
  Vec<(String, Reason)>, list, rescan, content: Vec<PathBuf> }`. `Loader::reload(main, services, scripts, id,
  Reason)` is public too, for a caller on the main thread.
- **Where the reloads run.** `Loader::frame` takes what is due after the native mods' frames, before the switches'
  stops (`dev.reloading`, then `stopping`, as orders 18 and 19), and reaps at its end: no edit of
  `longshot-game::runtime`. Shift+F8 is read there, an edge (`key_down` reads every key up while the input is not the
  game's). *Changed from the C:* the loader's frame runs before `Services::frame` in this port, so `dev.reloading` (like
  `stopping` already) fires before the frame's `update`, not after it and the input's events.
- **The engine.** `ScriptHost` gains `take_kept` and `stopped(id)` (whether the `dev.reloading` listener faulted the mod
  out: it then stays stopped until its next change), each with a default. `CallHost::kept_as(key)` (default nothing)
  tells the engine a call's result is `dev.keep`'s value: it hands back the same object for that key to the instance's
  later calls, and reads it back as JSON under the callback budget.
- **The layers' rebuild** (`api::loader::hot`, `Loader::hot_layers`, from `host/mods.c`'s `hos_mods_hot` and
  `hot_layers`): `Due::content` at the frame's end, each changed mod's content stage run again
  (`Loader::content_stage_one`, through `LayersHost::stage`: the game side's `runtime::HotLayers`, which `game_init`
  sets with the RomFS it read), the layers built again into `Layers::rebuild`'s table with the merged-file step, each
  changed path held (`Builder::keep`) when the size table fitted to the new layers wants a larger entry than the one
  the start served, then published. `Layers::enable_rebuilds` is called by `publish_layers` while the watch is on.
  *Changed from the C:* a rebuild needs the start's order and switches whole (`Loader::changed() == 0`).
- **The map's reload** (`api::services::reload`, from `reload.c`): `MapReload` (`RELOAD`), its game side a trait
  (`reload::Game`, `GameGame` over `game_core::travel`, `game_core::player`, `game_core::state`), stepped at the loader's frame; the
  map loads reach it through `services::game`'s poll, which polls them for it with no listener. Link's move back is
  an `game_core::actors` write of his position and facing (`reload::rotation_of`).
- **Not built (stand-ins, `game/README.md`):** a mod added or removed and a package replaced are logged and apply
  at the next start: the loader's rescan and a package's reload are not ported (a changed `profile.json`'s switches
  and the mods' code status are, `Loader::files_changed`), and the Mods tab
  does not draw the map reload's offer. The watch still places and debounces them, so each joins at `Due`.
- **The host's part.** `host/mod_watch.c` and `.h` are the branch's but for the header's comment; `game_host.h`
  includes it. The thread is a Rust thread (`std::thread`, 256 KiB), so `mod_watch_thread` has no binding. Where no
  notices can be had the mods folder's shape is each mod's start parts (`mod.toml`, `sites.toml`, `exefs/`, `native/`,
  `cheats/`) and every other file's name, size and time, four folders deep, as the loader finds mods; *changed from the
  C:* a run with no list file does not wake every 2 s to walk it.
- **Parts.** `Settlements::part`, `pending_bytes` and `set_hooks` as designed, `Promise::part`, and for the engine
  `Settlements::handed(main, bytes)` (a part handed or dropped), `taken(main)` (calls the `taken` hook) and
  `let_go(id)` (the engine's, for each promise of a mod it destroys: the `gone` hook). The waiting is the content
  service's reader thread's (`PartSink`, `api::services::host`: at most 8 MiB waiting, a 100 ms bound on a missed wake,
  `PartStop::Gone` stops the read); `longshot-game::reader` implements `ContentReader::read_parts` for a map's
  placements, parts of about 64 KiB, one held until the next so the last says so. *Changed from the C's Rust port:*
  the placements are no longer capped at 8 MiB as one answer (the heap's limit bounds them), and a part whose one
  placement pushes it past 256 KiB (a value's limit) fails the read.

### 5. Serial in-place listeners and engine rows

*Changed from the C's Rust port, back to the C:* a mod's own **serial** site reached **on the game's main thread**
runs its listeners there and then, inside the game's code; the visit's registers are written back from a filter's
draft, and its answer is the site's. A worker site, or a serial one reached on another thread, is recorded and told at
the next frame, as now.

- **The token.** `game_sites::phase::in_place<R>(f: impl FnOnce(&MainThread) -> R) -> Option<R>` is the second and
  last maker of a `MainThread`: `Some` only on the acquire phase's thread (`on_thread(Phase::Acquire)`), outside the
  phase's run and outside another `in_place`. `longshot-game` takes the runtime with `runtime::with`'s `try_lock`:
  held (a script's host call reached the site) is a missed visit, counted, answering 0.
- **The visit.** `HooksService::visit_now(main, scripts, row, visit: &mut Visit) -> Answer`: an event's listeners get
  a frozen record of the named arguments (`call_kept`, under the callback budget, `at` "its hook site <name>"); a
  filter's get a sealed draft and the answer so far through a new `ScriptHost::hook_filter(&mut self, main, services,
  id, cb, draft: Value, answer: bool, at: &str) -> Option<(Value, Option<bool>)>` (the draft as the listener left it,
  and its answer: `None` passes the answer on). A field of the wrong type is a fault and nothing is written. Two mods'
  rows on one slot are one chain, each row's listeners in turn.
- **How the dispatcher reaches it.** `api` cannot reach the runtime, so `Hosts` gains `in_place: Option<Arc<dyn
  InPlace>>`, `trait InPlace: Send + Sync { fn visit(&self, row: usize, visit: &mut Visit) -> Option<Answer>; }`
  (`None`: not on the main thread, or missed: record it). `longshot-game` implements it as
  `phase::in_place(|main| runtime::with(main, |main, rt| rt.services.visit_now(main, &mut rt.scripts, row, visit)))`.
  The mod-site handler (`modsite::set_handler`) tries it for a serial row before recording.
- **Engine rows** (a row whose `engine` column names one of the game's sites, `site = "items.pouchAdd"`): its first
  listener adds a `Handler::Shared` closure to that site's chain (`chain::add(site, chain::order::MOD + load order,
  ..)`), its last one gone removes it (the `Retired` guard kept until the grace period, as for every handler). The
  closure reads the row's arguments from the `SiteCx`'s registers; on the main thread at a serial filter it runs the
  listeners in place and passes their answer to the next mod's handler of the site (a thread-local note), else it
  records the visit; either way it runs the rest of the chain with `cx.next()`, and the last answer given is the
  site's. Two mods answering in one chain, or a mod's answer over the game's own where they differ, is a clash: said
  once in the log (`chain::ClashFn`), and each mod's row names the site and the other side. An outcome site refuses the
  handler (`SiteError::Outcome`): the row is listed with that note and never hooked.

*Built* (`game_sites::phase::in_place`, `chain::remove_retired` and `chain::report_clash`; `api::services::hooks`'s
`HookVisit`, `Services::visit_now` and `Services::sites_note`; `ScriptHost::hook_filter` and `fault_mod`, the
`script` crate's `bind::hook_filter`; `api::services::host::InPlace`, `longshot-game::hosts::InPlaceVisits`). As
designed, but:

- **`InPlace::visit(&self, row, visit: &mut HookVisit) -> Option<Answer>`**: `HookVisit` is the slot's `Visit` with
  the answer passed along (`answer`, `given`: the row that gave it, `wrote`). The hooks look at the thread first
  (`phase::on_thread(Phase::Acquire)`) and record a visit made elsewhere, so `None` means missed (inside the phase's
  run, inside another visit, or the runtime held further up the thread): counted, logged at the frame (debug), not
  told, the site answering 0, as the C's `script_running`. A host with no `InPlace` records every visit, as before.
- **A filter's fault for a field of the wrong type** is the API's: the engine gives the draft back as a record
  (`hook_filter`), `hooks::draft_back` checks each argument against its type, and a wrong one is a fault through
  `ScriptHost::fault_mod` (`at` "longshot/hooks listener of site <name>", the C's) with nothing written.
- **An engine row on an outcome site, or on a site this Longshot does not have,** is refused when the list is read, not
  at its first listener: the row is not built, its note the chain's `SiteError::Outcome` text (or "this Longshot has no
  hook site X"), so the mod is held back as "not available for your game version" as a row the build left out is.
  `chain::add`'s refusal at a listen is kept as well.
- **Clashes** at one of the game's sites go through `chain::report_clash` (once a pair, then the `ClashFn`, which
  `game_init` sets to `hosts::log_clash`); two mods' rows sharing a slot are said once by the hooks themselves. Each
  mod's first clash is its Mods tab row's (`Services::sites_note`, after "Running.").
- *Changed from the C:* **64-bit integers cross as their decimal text**, a string, not a `BigInt` (the value model has
  no BigInt): in a told record and in a filter's draft, which must give one back as a string of digits in range.
  `unsafe.md`, the schema's doc of `listen` and the fake game say so.
- An in-place event's record is a plain object, not frozen (`call_kept` makes its arguments unfrozen, as the told
  visits' have been).

### 6. Audio streaming and Ogg

Ported (`api::services::audio_mix`, `longshot-game::hosts::Ogg`); what it is, for whoever changes it.

**`lewton`**, not stb_vorbis: a pure, safe Rust decoder whose packet reader decodes a stream a packet at a time, which
streamed voices need, with no C to vendor or `unsafe` to wrap (`lewton` 0.10.2 with its `ogg` dependency).

`longshot-game::hosts::Ogg` implements `AudioDecode` (a whole file, ≤ 16 MiB) and the traits for streams
(`api::services::host`):

```rust
pub trait AudioDecode: Send + Sync {
    /// The file's samples (1 or 2 channels, at its own rate), or why not; past `max_bytes` refused.
    fn decode(&self, bytes: &[u8], max_bytes: usize) -> Result<Pcm, String>;
}
pub trait AudioStreams: Send + Sync {
    /// A streamed file checked (Ogg Vorbis, 8000 to 192000 Hz): a decoder over its bytes, or why not.
    fn open(&self, file: Arc<[u8]>) -> Result<Box<dyn StreamDecoder>, String>;
}
pub trait StreamDecoder: Send {
    /// Its channels (1 or 2), rate, and frames (`None`: the last page gives no length).
    fn info(&self) -> StreamInfo;
    /// Up to `frames` frames, interleaved 16-bit at its own rate, appended to `out`: how many (0 at the end).
    fn read(&mut self, out: &mut Vec<i16>, frames: usize) -> Result<usize, String>;
    /// Back to the start (a looping voice).
    fn rewind(&mut self) -> Result<(), String>;
}
```

*Changed from this design's first draft:* a decoder gives 16-bit samples at the file's own rate, 1 or 2 channels (a
file of more mixed down in Vorbis's channel order), not stereo floats at the output's rate: the mixer resamples once,
by the sound's rate and the voice's pitch together, as `audio_mix.c` did, and a sound's memory is what the guide says
(16-bit, its own channels). `rewind` opens the stream again over the same bytes rather than seeking: a page-granular
seek to granule 0 lands on the header pages.

The length is the last Ogg page's granule position (the file scanned back from its end for `OggS`). `audio_mix`
streams as `audio_mix.c` did: a streamed sound keeps its file's bytes (`Arc<[u8]>`, counted against its mod's 32 MiB),
each of its voices gets a stream (a decoder of its own and a ring of 1.5 s and a block), the decoding thread makes them
(a voice waits for its first block), tops each ring up 4096 frames at a time with the decoder taken out of the table
and no lock held, rewinds a looping one, and frees a stream whose voice ended; the mixer reads a ring by the frame's
number and gives silence on an underrun (counted). With a stream live the decoding thread wakes every 10 ms and when
the mixer has used half a ring. Limits: a streamed file 32 MiB, 8 streamed voices a mod, 64 in all. `has()` and the
guide's "Streaming long music" hold as written.

With it, the mixer's stand-ins went: each voice's gains are ramped across the audio frame (a change, a stop's fade, a
placed voice's gain), the mods' reverb is `audio_dsp.h`'s (`audio_mix::dsp`, rung out after the last voice with the
mixer's gate open for its tail), a voice's low pass is its biquad, and the game's groups move as `audio_groups.c`'s (a
fade of 0 over one audio frame; a duck's release only when it was the lowest).

### 7. Batch `--mod-tests`

`longshot-game::mod_tests` drives the test mode over the live run's runner (`QuickJsHost::start_tests`, one run at a
time: a live `mod_test` in the test mode is refused, "the game runs its test mode").

- **The start.** `game.h` gains `int game_start_args(int argc, char **argv);`: the host's main calls it after
  `game_mod_tool` returned -1, before the options file, the sandbox and the mods are looked at. It reads `--mod-tests
  <folder>` (else `HOS_MOD_TESTS`) and `--mod-dev`, and sets, through a new host function, the switches the rest of
  the start follows, as `modrt_tests_args` did: `HOS_MOD_TESTS` (the folder made whole), `LONGSHOT_DEV_MODS` (the
  mods tested as development mods: the folder itself when it holds `mod.toml`, else each folder in it; 2026-11-24, in
  place of `HOS_MODS`, `HOS_MODS_LIST`, `HOS_MOD_TESTS_ONLY` and `HOS_MOD_TESTS_PLAYER_LIST`), and the results' folder (`HOS_MOD_TESTS_OUT`, else
  `<game>/logs/mod-tests`), made and emptied of `results.json` and `junit.xml`. It returns -1 to go on, or 2 for a
  path too long (said on stderr; the host exits with it before starting anything).
- **The rows.** Every mod tested is on and granted what its manifest lists (unsafe-tier permissions only as the
  profile's `trust.json` grants them, read and never written); the profile's own mods are not loaded, and its
  `profile.json` is neither read nor written; system mods run as configured, and Skip title's `skip_title_screen` is on for the
  run (the loader's `setting_switch`), so the newest save loads. `Loader::test_row(k) -> TestRow::{Starting,
  Started { id, root }, Failed { id, why }, End}` walks the tested rows in load order.
- **Each mod.** Its runner `tests:<id>` (grants `testing::RUNNER_GRANTS`) is started once it runs; a mod that did not
  start, has no test file, or whose runner stopped before its report is one error result (`keep_error`'s shapes:
  `(the start)`, `(the tests)`, `(the runner)`). Each report (`testing::Report`) is kept: its `results.json` object and
  its JUnit `<testsuite>`.
- **The end.** `junit.xml`, then `results.json` (`{"where":"game","passed","failed","skipped","exit","error"?,
  "mods":[...]}`), each written whole with `hos_write_whole`; a log line; then the exit code: 0 all passed, 1 one
  failed, 2 the run did not finish (no mod found, `HOS_MOD_TESTS_TIMEOUT` seconds passed (3600 unset), results lost,
  or the report not written). The runtime records it, and `runtime::frame` quits after it lets the runtime go:
  `hos_quit(code)`.
- **Switches** (`gpu/vk/switches.def`, `tune`): `HOS_MOD_TESTS`, `HOS_MOD_TESTS_OUT`, `HOS_MOD_TESTS_TIMEOUT`,
  `HOS_MOD_TESTS_SAVE` are kept: `HOS_MOD_TESTS`, `_TIMEOUT` and `_SAVE` are the guide's, `_OUT` a runner's
  (`dev.py game-tests`). `HOS_MOD_TESTS_ONLY` and `HOS_MOD_TESTS_PLAYER_LIST` are gone (2026-11-24, `GONE` rows):
  `game_start_args` sets `LONGSHOT_DEV_MODS`.

`game_host.h` gains:

```c
/* (host/game_host.c) An environment switch set for the rest of the run (setenv; _putenv_s on Windows, UTF-8): the
   host's main thread at the start, before any other thread. 1 set, 0 refused */
int hos_switch_set(const char *name, const char *value);
/* (host/hos_relaunch.c) The game quits with code: rx_close_asked, hos_close_finish (the mods' stores written), then
   ExitProcess(code). The main thread, outside the game side's runtime; it does not return */
void hos_quit(int code);
```

*Built* (`longshot-game::mod_tests`: `game_start_args`, `plan`, `frame`, `take_exit`; `script::testing::Batch` and
`Finished`; `QuickJsHost::start_batch_tests` and `poll_report`; `Loader::tests_on` and `test_row`; `host_sys::paths::
switch_set` and `quit`). As designed, but:

- **`hos_quit` returns at once**: the close waits for work of the main thread's, so (as the C's test mode did) the
  close and `ExitProcess(code)` run on a thread of the host's own, and the game runs on until the exit. Once: a later
  call does nothing. `runtime::frame` calls it once the runtime is let go (`mod_tests::take_exit`).
- **The batch's report** is `script::testing::Batch` (each mod's `Report`, or `keep_error`'s one error): `finish`
  gives the exit code and both files' texts, written by `host_sys::files::atomic_write`, `junit.xml` first. The C's
  "results lost to memory" case is gone (an allocation that fails aborts the game).
- **The switches** keep the mod API branch's rows (`diag`, not `tune`): `HOS_MOD_TESTS_OUT` and
  `HOS_MOD_TESTS_TIMEOUT` (`HOS_MOD_TESTS_ONLY` and `HOS_MOD_TESTS_PLAYER_LIST` are gone, 2026-11-24). *Changed from the C:* `HOS_MOD_TESTS=0` is no test run, as `runtime::dev_mode` already read
  it; the C took any value that was not empty.
- **The trust file** is the profile's `trust.json` (`LONGSHOT_PROFILE`), the only one; without a profile there is
  none, and no unsafe permission is granted.
- The game's test mode's step runs after the loader's frame, before the workers and the services' frame (the C's
  `modrt_tests_frame` ran at the loader's frame too). A live `mod_test` in the test mode is refused ("the game runs its
  test mode").

### 8. The controller

The pad hook is the host's (the HID read is the Switch's, not the game's): `host/game/pad.c` of the mod API branch
moves to `host/pad_mods.c` as `hos_pad_*`, and `host/nn_hid.c`'s `npad_states` calls its hook
(`hos_pad_hook(connected, &buttons, stick)`, host-internal) on whichever thread reads the controller. Records cross
under a sequence count in 8-byte relaxed atomics (readers retry a torn copy), and with nothing watched, set or pressed
the hook is one load. A set lapses 250 ms after it was made, so the player's own input is back if the acquire phase
stops. `game_host.h` gains:

```c
/* ---- the mods' controller (host/pad_mods.c, host/pad_sdl.c, host/display.c). Buttons are the HID's bits (A 0, B 1,
   X 2, Y 3, LS 4, RS 5, L 6, R 7, ZL 8, ZR 9, Plus 10, Minus 11, Left 12, Up 13, Right 14, Down 15); sticks -32767 to
   32767 an axis, y up. Main thread (the acquire phase) unless a line says otherwise */
typedef struct HosPad { int32_t connected; uint32_t buttons; int32_t stick[4]; } HosPad;   /* left x, y, right x, y */
/* Recording (1) or not (0) the player's read at each read of the game's, before any mod */
void hos_pad_watch(int on);
/* That read: 1 with *out, 0 none since watching began, -1 every copy torn (keep the last) */
int hos_pad_last(HosPad *out);
/* What the game reads from now on: *pad in place of the player's when replace, the consume buttons kept from it
   either way; replace 0 and consume 0 give the player's own back. Lapses 250 ms after it was set */
void hos_pad_set(int replace, const HosPad *pad, uint32_t consume);
/* A button held for the game until until_ns (hos_now_ns's clock), the later of this and what it had; _set to exactly
   that (0: let go) */
void hos_pad_press(int button, int64_t until_ns);
void hos_pad_press_set(int button, int64_t until_ns);
/* A mod takes the mouse's movement (1): the mouse look (nn_hid.c mouse_stick, mouse_native.c) leaves it while held */
void hos_pointer_hold(int on);
/* The mouse's movement since the last call, the sensitivity applied: 1 while the window captures the mouse, else 0 */
int hos_pointer_motion(double *dx, double *dy);
/* (host/pad_sdl.c) A mod's rumble, strength 0 to 1 for ms (0 ends it), over the game's own, which resumes after it;
   played by the pads' poll at the Rumble strength row's scale */
void hos_rumble_mod(double strength, int ms);
```

`host_sys::input` maps the HID's bits to the API's button order and the sticks to -1..1 (its `Pad` stays the API's),
and its stand-ins (`pad_watch`, `pad_read`, `pad_publish`, `pad_press`, `rumble`, `pointer_take`, `pointer_hold`) call
these. The input service's rules are the C's (`input.c`): 64 actions (16 a mod), 256 presses held, 64 `press` calls a
mod a frame (`LimitError`), 10 rumbles a mod a second (more dropped, not refused), one pointer capture a mod (64 in
all), applied only while its mod has an open window or holds the camera; a stopped mod's presses are let go
(`press_set(b, 0)`), its rumble ended, its capture released.

*Built:* `host/pad_mods.c` has the hook (`host/pad_mods.h`: `hos_pad_hook`, `hos_pointer_held`, host-internal) and
the mods' pointer motion too (`hos_pointer_motion`, not `hos_pointer_take`, the name of `display_pointer.h`'s
`static inline` for the free pointer); `hos_rumble_mod` is in `host/pad_sdl.c`, played on the motors and not on the pads RenHDrum plays,
as the C's was. A stopped mod's presses are held to the other mods' latest end rather than let go outright.

### 9. The Mods page in Rust

**Ported** (`api::loader`'s `Loader::scan` and `tab`, `longshot-game::mods_page`, `MkwVkHost` version 50), and since
replaced: the Mods tab is the mods-tab system mod's (`game/mods/mods-tab`, over `longshot/mods-host` and
`longshot-game::mods_host`), the C block and the C++ drawing are gone, and `MkwVkHost` version 63 keeps only what play
needs of the mods, `mod_keys` and `mods_state`. The rest of this section is the port as it was. Where the port departed
from the design below:

- `MkwVkHost` version 50 has no `ui_snapshot` or `ui_post`: their `game.h` functions are §3's, which does not exist
  yet; they join `MkwVkHost` with §3.
- `gpu/vk/vk_menu.cpp` draws the list (a mod's switch with Left and Right, Enter its page), a manifest mod's page (its
  switch, a code's acceptance on it, its Permissions page, its declared settings, its debug key and Debug line, its
  own SettingsPage, Start again, Move in the list) and the permission prompt, over the snapshot's rows by id, as the
  branch's `modpage` drawing did over its index calls. A folder's cheats are on its page (`GameModRow.cheats_folder`
  names the folder the cheats system mod lists them under); a cheat of a folder with no row would stay on the list.
- A mod's code modules (`exefs/subsdk*`) are a line of their own on its page, **Code modules** (`TabRow::modules`,
  `GameModRow.modules`: `modules_note`), each built in, waiting for a build or left out and why; its note no longer
  carries them, and what it has counts them.
- The list has lines of its own: **Reload the map to see the change** first, while `services::reload` offers it
  (`TabSnapshot::reload`, `GameModsSnapshot.reload_*`; `game_mod_edit` op 6 calls `MapReload::now` at once, from the
  menu's thread); **Restart now** while the order or a switch waits for the next start (`changed`; the restart
  question's own Restart now, so a mod whose code waits for a build goes through the builder, `nrebuild` says so, and
  `builder` whether the game has the builder's channel: `host/hos_relaunch.c` asks `game_restart_via_builder`, which
  sends `restart_to_apply` and the game exits 0; without a channel the game starts itself again and the code waits);
  **Safe start** last (the builder's alone: `LONGSHOT_SAFE_START=1`, read by the loader config, `longshot-game::safe_start`;
  `GameModsSnapshot.safe_start` is 2 in such a start, "Started without mods (safe start)", and 1 for `HOS_NO_MODS`; the
  line has nothing to press, op 7 does nothing).
- `GameModPage.frame_ms` and `frame_avg_ms` come from the script engine's stats (`script::ModStats`), which the
  runtime publishes to `mods_page` each frame while the tab is read; the loader has none. A native mod's button
  setting has no row on its page (no `GAME_MOD_SETTING_*` kind for it; the game's settings draw it).
- `changed` counts a live row as neither on nor off (its switch takes effect at once, so it asks for no restart).
- The list is the profile's `profile.json` alone (2026-11-24): no game folder's list is carried and no note of the
  list's place is written for the builder (which reads the profile it was given); Safe start never writes the list.
- A mod's own sites (`sites.toml`) are its code: hashed as `sha256:` and the hex of the file, accepted into the trust
  file's `"accepted"`, found built when the build's `mod_sites.txt` names the mod with that hash; held back whole until
  both (docs `unsafe.md`). The C of this tree had no such acceptance; the hash's form is the trust file's.
- The scan publishes the start's RomFS layers (`Loader::publish_layers`): nothing had filled them since #2411's port
  of `mods.c`'s index. A link in a mod's `romfs` is left out, a file's as a folder's (the C kept file links).

One list: the loader's. `game/mods.c`, `mods_list.c` and `mods_list.h` are deleted, with `hos_mods_init`,
`hos_mod_info`, `hos_mod_edit` and `hos_mods_changed` (the `(C)` lines of `game.h`).

- **The list at the start.** The loader's finding part (the folders, the profile's `profile.json`, packages, the resolve, the layers
  published, the cheats' files) needs no `MainThread`: it moves to `Loader::scan`, run by `game_init` on the host's
  main thread where `hos_mods_init` ran (after the RomFS index, before the guest's first instruction), so the mods'
  files are served from the game's first read and the tab has rows before the first frame. The runtime, made at the
  first acquire phase, takes the scanned loader and starts its mods.
- **What `mods.c` did besides**, now the loader's: the ExeFS patches' state against the build's
  `exefs_patches.txt` (a patch the list lacks with the same contents waits for the next build, and the row says so),
  and a list that is not one (said, never written over). (`modcache/mods_json.txt`, the note of the list's place for
  the builder, and carrying the game folder's `mods.json` into the user folder were the loader's too until 2026-11-24,
  when the profile's `profile.json` became the only list.) `longshot_mods.txt` is not read, as main's
  `mods.c` stopped reading it.
- **The snapshot.** `TabSnapshot` gains `changed: u64` (0 while the order and switches are the start's, else a number
  for them: the restart question), each row `asks`/`warning` (code waiting for the player's acceptance) and `build`
  (waits for a build), and `list_bad`/`unsaved`. `longshot-game::mods_page` turns the newest one into a C block the
  renderer reads.

`game.h` (the structs are the mod API branch's `MkwVkMod*` of `gpu/vk/modpage.h`, field for field, under the game
side's names, so the branch's page drawing reads them by a rename):

```c
/* ---- the Insert menu's Mods tab: the loader's rows (game/crates/api loader::tab), one snapshot at a time. Every
   string and array is the snapshot's and stays valid until the next game_mods_snapshot call */
enum { GAME_MOD_OFF, GAME_MOD_STARTING, GAME_MOD_RUNNING, GAME_MOD_WAITING, GAME_MOD_STOPPED, GAME_MOD_FAILED,
       GAME_MOD_NOT_LOADED, GAME_MOD_CANNOT, GAME_MOD_FILES };                       /* GameModPage.status */
enum { GAME_MOD_SETTING_TOGGLE, GAME_MOD_SETTING_CHOICE, GAME_MOD_SETTING_SLIDER, GAME_MOD_SETTING_NUMBER,
       GAME_MOD_SETTING_TEXT, GAME_MOD_SETTING_KEYBIND, GAME_MOD_SETTING_COLOR };
enum { GAME_MOD_SCOPE_GLOBAL, GAME_MOD_SCOPE_PROFILE, GAME_MOD_SCOPE_SAVE };
enum { GAME_PROMPT_ENABLE, GAME_PROMPT_START, GAME_PROMPT_UPDATE, GAME_PROMPT_REQUEST };
typedef struct GameModSetting {
    const char *id, *label, *help;             /* help "" none */
    int type, scope;                           /* GAME_MOD_SETTING_*, GAME_MOD_SCOPE_* */
    int restart, secret, editable;
    int noptions; const char *const *options;
    double min, max, step; int has_min, has_max;
    const char *unit; int max_length;
    int on; double number; const char *text, *key, *pad;   /* its value now, by type */
    int is_default;
} GameModSetting;
typedef struct GameModPermission {
    const char *name, *told;                   /* as the manifest names it; what the player is told */
    int risk;                                  /* 0 low, 1 medium, 2 high, 3 unsafe */
    int optional, granted;
} GameModPermission;
typedef struct GameModPage {
    const char *id, *name, *version, *author, *state;
    int running, settings, permissions;
    double frame_ms, frame_avg_ms;
    int status, live, can_restart;             /* GAME_MOD_* */
} GameModPage;
typedef struct GameModPrompt {
    const char *mod_id, *mod_name, *version;
    int kind, count;                           /* GAME_PROMPT_*; the permissions asked for */
    const char *const *names; const char *const *told; const int *risks;
    uint32_t serial;                           /* the answer names it (never 0) */
} GameModPrompt;
typedef struct GameModRow {
    const char *id, *detail, *note;            /* id: what an edit names it by */
    int enabled, live, system, required;
    int asks; const char *warning;             /* its code waits for the player's acceptance (edit op 4) */
    int build;                                 /* waits for a build (its sites, its ExeFS patches) */
    int ndependents; const char *const *dependents;   /* running mods that need it: asked before it goes off */
    int has_page; GameModPage page;            /* a manifest mod's */
    int nsettings; const GameModSetting *settings;
    int has_debug_key; GameModSetting debug_key;
    int npermissions; const GameModPermission *permissions;   /* required, then optional */
} GameModRow;
typedef struct GameModsSnapshot {
    uint64_t serial;                           /* one more each one published */
    uint64_t edits;                            /* the menu's edits taken when it was built */
    uint64_t changed;                          /* 0, or a number for the order and switches (restart to apply) */
    int list_bad, unsaved;                     /* mods.json is not a list; the last change could not be written */
    int count; const GameModRow *rows;         /* the list's order, system mods first */
    int has_prompt; GameModPrompt prompt;      /* the permission prompt waiting, drawn above everything */
} GameModsSnapshot;
/* The newest rows (reading 1: the tab is open, its rows built again each frame while it is). The renderer's menu
   thread, one caller */
const GameModsSnapshot *game_mods_snapshot(int reading);
/* An edit, queued for the next acquire phase (the menu's thread): op 0 off, 1 on, 2 up a place, 3 down a place, 4
   accept its code's warning, 5 start again (a mod stopped or failed) */
void game_mod_edit(const char *id, int op);
/* A mod's setting's new value as JSON (NULL: its default again): 1 queued, 0 not one of its values. Its debug key's
   row is key "$debugKey" */
int game_mod_setting_set(const char *id, const char *key, const char *json);
/* An optional permission switched on its page */
void game_mod_permission_set(const char *id, const char *name, int on);
/* The player's answer to the prompt numbered serial (ignored when it is not the one waiting any more) */
void game_mod_prompt_answer(uint32_t serial, int allow);
```

**`MkwVkHost` version 50** (`gpu/vk/vk_api.h`, `host/rx_backend.c`): `mod_info`, `mod_edit` and `mods_changed` are
replaced by `mods_snapshot`, `mod_edit_id`, `mod_setting_set`, `mod_permission_set`, `mod_prompt_answer` (the five
above), and `ui_snapshot`, `ui_post` (`game_ui_snapshot`, `game_ui_post`: §3) are added; `cheat_info` and `cheat_set`
stay. `gpu/vk/vk_menu.cpp`'s Mods page reads its lines from the snapshot by id, its edits by id; the prompt and a
script mod's page are drawn when the branch's `modpage` drawing joins, from the same snapshot.
`gpu/vk/menu/pipeline_list.cpp`'s own walk of the mods folder is left as it is (the pipelines' list, not the Mods
page).

## The mods' UI in Rust

The mods' UI was laid out and drawn by the renderer in C++ over Dear ImGui (`gpu/vk/vk_modui.cpp`,
`modui_layout.cpp`, the theme header, `vk_imgui.cpp`) from a snapshot the game side built (the old service). The new UI
replaces it: the game side owns the whole pipeline, and the renderer only uploads textures and draws one list of primitives.
The mod API has not shipped, so its surface is new, with no shims: `longshot/ui` is the new UI's (`longshot/ui/kit` its
kit), and the old channel is gone (below, Later). The UI always runs (no switch).

```
 mod's runtime (QuickJS)          main thread (acquire phase)        UI thread (ticked per present)       renderer
 ┌─────────────────────┐ commit  ┌──────────────────────────┐ change ┌───────────────────────────────┐ frame ┌──────────┐
 │ reconciler (the same│ ──────▶ │ ops checked whole        │ ─────▶ │ trees, styles resolved, taffy │ ────▶ │ upload   │
 │ runtime.js), kit TS │         │ (game_ui::ops, Shadow),  │        │ layout, parley text, widgets, │       │ dirty    │
 │                     │ ◀────── │ events to onEvents       │ ◀───── │ focus, draw lists per root    │ ◀──── │ pages,   │
 └─────────────────────┘ events  └──────────────────────────┘ events └───────────────────────────────┘ input │ draw     │
                                                                                                           └──────────┘
```

**The crate** `game-ui` (`game/crates/ui`), no `unsafe`, no host: `ops` (the wire format below, parsed and checked),
`shadow` (the main thread's view of a mod's tree: ids, kinds, links, mounts and caps, so a batch is refused whole before
anything moves), `style` (typed style definitions, tokens, the theme, and the resolver: a node's style ids, its state
bits and the theme's generation to one cached resolved style), `doc` (the UI thread's trees, a mod each), `layout`
(taffy 0.16, a tree per root), `text` (parley 0.13: fonts, layout, the editor), `atlas` (skrifa's outlines, parley's own font reader, rasterised by zeno into pages),
`canvas` (a Canvas's commands, lyon's tessellator), `paint` (a laid-out root to its [draw list](../docs/dev/reference/ui-draw-list.md)),
`widgets` and `nav` (the behaviour primitives and the one focus model), `core` (all of it, synchronous: what the tests
and `mod test` drive) and `thread` (the UI thread around `core`). `api::services::ui` is the main thread's part;
`longshot-game::ui` the C side (`game.h`'s `game_ui_*`).

### The wire format (`longshot/ui`)

A batch is a JSON array of ops, committed once a frame by the reconciler (`native.commit`, the next group's) and
checked whole by the main thread: the first op that breaks a rule refuses the batch (a fault, as today), and the
reconciler sends its trees again. Ids are 1 to 2^31 - 1, the mod's.

| Op | Does |
|---|---|
| `["style", sid, def]` | style `sid` defined, once (a style is never changed; a second definition is refused) |
| `["unstyle", sid]` | style `sid` let go: refused while a node names it (the reconciler counts the nodes that name a style given inline, and lets it go once none does; `styles()`'s are kept) |
| `["create", id, kind, props]` | a node (`props` an object or null) |
| `["set", id, props]` | the props given replace the node's; `null` takes one off |
| `["text", id, string]` | a Text's text |
| `["insert", parent, id, before]` | `id` made a child of `parent` before `before` (0: last) |
| `["remove", id]` | the node and what is under it gone (unmounted first) |
| `["reset"]` | every node and style of the mod's gone |
| `["mount", id, surface, opts]` | a root on `"hud"` (`{region, hideWithGame, id, title, anchor, margin}`), `"window"` (its root a `Window`; `{focus}`), `"settings"`, `"debug"`, `"world"` (its root a `World`) or `"slot"` (`{mod, name}`, made `{hash}` by the main thread before the batch is checked) |
| `["unmount", id]` | off its surface |
| `["lifetime", id, seconds]` | a mounted root goes after them on the UI thread's clock, playing its exit (`mount(..., { for })`); its mod hears `expire` and unmounts it |
| `["draw", id, commands]` | a Canvas's commands, whole (today's channel's, colours may be tokens) |

**Kinds.** Every node takes `style` (a style id, or an array of them: later ones win) and `onLayout`. The behaviour
primitives are Rust's; the kit (`Button`, `Toggle`, `Row`, `Card` ...) is TypeScript over them.

| Kind | Props | Children |
|---|---|---|
| `Box` | | any |
| `Text` | `maxLines` (1 to 1000: cut with an ellipsis) | none (its text by `text`) |
| `Image` | `src` (a PNG of the mod's folder), `fit` (`"contain"`, `"cover"`, `"fill"`, `"none"`) | none |
| `Icon` | `name` (a built-in icon) | none |
| `Pressable` | `disabled`, `selected`, `help`, `focusKey`, `autoFocus`, `onPress`, `onFocus`, `onBlur` | any |
| `List` | `count`, `itemSize` (virtual px along it), `first` (the index of its first child), `selected`, `onPress`, `onChange`, `onRange` | the items from `first` |
| `Slider` | `value`, `min`, `max`, `step`, `commitOnRelease`, the input props, `onChange` | none |
| `Choice` | `options` (texts), `value` (an index), the input props, `onChange` | none |
| `Keybind` | `value` (a key's name), `pad`, the input props, `onChange` | none |
| `TextInput` | `value`, `placeholder`, `maxLength`, `multiline`, the input props, `onChange`, `onSubmit` | none |
| `Scroll` | `axis` (`"block"`, `"inline"`, `"both"`), `follow` (`"none"`, `"end"`) | any |
| `Canvas` | `onPointer` (its commands by `draw`) | none |
| `ButtonPrompt` | `action` (`"confirm"`, `"back"`, `"updown"`, `"leftright"`, `"tabs"`, `"key"`), `keyName` | none |
| `Window` | `title`, `x`, `y`, `width`, `height`, `resizable`, `dock` (`"top"`, `"bottom"`, `"start"`, `"end"`), `passInput`, `onClose`, `onMove`, `onResize` | any |
| `Tabs` | `titles` (texts), `selected`, `onChange` | its panels, one shown |
| `World` | `at` (`{x, y, z}` or `{actor: {id, generation}}`), `offset`, `maxDistance`, `fade`, `occlude`, `metres` | any |
| `Compare` | `value` (0 to 1: the divider), the input props, `onChange` | two: before, after, over each other |
| `Slot` | `name` (other mods fill it), or `of` (a ModPage: that mod's settings root fills it) | none: its fillers', laid out in its width, as tall as they are |

A `Slider` shows its value at its end (`options`, its own text a step, or the number and its `unit`); a `Window` takes
`fullscreen` (the whole screen, never dragged); a `Scroll` takes `selected` (a child kept in view) and a `List`
`follow`, as a `Scroll`'s (kept at its end until the player scrolls back from it); a debug page hosted hears `open` and
`close`. `Image` and `Icon` take `tint`; `Icon` takes `item` (the game's picture of an item, an image the main thread reads:
its `src` is `item:` and the name). **World roots** are placed by the main thread each frame (its projection of the
point, the actor followed with `actors.read`, `Msg::World`) and painted centred above it; the frame gives each root's
batches a group (`MkwUiRoot`) the renderer places: a World root at its point on the renderer's picture, scaled about
it for `metres`, faded by its distance and by the depth test at its point (`vk_world_depth.h`), or drawn in the scene
into the world layer's atlas (`occlude: "depth"`). **Slots**: a filler root is laid out in its slot's width and painted
where its owner painted the slot (cut to what of it shows); its controls join the owner's window's focus. **The hosted
page**: the renderer asks each present for a mod's settings or debug root laid into a rect (`MkwUiInput.host_*`; the
Insert menu's body is `system/menu`'s), draws its group where it asked, and while it shows gives it the menu's input
(`MKW_UI_IN_HOSTED`); Back it does not take (no `@back` or `@no` control) and its `@close` controls come back as
`MKW_UI_OUT_BACK` and `MKW_UI_OUT_CLOSE`. The HUD layout page's places (the player's region, or hidden) are sent by
the main thread (`Msg::HudPlace`) by each HUD root's key (its mount's `id`, else `#n`).

"The input props": `disabled`, `label` (its name: the Insert menu's help box's title while it has the focus), `help`,
`focusKey`, `autoFocus`, `onFocus`, `onBlur`, `onReset`. A `List` is
virtualised by the reconciler and the UI thread together: the UI thread says which items show (`range`, `{first,
last}`, with some to spare), the `List` component renders those alone, and each child is laid out at its index times
`itemSize`.

**Styles.** `styles({...})` interns each style once (`["style", sid, def]`); a node names them by id. A resolved style
is `{ layout: taffy::Style, text: parley's text properties, visual }` and nothing else: there is no layout or text model of
UI's own between a mod's style and the libraries that use it, and a definition's keys are those fields' own names,
camelCase. The resolver (`game_ui::style::Resolver`) merges three things: the base properties, the state variants that
apply (`hover`, `focus`, `press`, `selected`, `disabled` blocks, in that order, while the node is in that state, a
Pressable's or its nearest Pressable ancestor's), and the theme's tokens; it caches the result by (the node's style ids,
its state bits), cleared when the theme changes. No CSS parser (simplecss or lightningcss later, and only if `.css` files
are ever wanted).

- taffy's `Style`: `display`, `boxSizing`, `position`, `direction` (inherited, as CSS's: RTL runs a row from the right),
  `overflow` (or `{x, y}`), `inset`, `margin`, `padding`, `border` (one length or `{left, right, top, bottom}`: taffy's
  physical sides), `size`, `minSize`, `maxSize`, `gap` (one length or `{width, height}`), `aspectRatio`, `alignItems`,
  `alignSelf`, `justifyItems`, `justifySelf`, `alignContent`, `justifyContent`, `flexDirection`, `flexWrap`,
  `flexBasis`, `flexGrow`, `flexShrink`, `gridTemplateRows`, `gridTemplateColumns` (a count of `1fr` tracks, or `n`,
  `"nfr"`, `"auto"`), `gridAutoFlow`, `gridRow`, `gridColumn` (`{start, end}` or `{span}`); a `Window`'s and a
  `Scroll`'s `flexDirection` is `column` unless the style gives one (a `Box`'s is taffy's `row`);
- parley's text properties (inherited): `color`, `fontSize`, `fontWeight` (100 to 900, `"normal"`, `"bold"`),
  `fontStyle`, `lineHeight` (a multiple, or `{px}`), `letterSpacing`, `wordSpacing`, `textAlign`, `textWrapMode`;
- the visual (`game_ui::style::Visual`): `background`, `borderColor` (the widths are taffy's `border`), `borderRadius`
  (one length or `{topLeft, topRight, bottomRight, bottomLeft}`), `boxShadow` (`{x, y, blur, spread, color}`),
  `radialGradient` (`{x, y, radius, color}`: `color` at that fraction of the box fading to its `background` `radius`
  virtual px away, dithered),
  `opacity` (0 to 1: the node and what is under it), `accent` (a widget's fill, thumb, caret and selection), `translate`
  (`{x, y}`) and `scale` (painted with its children, its place in the layout kept); a clip is taffy's `overflow` other
  than `visible`;
- animation (`game_ui::anim`): `transition` (seconds, or `{<property> | all: seconds | {duration, delay, easing}}`, the
  properties `opacity`, `background`, `color`, `borderColor`, `translate`, `scale`, `size`; a state's block's merged
  over the base's property by property), `enter` and `exit` (`{opacity, translate, scale, duration, delay, easing}`,
  each value one or `[from, to]`), the easings CSS's (`linear`, `ease`, `ease-in`, `ease-out`, `ease-in-out`,
  `step-start`, `step-end`, `cubic-bezier(...)`, `steps(n[, start])`).

**Animation** is the UI thread's, by the presents' `dt` (`mod test`: its frames'). A node with a transition or an enter
has a `NodeAnim`: when a layout of its root gives it new values, each that its transition names eases from what it
showed; while one runs the root is painted again each present with the values of the moment (a size: laid out again),
no style resolved again and nothing sent to the main thread, and the output says `ANIMATING`. `translate` and `scale`
move what a node painted (its children, its hits) in the draw list. A HUD root's or a window's `exit` plays from its
last draw list after it is unmounted or removed (the mod's tree has it gone at once): the list faded, moved and scaled
as a root group of its own until it ends; a mod stopped takes them all down at once.

A length is virtual px (a number, of the 1920 x 1080 screen), `"n%"`, `"auto"` where it makes sense, or a size token. A
colour is `"#rrggbb"`, `"#rrggbbaa"` or a colour token. **Theme tokens are sent as tokens** and resolved by the UI
thread against the theme the player chose (the Menu theme: Modern dark or Classic, `vk_ui_theme.h`'s palettes): the
colours `$ink`, `$inkBright`, `$muted`, `$accent`, `$accentInk`, `$danger`, `$surface`, `$surfaceRaised`,
`$surfaceSunken`, `$border`, `$focus`, `$shade`, `$selected`, `$hover`, `$backdrop`, `$backdropGlow`, `$wordmark`; the
sizes `$text.small`, `$text.body`, `$text.large`, `$text.title`, `$space.0` to `$space.8`, `$radius`, `$radius.pill`,
`$row`. A theme change resolves every style again; no mod hears of it.

**Events** (`[nodeId, name, payload]` at the mod's next frame, as today): `press`, `change`, `submit`, `focus`,
`blur`, `reset`, `close`, `move`, `resize`, `pointer`, `layout` (`{width, height}`: the node's laid-out size, when it
changes), `range` (`{first, last}`), `expire` (a root's lifetime ran out: always posted, the reconciler unmounts it). The UI thread keeps them for the main thread (`UiSink::take_events`), each with
its mod's serial.

**Caps** (`game_ui::caps`): 2,000 nodes, 4,096 styles and 4 KiB a style's definition a mod; 8,192 ops and 1 MiB a
batch; 4 KiB a text, depth 64, and the window, HUD and canvas caps.

### Threads, caching and what an idle tree costs

The main thread checks a batch whole against the mod's `Shadow` (a copy of its tree that replaces it only when every op
held) and sends the UI thread what was kept, typed (`game_ui::core::Msg`). The UI thread (`lsmod-ui`,
`game_ui::thread::UiThread`) is woken each present by the presenting thread, which hands it that present's input and
takes the newest frame it finished, so a present never waits for a layout and the UI is at most one present behind its
input. A root is laid out and painted again only when it changed: its taffy tree is kept between layouts and given only
what changed (a node's style, its measure, its children: bevy_ui's way), so taffy's caches keep every clean subtree; its
draw list is kept until then, and a present with no change finishes no frame (the renderer draws the last one again,
`same`, uploading nothing). Glyphs are rasterised by zeno from skrifa's outlines into 1024 x 1024 pages (R8 masks; a colour glyph is drawn as its
outline, the RGBA pages kept for a font that has them), four
sub-pixel bins across and sizes in quarter pixels (as bevy_text's), and a full atlas lets go of its least recently drawn
page under a new id; only a page's dirty rect is sent. Events go back through the UI thread's own queue
(`UiSink::take_events`), each with its mod's serial.

**The renderer** (`gpu/vk/vk_ui.cpp`): the frame drawn on the renderer's painter (`gpu/vk/vk_paint.h`, pipelines of its
own, `shaders/paint.vert` with `paint.frag` and `paint_gradient.frag`) in the overlays' frame: convex polygons with a
pixel's anti-aliased fringe (rounded rects with a radius a corner, borders a width a side, images, glyph quads from the
pages, a mesh's triangles; scissors, and rounded clips by cutting what reaches a clip's corner to its polygon; shadows
as a few fading rects; radial gradients per pixel, dithered), the HDR and sRGB paths the painter's. An SDF drawer of the
contract (per-corner rounded rects, borders, erf shadows, rounded clips, the maths the reference renderer and the
contract's page give) may replace the tessellation later, against the same frames.

### The spike's metrics

Game-free, by `cargo run --release -p game-ui --example ui_metrics` (one JSON line each) and the size probes
(`ui_size`, `ui_size_empty`, `--profile game`, with and without `complex-scripts`): a present's CPU time idle and
with one text changed in a 500-node window, and with every style resolved again (a theme change); the draw list's size
a frame (what the GPU draws); the atlas's pages and bytes for 2,000 distinct CJK letters at 3840 x 2160; a controller
step over a 20 x 10 grid; CJK and Arabic lines drawn by the reference renderer; UI's cost in a binary. The game's own
(menu CPU and UI GPU a frame in play, the Deck, the RX 580) need runs in the game.

### The new UI replaced the old one

Done, in this order, each a step of the same track:

1. **The offscreen and user-texture paths first** (done): World labels drawn in the scene (the world layer's atlas, a
   cell each), item icons as the new UI's images by id, and the headless shots drawing it (`menu_record_image`).
2. **The surfaces the old UI had and the new one lacked** (done): `World` roots, slots and `ModPage`, the hosted page (the
   Insert menu's body and a mod's settings page inside the Mods tab; the debug page hosts the same way), the HUD
   layout page's places.
3. **The menu mods ported** (`game/mods/menu`, `game/mods/mods-tab`, the inspector) onto `longshot/ui` and its kit,
   with their tests in `mod test` (the new `game.ui`). The Mods tab's first open spreads its first render over frames, so no
   script passes the 2 ms budget in one (on the old path `system/menu` takes 4.3 ms and `system/mods-tab` 3.1 ms, its
   first-render JavaScript and cold page faults): the page mounted closed and built up a section a frame, a `List`'s
   rows only as `range` asks for them, the UI thread laying out what has come.
4. **The old path deleted** (done): the renderer's old mods' UI, the snapshot block and its `MkwVkHost` members
   (version 68), the old service, `longshot-game`'s block writer, the fake game's old UI helper,
   and `longshot/capture` (its thumbnails may come back as a feature of their own). Dear ImGui went too
   (#2434): the renderer draws with a painter of its own (`gpu/vk/vk_paint.cpp`).
5. **Next: the renderer's own drawer** of the contract at the renderer's swap (the SDF pass; per-side borders, see below).

### Open questions of the spike

- The UI is one present behind its input (the thread runs beside the present); a synchronous tick on the presenting
  thread would remove that frame at the present's cost.
- The controller's focus model is the old UI's nav ported; bevy_input_focus scores by edge distance with an alignment
  gate and penalty: the same shape, kept as the old one so players' habits hold.

## Deferred

- **Code modules that write the game's code at their start-up** (exlaunch and the like: a `subsdk` with a system call
  that makes or maps code memory). The spec's plan is to run such a start-up once at build time in a confined AArch64
  emulator, check its writes as data and apply them as a patch, cached by hash. Not built, and no interpreter, emulator
  library or native run stands in: the build leaves such a module out with its reason (`game_files::modules::refusal`,
  "running that start-up when the game is built is not supported yet"), which the build log and the Mods tab's
  "left out" line show. Revisit after #2286 and the new IR settle.
- **Mods' glTF models are lit by one fixed light from above** (`shaders/model.frag`'s `kLight`) where the spec's 10.1
  asks for the scene's sun: use the game's sun direction once the renderer exposes it.
- **A camera rig on a bone's own matrix.** Today a rig follows a bone through a hidden actor attached to it
  (`camera.follow`, a frame behind the bone); a true bone-matrix site needs the bone matrices' layout and a site after
  the skeleton's update.
- **Hiding Link's head for a first-person eye.** Only the whole model's shown byte is known, not its parts; a rig's
  `near` around 0.2 m with the eye inside the head stands in.
- **Code signing comes later.** The runtime design (#2434: the runtime built once in CI, the game module and the DLSS
  plugin linked on the player's PC) leaves Authenticode signing of the runtime and the builder out for now: only
  `SHA256SUMS` is signed, as today, and the builder checks the runtime against it when it unpacks it. Which certificate
  (a paid OV one, Azure Trusted Signing, SignPath's open-source programme) is decided when signing is built; the key
  would be a sealed release secret, opened only on the deploy runner. The locally linked game module and plugin stay
  unsigned, as a game folder is today.
- **A game→launcher action (open Mods) is a separate design, later.** The game knows no launcher: no launcher's name
  or program in the build record or the environment, and no action of the game's opens one.

## Errors

Every fallible public function returns a `thiserror` enum. API errors (`api::ApiError`) carry the schema's error class
(`ArgumentError`, `PermissionError`, `LimitError` ...), a message, and a stable code (`ApiError::code()`) that never
changes meaning; scripts see the class, native mods match the enum. Logging an error is the caller's choice, not a side
effect of making one.

## What was removed: native C mods

Native source mods are gone, with no replacement: no C mods and no wasm. A mod that needs native speed is a script with
data rules or its own hook sites, and Longshot's own native code is the system mods, in Rust, in the repository.
Removed: `host/modapi/native/longshot_native.h`, `host/modapi/native.c`, `native_core.c/h`, `nx2/native_mods.py`, the
`longshot/native` module and the `native` permission from the schema (`native.toml`, `api.toml`'s entries), the
launcher-facing `native_mods.txt`, and their docs (`docs/modding/native.md`). A mod.toml that asks for `native`
is refused with a message that says so. `longshot.d.ts` otherwise only grows.

## Fixed on the way

Each entry: what the C did, and why it was wrong. Behaviour players see is otherwise unchanged.

1. **Skip title's give-up clock ran while the Insert menu held the skip.** The 120 s limit counted wall time from the
   start, so a menu left open on the title for more than 120 s made the skip give up as soon as the menu closed. The
   clock now counts only time the skip is not held: it stops while the menu holds it and goes on after.
2. **Skip title's fallback press could be taken by the wrong screen.** A press tapped just before a screen opened (the
   fallback's blind A every 2 s, or a repeat) could be taken by that new screen, the file list (`SystemLoadList_00`),
   which the C then pressed again on its own timer: the list moved on before its own press, and the presses no longer
   matched the log. A wait that begins within 550 ms of one of the skip's presses (its A held 250 ms, plus the 300 ms
   settle) now counts that press as its own, logged so, and is pressed again only as a repeat of it: each screen gets
   exactly its own press.

3. **The Mods tab's permission answer wrote mods.json on the menu's thread** (`modrt_prompt_answer`'s save hook), racing
   the main thread's own writes of the same list. The answer is recorded under the lock, and the list is written on
   the main thread at the next frame.
4. **The dependency resolver could overflow the stack.** Its Tarjan was recursive, so a chain of thousands of mods ran
   the game's thread out of stack. It is iterative.
5. **The RomFS layers leaked tables.** Only 16 retired tables were kept; past that a replaced table was never freed.
   Each is now freed when its last reader lets go.
6. **The Mods tab's move rewrote the live layer table** while game threads read it (`romfs_swap`). It publishes a copy.
7. **Long RomFS paths could match the wrong entry**: keys were cut to 259 bytes. Nothing is cut.
8. **A placement patch set to an array turned every whole number in it into a float**, for any key. Only Translate,
   Rotate and Scale are floats, as the C's own comment said.
9. **A hash key past 64 bits read as 2^64-1** (with white space skipped before it). It is refused.
10. **A text patch's op was dropped without a failure** for a message file past 16 MiB, an archive past 256 MiB, or a
    created file's name the archive refused (that one even counted as applied). Each is a failure with its reason.
11. **A failed text read left an empty slot in the reader's cache**, read as no text afterwards. A failure keeps nothing.
12. **Behaviour-tree edits could write over the file's header**: a link's or a parameter table's offset outside the
    file was read as 0. Such an entry is refused or counted missing. A vec3 with a non-number no longer writes half of
    itself first, and an index sum that wrapped at 32 bits does not.
13. **Long behaviour-tree schema lines ran into the next** (cut at 511 bytes), so long tags or shapes could compare
    equal. Nothing is cut.
14. **A skin's files were handed out one by one**, so a failure part way left some written. They come back together.
15. **A changed actor's ActorParam that was not a dictionary** got Components written into its root array. It is refused.
16. **A component named twice was missed** past the first 162 names of a kit of up to 192. Every name is checked.
17. **Messages could be cut in the middle of a character.** Cuts stop at a character boundary.
18. **A build that named no vtable or method matched everything** (actors, player, rules). An address of 0 matched any
    first word or slot of 0, so a bogus actor, Link or controller was taken. Each match now needs a named, non-zero
    address.
19. **A dropped actor write was counted as made** when its compare-and-swap failed; it is counted by its state. A list
    slot's generation could wrap to 0, the "none" value; 0 is skipped.
20. **Attach called the game with half-written cells.** Such a bind now ends refused.
21. **The damage and spawn tables could be published out of step**, one failing and the other live. Both or neither.
22. **An item sink that gave an item deadlocked**: sinks ran inside the poll's lock. They run after it.
23. **The song list stayed empty for the whole run** when it was first read before the RomFS index was ready.
24. **A stale ocarina wait cleared a re-arm** made by another thread meanwhile. The clear is a compare-exchange.
25. **The age switch compared an uninitialised map name**, the follow-up log printed a pointer just set to null,
    ticket 0 read as waiting, and with no hold a controller or actor of 0 matched the flight's.
26. **A NaN stick was cast to an int** (undefined behaviour in C). It reads as 0.
27. **Unchecked game reads** in texts, the high-fps fixes, the barrier, the free camera, the graphics module and the
    loops are bounded; an unreadable word gets the game's own behaviour.
28. **The menus' item key was copied without marking its pages**, so the renderer's watch missed it.
29. **A refused Voice language call left a stale x0 as the answer.** It answers "not written" and logs once.
30. **Cheats in regions 2 and 3 (alias, ASLR) read and wrote real memory** at base 0 plus the offset. They reach
    nothing now.
31. **A cheat write that ran into main's code got through**: only its first byte was checked. Every byte is.
32. **Cheat opcodes 1 and 9 compared the whole value word at widths 1 and 2**; dmnt cuts it to the width.
33. **Cheat words were read with `strtoul`**, which took `0x12`, `+1234567` and `-1234567`. A word is eight hex digits.
34. **A cheat file that could not be read, or was over 4 MiB, was skipped silently.** It is reported.
35. **An int argument of i64::MIN overflowed the range check.** It is refused.
36. **`romfs::stat` took a folder for a file of size 0** (the host answers 2 for a folder; the test was `!= 0`).
37. **`romfs::list` took an empty folder for none and a missing one for an empty one** (the host answers a count, or
    -1 for no folder).
38. **#2411's `hos_guest_mark` marked only the first and last page of a write**, so a write longer than a page left the
    pages between unmarked for the renderer's captures. It marks every page.
39. **#2411's guest-word wait and wake called `WaitOnAddress` directly**, which needs a library the game does not link
    on Windows. They use the functions `hos_thread.c` already loads from `kernelbase.dll`.
40. **The free camera's and flight's Page Up and Page Down** asked for keybind names that do not exist ("Page Up"), so
    the keyboard could not climb or sink. They use "PageUp" and "PageDown".
41. **The prebuilt `liblongshot_rs.a`'s key read only `longshot-rs/` and `game/crates/`**: a change to a system mod's
    crate, `sites.def`, the site tables, `game/modapi` or the vendored engine linked a stale library. The key covers
    them.
42. **The size table's fit sized a file by the top mod's copy** (`game/mods.c`'s `fit_sizes`, from before the layers
    made files of several mods' copies). A merged archive served in the copies' place can be larger than any one of
    them, so its entry came out too small and the game could not load it. The fit sizes the file the layers serve.
43. **A rebuild kept the start's merged size table** (`host/romfs_layers.c` carried the paths served whatever the
    layers have over to a rebuild's table), so a mod file grown or added while the game ran had no entry for its new
    size. A rebuild's fit drops it and fits again.

44. **The Mods tab's switch and move wrote `mods.json` on the menu's thread** (`hos_mod_edit`'s `write_state`), while
    the mod runtime's loader wrote the same file on the main thread, each from a list of its own. One list, the
    loader's, takes the menu's edits by id and writes the file on the main thread at the next frame.

45. **A `mod:` import's function threw for more than 16 arguments** (`n_import_fn`'s `modrt_throw`) instead of
    answering a promise, so a caller awaiting it got an exception at the call. Every refusal of a call is its promise
    rejected.
46. **`registry(name).changed.on()` with a name that is no registry's returned an exception with none pending**
    (`n_reg_watch`: `on && !reg` gave `JS_EXCEPTION` when `registry_ok` refused the name, before any throw). It is an
    `ArgumentError`.
47. **The mods' mix left the end of a long audio frame unmixed.** `modaudio_mix` cut a call of more than 1024 frames
    to 1024: the frames past it got none of the mods' sounds and none of the limiter. The Rust mixes such a call 1024
    frames at a time.
48. **No host called `game_set_confined`**, so the loader never started a player's script mod but with `HOS_SANDBOX=0`:
    the sandbox it waited for was still on the mod API branch. The process sandbox and its broker are in the host now
    (`docs/dev/reference/sandbox.md`), every run confines itself by default, and `host/hos_main.c` tells the game side
    once its log is open. The branch confined only a run with a script mod on; the game side's `HOS_SANDBOX=0` took
    only `0`, where the host takes `off`, `false` and `no` too: it takes the same words now.
49. **A confined game could not keep a grant taken back.** `mods-trust.json` is read-only to it, so the loader's write
    of an unsafe grant taken back failed and the grant came back at the next start. It asks the broker now
    (`game_host.h` `hos_trust_set`), which keeps a change only when it narrows the file (`api::loader::trust::record`,
    `game.h` `game_trust_record`).
50. **A script mod turned off in the Mods tab kept what it made** (the Rust port's, not the C's): `QuickJsHost::stop`
    destroyed the runtime without telling the next reap, so the loader never ran `Services::mod_stopped` for it (its
    journal, claims, timers and subscriptions' services stayed). The reap tells it, as the trait says.

51. **An eval's reply lost the lines it wrote once the mod's log was full** (the control bridge's `mod_eval`): the lines
    after the eval's start were taken by the kept list's length, which stops growing at its cap. They are counted by how
    many lines the mod ever wrote.

Further entries are added by the commit that fixes them.

Ported, not fixed here: #2272's self-review fixes, which #2286's head has in C, keep their behaviour in the Rust:

- **Republishing the live rule table freed it under its readers** (#2272 self-review). Publishing the same table again
   retired it while it was still the live one. It is now a no-op.
- **A handler chain lost the site's callee** (#2272 self-review). A handler's own calls into the game reached other
   replace sites, which overwrote the thread's `hos_site_callee`, so the site's own callback called the wrong function.
   The chain now keeps the site's callee and puts it back before each handler and the callback.
- **The chain's cursor was the OS thread's** (#2272 self-review). A fiber that resumed on another OS thread inside a
   handler lost its place in the chain. The cursor is now the guest context's.
- **A removed handler could be let go while still running** (#2272 self-review). The grace period now waits for the
   site's readers to be seen at zero before what the handler uses is dropped.
- **Run-time handlers on outcome sites** (#2272 self-review) were accepted, though nothing ordered their answer with the
   game's other threads. They are refused.
- **Voice Language read past the container's count as no option** (#2272 self-review). The game's own getter reads such
   an index as entry 0; the C refused it, so the option was lost after a restart. It reads as the game does.
- **Skip title's hook path pressed on after the load began** (#2272 self-review). Once the check's A was taken and a
   load began, further presses landed on the load and the spawn. They stop once the loading flag rises after the press.

## Behaviour changes players see

Not fixes: what the clean break changes on purpose, for the release notes.

- **Cheats' old switches.** The C kept each cheat's on/off in `mods.json`'s `"cheats"`. The cheats system mod keeps them
  in its own global storage and does not read `mods.json`'s list: a player's cheats switched on before this build start
  off once, and are switched on again in the Mods tab ([system mods](../docs/modding/system-mods.md#settings-and-switches-that-were-the-engines)).
- **Discord's `discord_status`.** The Discord status is the `discord` system mod's switch in the Mods tab
  (`profile.json`); the old `longshot_options.ini` line `discord_status=` is not read, and the key is retired, never
  reused (`tests/test_menu_ini_keys.py`'s `RETIRED`).
- **A stricter cheat parser** (`mods/cheats/src/parse.rs` `word`). A cheat's word is exactly eight hex digits. The C took
  any eight characters `strtoul` read whole, so `0x123456`, `+1234567` and `-1234567` (negated) were words; a line with
  one no longer reads as a word.

## Where each C file went

The C is replaced, not kept beside the Rust: every file on the left is deleted. None of the game side's C is left: the
Insert menu's Mods page (`game/mods.c`, `mods_list.c/h`) went with "The Mods page in Rust" (Still to port, 9).
"Ported from untested C" in a commit means its C (Phase 5 of the mod API: audio and audio groups, saved flags,
pause-menu slots, behaviour-tree calls) never ran in the game.

### The game's features (as #2411, `game-boundary` at `f79e6c57`, moved them)

#2411 moved the game's C out of `host/` into `game/`, behind `game/game.h` and `host/game_host.h`, and gave the host's
hooks generic names (`hos_game_state` is `game_state`). The Rust exports those names where it takes a function over.

| C (#2411's path) | Rust |
|---|---|
| `host/game_call.c`, `game_call.h` (the host's: they stay) | `guest::call`, `game_core::call`, through `host-sys` |
| `game/flags.c`, `flags.h` | `game_core::flags` |
| `game/phases.c`, `phases.h` | `game_sites::phase` |
| `game/sites.c`, `sites.h`, `sites.def` (`game/sites/` the tables) | `game-sites` (the site tables are the list; `sites.def` is gone, its facts in the rows); `hos_site_callee`, the thread-local the lifted code writes, is the game module's (`builder/rt/a64_rt.c`) |
| the mod API's `host/game/{actors,attach,camera,items,locations,pad,pause,player,queries,rays,rewards,rules,skips,songs,spawn,state,texts,watch}.c` (never in #2411: Phase 5's tip) | `game_core::{actors,attach,camera,items,locations,pad,pause,player,queries,rays,rewards,rules,skips,songs,spawn,state,texts,watch}` |
| the C hook sites' callbacks | each callback beside its feature; the registrations in `game_core::engine`. The renderer's six (the scene format, dynamic resolution, the fixed scale) are `game_core::render`'s, over the host's state through `host_sys::render` (they were `host/render_sites.c`) |
| the C heap retry | `game_core::fixes::heap_retry` (core) |
| the C job barriers | `game_core::fixes::barrier` (core) |
| the C high-frame-rate fixes | `game_core::fixes::high_fps` (core) |
| the C damaged-file stand-ins | `game_core::fixes::damaged_files` (core), exported as `hos_stand_in_damaged` |
| the C texture heap compaction | `game_core::fixes::tex_compact` (core) |
| the C OptimizeChangeBank hold | `game_core::fixes::ocb_hold` (core; its switch is a setting) |
| the C state tap | `game_core::state_tap` (core), exported as `game_sample_*`, `game_watch`, `game_poll` |
| the C debug tools (hos_main.c's game half: the Debug tab's tools, the bridge's game commands, the opening's skip (now `mods/skip-title`'s two `rules.skips`, over `game_core::skips`), the save trace, Link's pose), the teleport check and the cheats' item table | `game_core::{travel,session,debug,player}`, `longshot-game::{control,input,cheats}`, `mods/cheats` |
| the C menu mouse | `game_core::menus` (the menus' mouse; core) |
| the C widescreen sites, `game/hos_wide_ui.c` (`host/hos_wide_size.h` stays the host's) | `mods/widescreen` |
| the C text step and text size | `mods/text` |
| #2411's `game_core::fov` (`game/crates/game-core/src/fov.rs`), `game_core::options` | `mods/fov`, TypeScript over `camera.setFovScale`, and the core's lens `game_core::camera::lens` (game-core exports nothing) |
| the C damage scale | `mods/damage`, TypeScript over `rules.damageTaken`'s last rule; heart protection the core's (`game_core::engine`) |
| the C sprint, the walk rows | `mods/sprint-walk` |
| the C autoload | `mods/skip-title`, TypeScript over the engine's title skip (`system.titleSkip`, `api::title_skip`: the title graph changed, the save picked as the file list does); the newest save and the launcher's slot `api::save_start` |
| `game/cheats.c`, the cheat rows | `mods/cheats` (its list through `hos_cheat_info`/`hos_cheat_set`'s successors) |
| the C heart containers | `mods/heart-containers`, TypeScript over `romfs.load`, `game.flags.placement` and `player.provideStat`; the pieces' sum the core's (`game_core::travel`) |
| the C shadow resolution and fit | `mods/shadows` |
| the C voice language | `mods/voice-language` |
| `game_core::engine`'s `camera.followYaw` over `host/mouse_native.c`'s option 45 | `mods/camera-centering` (the host keeps the mouse camera's input) |
| `host/audio_source.h`'s sound classes, the renderer's Controller speaker rows for them | `mods/controller-speaker`, TypeScript over `audio.routeToPad` (`audio.pad`); the host keeps the archives' reading and the speaker (`host/audio_source.c`, `host/pad_speaker.c`) |
| the C area names | `mods/area-names` (and its banner, new: the place's name at the top of the screen on entering an area, through `longshot/ui`) |
| `game/discord_activity.c/h`, `discord_rpc.c` | the `discord` script system mod (`game/mods/discord`), which already did this over `longshot/ipc` |
| `game/texts.c` | `content::texts` (the console's wording made the PC's) |
| the C folder layout | `longshot-game::layout` |
| `game/mods.c`'s RomFS index, size table and cheats' part | `api::loader` (`Loader::publish_layers`: each layer's files, member files and patch files, the merged files of `content::merge`), `content::layers` (the size table's fit: `content::restbl`, `Builder::fit_sizes`, called by `publish_layers`) through `longshot-game::romfs` (`hos_mods_romfs`, `hos_mods_file`, `hos_mods_dir_extras`); the cheat files and their switches `mods/cheats` |
| `game/mods.c`'s Mods page (`hos_mods_init`, `hos_mod_info`, `hos_mod_edit`, `hos_mods_changed`: the list, its order and switches, the ExeFS patches' state, `modcache/mods_json.txt`, `mods.json` carried into the user folder), `game/mods_list.c/h` | `api::loader` (`Loader::scan`, `list`, `tab`), run by `game_init`; `longshot-game::mods_page` (`game_mods_snapshot`, `game_mod_edit`, `game_mod_setting_set`, `game_mod_permission_set`, `game_mod_prompt_answer`), which `MkwVkHost` version 50 hands the renderer (Still to port, 9) |
| `game/menu/rows.c` (the game's static rows) | each system mod's settings through `MenuHandle`, each placed by its declaration |
| the game parts of `host/nn_hid.c`, `nn_vi.c`, `hos_thread.c`, `control.c`, `input_movie.c`: the walk (`walk_held`, `walk_percent`, `move_keys_stick`), the ocarina's note wait (`hos_oc_wait`, `hos_oc_last_kind`, `hos_oc_beat`), `realtime_step`'s game part, `hos_camera_scale`, `hos_text_scale`, `hos_movie_frames`, the whole-frame counters and the loops' step (`host/frame_whole.h`, `loop_step.h`), `hos_gfx_module`, `hos_input_movie_option` | `longshot-game::{input,sysmods,runtime,control}` through `game.h` (`game_walk_read`, `game_walk_stick`, `game_note_wait`, `game_note_wait_poll`, `game_note_kind`, `game_presented`, `game_camera_scale`, `game_clock_read`, `game_movie_seen_ns`, `game_movie_setting`, `game_movie_setting_value`), over `game_core::video` and `mods/sprint-walk` |
| `gpu/vk/menu/{sprint,walk,widescreen,discord}.cpp`, the cheat and debug rows of `debug_tools.cpp`, `camera.cpp`'s game rows | each system mod's settings, each placed by its declaration |
| `gpu/vk/menu/{crt,colour_vision}.cpp` | `mods/crt`, `mods/colour-vision` (settings and an output effect each, their shaders in their folders, through the public `longshot/gfx`); the renderer's CRT and colour-vision passes are gone ([The post-process interface](#the-post-process-interface)) |

### The mod API (Phase 5's tip, `2596a0e3`)

| C | Rust |
|---|---|
| `host/mods.c`, `mods_list.c/h`, `mods_trust.c/h`, `mod_switch.c`, `mod_resolve.c` | `api::loader` (`list`, `trust`, `resolve`) |
| `host/mod_manifest.c/h`, `mod_json.c/h` | `api::manifest` (serde) |
| `host/modapi/loader.c`, `system.c`, `system_mods.h` | `api::loader`, `api::system` |
| `host/modapi/runtime.c`, `worker.c`, `bindings.c`, `sourcemap.c`, `ts.c`, `ui_module.c` | `script::{runtime,worker,bind,sourcemap,ts,modules}` |
| `host/modapi/longshot_api.h` (generated) | `api::bindings` (generated by `schema` in `api`'s `build.rs`) |
| `host/modapi/services.c` | `api::services::{longshot,log}` |
| `host/modapi/services_game.c`, `writes.c` | `api::services::{game,player}`, `api::writes` |
| `host/modapi/services_input.c`, `input.c`, `camera.c` | `api::services::{input,camera}` |
| `host/modapi/journal.c` | `api::journal` |
| `host/modapi/perms.c`, `claims.c` | `api::perms`, `api::claims` |
| `host/modapi/settings.c` | `api::settings` |
| `host/modapi/storage.c/h` | `api::storage` |
| `host/modapi/timers.c`, `dev.c`, `watch.c`, `mod_watch.c/h`, `reload.c`, `host/mods.c`'s `hos_mods_hot` | `api::services::{time,dev}`; `api::watch` over the host's `host/mod_watch.c` (`host_sys::watch`), the reload `api::loader::Loader::reload`, the layers' rebuild `api::loader::hot` (`Loader::hot_layers`), the map's reload `api::services::reload`; the rescan and the list read again not yet (Still to port, 4) |
| `host/modapi/items.c`, `actors.c`, `attach.c`, `spawn.c` | `api::services::{items,actors}` |
| `host/modapi/rules.c` | `api::services::rules` |
| `host/modapi/game_events.c`, `text_shown.c`, `worldstate.c`, `world.c`, `travel.c` | `api::services::{game,world}` (`reload.c`: `api::services::reload`, above) |
| `host/modapi/memory.c`, `hooks.c` | `api::services::{memory,hooks}`; the in-place visits through `longshot-game::hosts::InPlaceVisits` and `game_sites::phase::in_place`; `host/game/sites.c`'s `hos_modsite_engine_*` are `chain::add` and `chain::remove_retired` |
| `host/modapi/gfx.c`, `gfx_world.c` | `api::services::gfx` (post-process passes, the world layer); the renderer's lists in `longshot-game::{post,world}` (`game_post_passes`, `game_post_report`, `game_world_draws`, `game_world_models`); the glTF models (new: `api::services::models`, `content::assets::gltf`) |
| `host/texture_packs.c/h`, `host/modapi/recipes.c`, `host/ktx2_decode.c/h` | the rules and formats in `content::textures` (the index, the numbers, `recipe.json`, an upscale recipe's job) and `content::assets::ktx2`; the start in `api::textures` (`Loader::texture_packs` lists the packs); the renderer's `game_texture_replacement*` and the upscale job's thread in `longshot-game::textures`; the sun's shadows' recipe in the shadows system mod (`resolution_with`) |
| `host/bwav_write.c/h`, `host/modapi/content.c`'s `make_bntx`/`make_bwav` | `content::assets::bwav` (the writer, its reader and the mixer's step), `content::assets::recipe` (the output recipes' makers) |
| `gpu/vk/fx_spirv.h` (`fx_spirv_check`, `fx_spirv_source`), as the host's check | `longshot-game::spirv` (the renderer keeps its header for its own check) |
| `host/modapi/audio.c`, `audio_mix.c/h`, `audio_groups.c/h` | `api::services::audio`, `api::services::audio_mix` (`decode`: the WAV reader; `ring`: a streamed voice's ring; `groups`) (ported from untested C) |
| `host/audio_dsp.h` (the mod API branch's: the biquad, the low pass and the reverb the mods' bus shares with `nn_audio.c`) | `api::services::audio_mix::dsp` (the mods' side; `nn_audio.c` keeps its own) |
| `third_party/stb_vorbis` (the mods' Ogg Vorbis) | `longshot-game::hosts::Ogg` over `lewton` |
| `host/modapi/ui.c/h`, `ui_images.c/h` | `api::services::ui`, `api::services::images` (the old `api::services::ui` and `longshot-game::ui` are gone: UI) |
| `host/modapi/together.c/h`, `net.c` | `api::services::{together,net}`; the engine's side `script::{export,natives,modules}` |
| `host/modapi/inspect.c` | `api::services::inspect`, `longshot-game::inspect` |
| `host/broker_net.c`, `broker_net.h`, `broker_net_frame.h`, `ipc_endpoint.h` | the host's, unchanged but `game_system_ipc` (`longshot-game::net`); the game side's link `host/net_link.c` (`hos_net_*`), bound by `host_sys::net` |
| `host/modapi/control_mods.c` | `longshot-game::control_mods` (`game_control_mods`, one JSON request and answer) |
| `host/modapi/files.c`, `content.c`, `content_read.c` | `api::services::{files,content}` over `content`; the content stage's run and its cache (`content_stage`, `plans/`, the outputs written) `api::loader::stage` (`Loader::content_stage`), its runtime `script::content` (`ContentModules`, an `api::script::ContentRunner`), run by `game_init` (`longshot-game::runtime::content_stage`); `content_read.c`'s reader thread's reads in `longshot-game::reader` |
| `host/modapi/audio_mix.c`'s `modaudio_mix` call in `nn_audio.c` | `game_audio_mix` (`longshot-game::hosts`) over `api::services::audio_mix::Mixer` |
| `host/modapi/testing.c` | `script::testing` (the runner, `Batch`), `longshot-game::mod_tests` (the start's switches, the batch run, the end); `hos_main.c`'s `mod_tests_args` and quit thread are `game_start_args` and `hos_quit` |
| `host/romfs_layers.c/h`, `mod_read.c/h`, `mod_assets.c/h` | `content::{layers,read,assets}` |
| `host/romfs_merge.c/h` (member files, typed patches, the content stage's new packs; `modcache/files/`, `members.txt`), `host/mods.c`'s `index_patches`, `index_content`, `index_members` | `content::merge` (`merge`, over a `Rom`: `HostRom` the game's), called by `Loader::publish_layers` before the size table's fit; with it `mods.c`'s `merge_archives` (several mods' whole copies of an archive made one, a record beside each), the skins and the model and animation checks (`RomfsAssets`, over `content::assets`), `modcache.c`'s `modcache_trim` (`merge::sweep`) and `host/modapi/content.c`'s `ainb_schema` (`merge::ainb_schema`, called by the content stage) |
| `host/mod_text.c/h` (`336075ba`, the named tags) | `content::text` |
| `host/mod_content.c/h`, `mod_content_pack.c`, `mod_archive.c/h`, `mod_patch.c/h` | `content::{plan,pack,archive,patch}` |
| `host/mod_ainb.c/h`, `mod_ainb_add.c/h`, `mod_ainb_model.c/h` | `content::ainb` (behaviour-tree calls: ported from untested C) |
| `host/modapi/native.c`, `native_core.c/h`, `native/longshot_native.h` | removed |
| `modapi/generate.py` | `schema`, `schema-gen` |
| `modapi/schema/*.toml`, `modapi/{ui,together,testing,behaviour}/*` | `game/modapi/` (unchanged but `native`) |
