# The game side in Rust: the design

This is the contract the Rust code under `game/` follows. It is short on purpose: what each part owns, the rules
between parts, and where every piece of the C went. Read it before you change a crate's public items, and change it in
the same commit when you do.

The game side is everything that is about Ocarina of Time rather than about the Switch: the hook sites and their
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
| System mods, shipped, can be turned off, never deleted | text speed and size, Field of view, Damage taken, sprint and walk, widescreen UI, Skip title and autoload, cheats, heart containers, shadows, Voice language, OCB hold's switch, area names, Discord, the mod inspector, the CRT and colour-vision shaders, the game's settings menu | `game/mods/<name>/` |

A system mod is either native (a Rust crate implementing `api::Mod`) or a script (TypeScript, as `discord` and
`mod-inspector` are today). Both kinds use the mod API and only the mod API.

## The crates

One Cargo workspace at the repository's root. One staticlib, `longshot-rs`; everything else is an `rlib`. (The hook-site
runtime is `game-sites`, since the builder has a crate `sites` already: the tables' reader.)

| Crate | Path | Owns | `unsafe` |
|---|---|---|---|
| `guest` | `game/crates/guest` | `GuestCtx` (a guest thread's registers, borrowed for one call), `GuestPtr<T>` (a checked guest address of a `Pod` type), `GuestAddr`, vector registers. The only crate that touches guest memory. | yes, each block with `// SAFETY:` |
| `host-sys` | `game/crates/host-sys` | The FFI to `host/game_host.h`: raw `extern "C"` declarations by the header's names, the `Ctx` layout, and thin safe wrappers (log, options, clocks, input, keys and input movies, the menus' mouse, RomFS and `.zs` reads, named locations, the host's features and C site callbacks on game sites, guest ranges, words and marks, system-region allocations, word waits and virtual cores, folders and switches), each with a `fake` branch for tests. What the header has no function for (the network engine, the controller watch, rumble, the pointer capture) answers as a host without it. | yes, FFI only |
| `oot` | `game/crates/oot` | The game itself, typed: named addresses and field offsets, `#[repr(C)]` mirrors of the game's structs, `game_call` bindings, and the game services the API reads through (flags, actors, items, camera, pad, player, state, texts, pause, spawn, attach, rays, rewards, watch). Also the core fixes. No raw offset outside `oot::layout`. | no |
| `game-sites` | `game/crates/game-sites` | The hook-site runtime: each site's flag and slot (exported to the lifted code), handler chains, data-rule values and tables, outcome sites, retiring and reclaiming, the frame phases and the `MainThread` token. | yes: exports read by the lifted code |
| `api` | `game/crates/api` | The mod API: the `Mod` trait, the value model, the bindings generated from the schema, every service, permissions, the undo journal, storage, settings, events, claims, the mod registry and loader. | no |
| `content` | `game/crates/content` | What mods add to the game's files: the RomFS layers over the host's index, the text layer (MSBT and the named tags), content packs, archives, patches, behaviour-tree edits. | no |
| `script` | `game/crates/script` | Script mods: the `Engine` trait, QuickJS-ng behind our own small FFI (`third_party/quickjs-ng`, compiled by the crate's `build.rs`), budgets and faults, the TypeScript compiler (oxc), source maps, workers. | yes: the QuickJS FFI |
| `schema` | `game/crates/schema` | The API's schema (`game/modapi/schema/*.toml`) read and checked, and every output made from it: the Rust bindings (used by `api`'s `build.rs`), `longshot.d.ts`, `reference.md`, `permissions.md`, `schema.json`, the guide's generated blocks. | no |
| `mod-format` | `game/crates/mod-format` | `longshot mod format`: a mod's JavaScript and TypeScript formatted with oxc's formatter, in the game binary. | no |
| `schema-gen` | `game/tools/schema-gen` | The dev tool that writes the schema's outputs into the repository (`--check` compares). Replaces `modapi/generate.py`. | no |
| `longshot-game` | `game/crates/longshot-game` | `game/game.h`'s functions, `extern "C"`: start-up, the frame, input hooks, the control bridge, the input movie's hooks, menu rows, the options file's game lines, post-process passes, the world layer, the mods' audio mix. Wires the crates together (the services' host parts, the loader's packages, `content.read`'s reader, the effects' SPIR-V check) and registers the native system mods. | yes: exports |
| `longshot-rs` | `longshot-rs/` | The one staticlib linked into the game binary. Depends on `longshot-game`; later on the host's and renderer's crates. | no |
| system mods | `game/mods/<name>` | One crate (or TypeScript folder) a mod. | no |

Dependencies point one way:

```
host-sys  <-  guest  <-  game-sites  <-  oot
host-sys  <-  content
oot, game-sites, content  <-  api  <-  script
api (and guest, for a site handler's registers)  <-  game/mods/*
everything  <-  longshot-game  <-  longshot-rs
schema: a build dependency of api, the library of schema-gen
```

The loader in `api` starts script mods through a trait of its own (`api::script::ScriptHost`), which `script`
implements, so `api` does not depend on the interpreter. A system mod depends on `api` (and `guest`) alone; never on
`oot`, `game-sites`, `content` or `host-sys`.

**Libraries.** serde, serde_json, thiserror and toml, as the builder. Also:

- `oxc_*` =0.157.0 (`script`): the TypeScript compiler the C build already linked, the same release and options.
- `cc` (`script`'s build dependency): compiles the vendored QuickJS-ng C for each target with the right compiler and
  flags (`x86_64-pc-windows-gnullvm` included), which a hand-written `build.rs` would get wrong.

- `oxc_formatter` and `oxc_formatter_core` (`mod-format`): oxc's formatter, oxfmt's engine, so `longshot mod format`
  runs in the game binary and a mod's author needs no Node (Node stays optional, for type checking). oxc does not
  publish it, so it comes from oxc's repository at `crates_v0.157.0`, the compiler's release, and the oxc crates both
  use are patched to that tag (`[patch.crates-io]`): one copy, the same source as crates.io's 0.157.0.
- `miniz_oxide` (`content`): inflate for mods' zip packages and PNGs, the Rust port of the miniz the C used.

Nothing else. The oxc crates come from crates.io, pinned by checksum in `Cargo.lock` as the builder's are, not from
`third_party/oxc/vendor`: players no longer compile Rust (they link the prebuilt `liblongshot_rs.a`), so the offline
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
| any game thread, at a hook site | site handlers | its own `GuestCtx`, atomics, a handler's own `Sync` state, published tables |
| host threads (the decoder, workers, net, the TypeScript compile at start-up) | what a service hands them | channels and `Arc`s only |
| the renderer's threads (the menu) | reading published snapshots, setting a setting | `api::settings::Published`, atomics |

`game_sites::MainThread` is a zero-sized token that is neither `Send` nor `Sync`. Only the frame phase creates one, on the
main thread, for the length of the phase; tests make one with `MainThread::for_tests()` (feature `test-support`).
Every service method that needs the main thread takes `&MainThread` (or a `ModCx`, which holds it), so calling one from
a site handler or a host thread does not compile. State that the main thread owns lives in a `MainCell<T>`, which is
`Sync` but lends its value only to a holder of the token.

A site handler gets a `&mut GuestCtx` and nothing else. What it reads is either its own atomics or a table published
whole (an `Arc` swapped in, the old one retired). Rules a script sets reach the game this way: never a script call on a
game thread.

## Site chains

`game/sites.def` lists every site the host knows, as today (`HOS_SITE`, `HOS_SITE_ENGINE`, `HOS_VALUE`, `HOS_TABLE`,
`HOS_SITE_OUTCOME`, `HOS_MODSITE`). `game-sites`' `build.rs` reads it and generates, for each site, the two symbols the
lifted code names (`hos_site_on_<ident>`, a byte, and `hos_site_fn_<ident>`, the slot), its dispatcher, and its entry in
the table. The lift and its key do not change.

- **A site's own callback** (`HOS_SITE_ENGINE`'s, or one set at run time) runs last, innermost.
- **Handlers** (`Sites::add(site, priority, handler)`) run lowest priority first, the earlier added first among equals.
  Each runs the rest with `cx.next()` and returns the site's answer. One that does not call `next` stops the chain.
- **A handler is Rust** (`fn(&mut SiteCx<'_>) -> i32`) or C (`unsafe extern "C" fn(*mut Ctx) -> c_int`, for the host's
  own features that sit on sites: zstd, prompts, the mouse look, the scene format).
- **The callee.** A replace site's hook stores the function it wraps in the thread's `hos_site_callee`. The chain keeps
  the site's own and puts it back before each handler, since a handler's own calls into the game reach other replace
  sites, which store theirs.
- **The cursor is the guest context's,** not the OS thread's: a fiber can resume on another OS thread in the middle of
  a handler, and its chain goes on there. A context claims a place at its first chain and keeps it.
- **Outcome sites** (`HOS_SITE_OUTCOME`: a branch, allow, jump, replace or can-return site on a worker thread) take no
  handler and no callback at run time: `add` and `set` refuse them with `SiteError::Outcome`. Their engine callback
  alone answers, since nothing would order a run-time answer with the game's other threads.
- **A system mod on an outcome site** sets a data rule through the API; the site's engine callback, installed at start
  by the core, applies it. The mod never owns the site, so turning it off is a change of the rule, which is ordered.
- **Removing a handler** returns at once; a hook already in the chain on another thread may still run it. The removal
  hands back a `Retired` guard: what the handler uses is let go only once the site's readers have been seen at zero
  after the removal (the grace period), at the next reclaim (the acquire phase).
- **Tables.** A data rule's table is published whole (`Tables::publish`, one atomic exchange); the old one is retired and
  freed once its readers have been seen at zero. Publishing the live table again is a no-op, not a retirement (a
  republished live table was freed under its readers before).
- **A mod's own sites** (its namespaced `sites.toml`, placed at build time) get slots of the `HOS_MODSITE` pool; a mod
  holding `hooks.unsafe` handles them through `api::hooks`.

## The `Mod` trait

```rust
pub trait Mod: Send + 'static {
    /// The mod's manifest: its id ("system/<name>"), name, permissions, settings and the sites it handles.
    fn manifest(&self) -> &Manifest;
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

`ModCx` holds the `MainThread` token, the mod's id and grants, and its journal. Every service is reached from it
(`cx.settings()`, `cx.hooks()`, `cx.flags()`, `cx.gfx()` ...) and checks the mod's permissions exactly as the script
bindings do: the bindings call the same typed methods. Native system mods are registered at compile time, in one list
in `longshot-game` (`NATIVE_MODS: &[(&str, ModCtor)]`, each folder's name and its constructor); script system mods are found in the game folder's
`system_mods/` as today, trusted only when their files hash to the build's table.

**No back doors.** A system mod reaches the game only through `api` and the permissions it declares. When one needs
something the API lacks, the API grows: a service method with its schema entry, so a script mod can do the same.

## The undo journal

One journal, `api::journal::Journal`, records every effect of every API call that changes something outside the mod
itself, for every mod, system mods included. **Turning a mod off undoes everything it did.** An entry is one of two
kinds:

- **A write to the game's saved state** (a flag, an item, a placement's flag, a memory write): its place, the value
  before and the value the mod wrote. These follow the game's saves as the C journal did: a save asked marks what was
  made so far, written makes it saved, and a save loaded drops what was not saved. Turning the mod off puts back its
  unsaved writes at the next frame's writes, each only where the game still holds what the mod wrote.
- **A live effect** (a site handler, a data rule, a published table's part, a setting row, a post-process pass, a
  claim, a camera override, a pause or HUD hide, a UI tree, a world shape, a timer, a subscription, a spawned actor):
  a typed `Live` value whose undo is total. Turning the mod off undoes them all at once, newest first.

A service never keeps a mod's effect anywhere but in the journal and in its own per-mod state that the journal's undo
clears. Hot reload is a stop and a start through the same path, so it is uniform: every mod, every kind of effect.

## Settings

Every setting, the game's own included, is declared through the settings API:

```rust
pub struct SettingDecl {
    pub key: &'static str,          // the line in longshot_options.ini, or the id in mod.json
    pub kind: SettingKind,          // Toggle, Choice{choices}, Slider{lo, hi, step}, Number, Text{max}, Color, Keybind
    pub default: SettingValue,
    pub label: &'static str,
    pub help: &'static str,
    pub section: Section,           // tab and heading, laid out by the Game settings mod
    pub restart: bool,
    pub preset_exempt: bool,
    pub store: Store,               // Options (longshot_options.ini) or Mod(scope): global, profile or save
    pub legacy_id: Option<u16>,     // the old HOS_OPT_* number, for input movies recorded before
}
```

- **Keys never change.** A system mod's setting keeps today's key exactly, so `longshot_options.ini` reads the same and
  `tests/test_menu_ini_keys.py`'s FROZEN stays as it is. Settings with `Store::Options` are kept in the options file
  through the host, as today.
- **The `HOS_OPT_*` ids go away** on the game side: code reads a typed setting by key (`cx.settings().get::<bool>("sprint")`).
  `legacy_id` is kept only so an input movie that recorded an option change by number still replays.
- **The menu.** The "Game settings" system mod lays out the tabs, sections and order of every game row; each row's
  data (key, label, help, kind, range or choices, section, `after`/`before`) goes to the renderer through `game.h`
  (`GameSettingRow`, `game_setting_row`), with a getter, a setter and the value's text. (#2411's `GameMenuRow`s,
  `game/menu/rows.c`'s static rows with an option id, are gone: those rows are the system mods' settings.) The renderer
  only draws, through `MkwVkHost`'s game entries (version 49). A row that needs ImGui of
  its own (the Mods page's list) stays drawn by the renderer, its data through `game.h`.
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
map), behind `script::ts::compile`, so the fake game's `oxc-transform` still gives the same bytes.

## Node is optional for mods

A mod's author needs the game binary and nothing else: `longshot mod` (the game exe's mod tool, which runs
`assets/modding/packages/mod-tools/lib/game-cli.js` in QuickJS, hosted by the `modtool` module of the `script`
crate) checks, packs, formats (`mod-format`), types, tests and runs a mod. `longshot mod test` runs a mod's tests
against the fake game in QuickJS too, the mod in a context of its own as the game gives it one, so a test runs on
the engine the mod will run on. Node is for type checking with `tsc`, and for the two commands that still need it:
`shaders` (glslang) and `sites port` (a checkout's Python). A new tool goes into the binary, not into Node.

## The post-process interface

The renderer draws post-process passes; the game decides which. `game/game.h`:

```c
typedef enum { GAME_PASS_CRT = 1, GAME_PASS_COLOUR_VISION = 2, GAME_PASS_SHADER = 3 } GamePassKind;
typedef enum { GAME_PASS_BEFORE_UPSCALE = 0, GAME_PASS_AFTER_UPSCALE = 1, GAME_PASS_OUTPUT = 2 } GamePassPoint;
typedef struct {
    uint64_t id;                 /* stable while the pass lives */
    uint32_t kind, point;        /* GamePassKind, GamePassPoint */
    int32_t order;               /* lower first at one point */
    int32_t params[4];           /* CRT: filter (1..4), lines (0..2); colour vision: mode (1..3) */
    const char *code;            /* GAME_PASS_SHADER: GLSL fragment source (UTF-8), else NULL */
    uint32_t code_len;
} GamePass;
typedef struct { uint64_t generation; uint32_t count; const GamePass *passes; } GamePassList;
/* The passes to draw this frame. Any thread; the list stays valid until the generation changes twice. */
const GamePassList *game_post_passes(void);
```

The CRT and colour-vision system mods publish a `Crt` or `ColourVision` pass through `api::gfx::PostPass`; a mod's GLSL
effect is a `Shader` pass. Today's C++ stays where it is: the renderer's CRT and colour-vision code reads its
parameters from the list instead of from `opts`. No renderer code is rewritten here.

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
launcher-facing `native_mods.txt`, and their docs (`assets/modding/docs/native.md`). A mod.json that asks for `native`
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

## Where each C file went

The C is replaced, not kept beside the Rust: every file on the left is deleted. What is left of the game side's C is
the Insert menu's Mods page (`game/mods.c`, `mods_list.c`: the list, its order and switches, the ExeFS patches' state),
marked `(C)` in `game.h`. "Ported from untested C" in a
commit means its C (Phase 5 of the mod API: audio and audio groups, saved flags, pause-menu slots, behaviour-tree
calls) never ran in the game.

### The game's features (as #2411, `game-boundary` at `f79e6c57`, moved them)

#2411 moved the game's C out of `host/` into `game/`, behind `game/game.h` and `host/game_host.h`, and gave the host's
hooks generic names (`hos_oot_state` is `game_state`). The Rust exports those names where it takes a function over.

| C (#2411's path) | Rust |
|---|---|
| `host/game_call.c`, `game_call.h` (the host's: they stay) | `guest::call`, `oot::call`, through `host-sys` |
| `game/flags.c`, `flags.h` | `oot::flags` |
| `game/phases.c`, `phases.h` | `game_sites::phase` |
| `game/sites.c`, `sites.h`, `sites.def` (`game/sites/` the tables) | `game-sites` (`sites.def` stays the list); `hos_site_callee`, the thread-local the lifted code writes, is the host's (`host/game_call.c`) |
| the mod API's `host/game/{actors,attach,camera,items,locations,pad,pause,player,queries,rays,rewards,rules,skips,songs,spawn,state,texts,watch}.c` (never in #2411: Phase 5's tip) | `oot::{actors,attach,camera,items,locations,pad,pause,player,queries,rays,rewards,rules,skips,songs,spawn,state,texts,watch}` |
| `game/oot_sites.c` | each callback beside its feature; the registrations in `oot::engine`. The renderer's six (the scene format, dynamic resolution, the fixed scale) are the host's C, `host/render_sites.c`, installed by `oot::engine` through `host_sys::sites` |
| `game/oot_heap_retry.c` | `oot::fixes::heap_retry` (core) |
| `game/oot_barrier.c/h` | `oot::fixes::barrier` (core) |
| `game/oot_high_fps.c/h` | `oot::fixes::high_fps` (core) |
| `game/oot_damaged_files.c` | `oot::fixes::damaged_files` (core), exported as `hos_stand_in_damaged` |
| `game/oot_tex_compact.c/h` | `oot::fixes::tex_compact` (core) |
| `game/oot_ocb_hold.c/h` | `oot::fixes::ocb_hold` (core; its switch is a setting) |
| `game/oot_state_tap.c` | `oot::state_tap` (core), exported as `game_sample_*`, `game_watch`, `game_poll` |
| `game/oot_tools.c` (hos_main.c's game half: the Debug tab's tools, the bridge's game commands, the opening's skip, the save trace, Link's pose), `game/oot_teleport_check.h`, `game/oot_cheat_items.h` | `oot::{travel,session,debug,player}`, `longshot-game::{control,input,cheats}`, `mods/cheats` |
| `game/oot_menu.c` | `oot::menus` (the menus' mouse; core) |
| `game/oot_wide_sites.c`, `game/hos_wide_ui.c` (`host/hos_wide_size.h` stays the host's) | `mods/widescreen` |
| `game/oot_text_step.c`, `oot_text_size.c` | `mods/text` |
| #2411's `oot::fov` (`game/crates/oot/src/fov.rs`, which replaced `oot_fov.c`), `oot::options` | `mods/fov` over `oot::sysmods::fov` (the export `hos_oot_fov` went with `oot_sites.c`: oot exports nothing) |
| `game/oot_damage.c` | `mods/damage` |
| `game/oot_sprint.c`, the walk rows | `mods/sprint-walk` |
| `game/oot_autoload.c` | `mods/skip-title` |
| `game/cheats.c`, the cheat rows | `mods/cheats` (its list through `hos_cheat_info`/`hos_cheat_set`'s successors) |
| `game/oot_heart_containers.c/h` | `mods/heart-containers` |
| `game/oot_shadow.c`, `oot_shadow_fit.c` | `mods/shadows` |
| `game/oot_voice.c` | `mods/voice-language` |
| `game/oot_area_names.c/h` | `mods/area-names` |
| `game/discord_activity.c/h`, `discord_rpc.c` | the `discord` script system mod (`game/mods/discord`), which already did this over `longshot/ipc` |
| `game/texts.c` | `content::texts` (the console's wording made the PC's) |
| `game/game_layout.c/h` | `longshot-game::layout` |
| `game/mods.c`'s RomFS index, size table and cheats' part | `api::loader`, `content::layers` through `longshot-game::romfs` (`hos_mods_romfs`, `hos_mods_file`, `hos_mods_dir_extras`); the cheat files and their switches `mods/cheats`. The Mods page (`hos_mods_init`, `hos_mod_info`, `hos_mod_edit`, `hos_mods_changed`) and `mods_list.c/h` stay C |
| `game/menu/rows.c` (the game's static rows) | each system mod's settings through `MenuHandle`, laid out by `mods/game-settings` |
| the game parts of `host/nn_hid.c`, `nn_vi.c`, `hos_thread.c`, `control.c`, `input_movie.c`: the walk (`walk_held`, `walk_percent`, `move_keys_stick`), the ocarina's note wait (`hos_oc_wait`, `hos_oc_last_kind`, `hos_oc_beat`), `realtime_step`'s game part, `hos_camera_scale`, `hos_text_scale`, `hos_movie_frames`, the whole-frame counters and the loops' step (`host/frame_whole.h`, `loop_step.h`), `hos_gfx_module`, `hos_input_movie_option` | `longshot-game::{input,sysmods,runtime,control}` through `game.h` (`game_walk_read`, `game_walk_stick`, `game_note_wait`, `game_note_wait_poll`, `game_note_kind`, `game_presented`, `game_camera_scale`, `game_clock_read`, `game_movie_seen_ns`, `game_movie_setting`, `game_movie_setting_value`), over `oot::video` and `mods/sprint-walk` |
| `gpu/vk/menu/{sprint,walk,widescreen,discord}.cpp`, the cheat and debug rows of `debug_tools.cpp`, `camera.cpp`'s game rows | each system mod's settings; laid out by `mods/game-settings` |
| `gpu/vk/menu/{crt,colour_vision}.cpp` | `mods/crt`, `mods/colour-vision` (settings and a post-process pass); the C++ passes stay |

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
| `host/modapi/timers.c`, `dev.c`, `watch.c`, `mod_watch.c/h` | `api::services::time`, `api::dev`, `api::watch` |
| `host/modapi/items.c`, `actors.c`, `attach.c`, `spawn.c` | `api::services::{items,actors}` |
| `host/modapi/rules.c` | `api::services::rules` |
| `host/modapi/game_events.c`, `text_shown.c`, `worldstate.c`, `world.c`, `travel.c`, `reload.c` | `api::services::{game,world}` |
| `host/modapi/memory.c`, `hooks.c` | `api::services::{memory,hooks}` |
| `host/modapi/gfx.c`, `gfx_world.c`, `recipes.c` | `api::services::gfx` (post-process passes, the world layer, recipes); the renderer's lists in `longshot-game::{post,world}` (`game_post_passes`, `game_post_report`, `game_world_draws`) |
| `gpu/vk/fx_spirv.h` (`fx_spirv_check`, `fx_spirv_source`), as the host's check | `longshot-game::spirv` (the renderer keeps its header for its own check) |
| `host/modapi/audio.c`, `audio_mix.c/h`, `audio_groups.c/h` | `api::services::audio` (ported from untested C) |
| `host/modapi/ui.c/h`, `ui_images.c/h` | `api::services::ui` |
| `host/modapi/together.c/h`, `net.c`, `inspect.c` | `api::services::{together,net,inspect}` |
| `host/modapi/control_mods.c` | `longshot-game::control_mods` (`game_control_mods`, one JSON request and answer) |
| `host/modapi/files.c`, `content.c`, `content_read.c` | `api::services::{files,content}` over `content`; `content_read.c`'s reader thread's reads in `longshot-game::reader` |
| `host/modapi/audio_mix.c`'s `modaudio_mix` call in `nn_audio.c` | `game_audio_mix` (`longshot-game::hosts`) over `api::services::audio_mix::Mixer` |
| `host/modapi/testing.c` | `script::testing` |
| `host/romfs_layers.c/h`, `mod_read.c/h`, `mod_assets.c/h` | `content::{layers,read,assets}` |
| `host/mod_text.c/h` (`336075ba`, the named tags) | `content::text` |
| `host/mod_content.c/h`, `mod_content_pack.c`, `mod_archive.c/h`, `mod_patch.c/h` | `content::{plan,pack,archive,patch}` |
| `host/mod_ainb.c/h`, `mod_ainb_add.c/h`, `mod_ainb_model.c/h` | `content::ainb` (behaviour-tree calls: ported from untested C) |
| `host/modapi/native.c`, `native_core.c/h`, `native/longshot_native.h` | removed |
| `modapi/generate.py` | `schema`, `schema-gen` |
| `modapi/schema/*.toml`, `modapi/{ui,together,testing,behaviour}/*` | `game/modapi/` (unchanged but `native`) |
