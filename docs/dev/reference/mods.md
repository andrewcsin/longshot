# Mods

Longshot loads mods in the layout emulators use, so mods made for them work as they are: RomFS files, ExeFS patches and
Atmosphere cheats. The player page is [using mods](../../user/using-mods.md). This page is the loader's contract: what
counts as a mod, which file wins, and what the loader does not do.
Script mods (a folder with `mod.json`, or a `.lsmod` package) are loaded beside them by `host/modapi/`
([below](#discovery-and-order)). Their authors' side is [assets/modding/docs](../../../assets/modding/docs/README.md): the manifest in
[modding/manifest.md](../../../assets/modding/docs/manifest.md) (`mod.json`, versions, dependencies), the packages in
[modding/packages.md](../../../assets/modding/docs/packages.md) (`.lsmod` and `.zip` archives, and why one is refused).

| Code | What it does |
|---|---|
| [`host/mods.c`](../../../host/mods.c) | Finds mods (`find_mods`), reads their order and switches from `mods.json` (`read_state`), indexes their files once at start (`index_romfs`), merges the size tables (`fit_sizes`), and gives the Mods tab its list (`hos_mod_info`, `hos_mod_edit`) |
| [`host/mods_list.c`](../../../host/mods_list.c) | Reads and writes `mods.json` (its shape: [`host/mods_list.h`](../../../host/mods_list.h)) |
| [`host/mods_trust.c`](../../../host/mods_trust.c) | `mods-trust.json`: the code the player accepted and the unsafe tier's grants, which the confined game reads and the broker keeps ([below](#the-trust-file)) |
| [`host/romfs_layers.c`](../../../host/romfs_layers.c) | The RomFS as layers: the game's own is layer 0, each enabled mod a layer above it; answers lookups (`hos_romfs_resolve`) |
| [`host/nn_fs.c`](../../../host/nn_fs.c) | Asks `hos_romfs_resolve` for every RomFS open, and lists mod-only entries in a folder (`hos_romfs_dir_extras`) |
| [`host/prompts.c`](../../../host/prompts.c) | Merges the button prompts' entries into the last mod's own size table when no merged table is served |
| [`host/cheats.c`](../../../host/cheats.c) | Runs the mods' Atmosphere cheats |
| [`nx2/exefs_patches.py`](../../../nx2/exefs_patches.py) | Reads the mods' ExeFS patches at build time; [`nx2/image.py`](../../../nx2/image.py) writes them into `main` before it is relocated and lifted |
| `gpu/vk/vk_menu.cpp` | The Insert menu's Mods tab (`mod_lines`, `mods_tick`, `draw_mods`): the list of mods, each mod's page and its Permissions ([below](#the-mods-tab)), shown when there are mods (the built-in system mods count) |

## What a mod is

A folder holding a `romfs`, `exefs` or `cheats` folder. Files under `romfs` replace or add to the game's RomFS; the
game still has to understand them. A `patches` folder beside `romfs` holds typed patches
([below](#archives-several-mods-have)). There is no manifest, format check or file-type allowlist, and no host code runs
from a mod.

- **ExeFS patches** (`exefs/*.ips`, IPS32, `exefs/*.pchtxt`) are applied when the game is built, since its code is
  compiled ahead of time: `nx2/make_game.py` reads the patches of the mods that are on, the lift writes them into
  `main` before it relocates and translates it, and `exefs_patches.txt` in the game folder lists what was applied. A
  file is for the game when its build id (an IPS file's name, a pchtxt's `@nsobid`) is `main`'s. A new or changed
  patch file, or a mod switched on or off, applies at the next build; the Mods tab and the log say which files wait.
  The patches' hash is in the lift key (`OOT_EXEFS_PATCHES_SHA1`). A write outside `main`'s image or into the dynamic
  linker's tables makes the whole file unsupported; bytes into a relocated word are left out and counted in the file's
  line. Where two files write the same byte, the later one in the list wins.
- **Code modules** (`exefs/subsdk0` to `subsdk9`, a mod's own compiled code) are built in the same way, at the next
  build, and only once their mod's warning is accepted (a module of a mod not accepted yet is not even read):
  `nx2/exefs_modules.py` takes them by the same list, `nx2/image.py` loads them after the game's own modules (so no
  address of the game moves), and they are translated with the game and started before it. This works for a module
  that only adds code and reaches the game through a patch file's stubs, the game's functions and the system calls
  Longshot has. A module that installs its hooks by writing into the game's code while it runs (exlaunch and similar
  frameworks), one that needs a system call Longshot lacks, and a broken or oversized file are left out;
  `exefs_patches.txt` has a line for each patch file and each module, taken or left out with the reason. The Mods tab
  and the log report each module from it as they report a patch file: built in, left out with the build's reason,
  waiting for a build, or not built in while its mod is off or not accepted; a module built in stays in the game until
  the next build, also when its mod is switched off. A patch file or module built in for good and edited since that
  build is not "not built in": the version the build took stays in the game until the next build, which the tab says
  (and a restart then needs a build either way). It is not a native-module ABI: this loader does not load them.
  The game's own `main`, `rtld` or `sdk` replaced whole is never loaded, since Longshot compiles the game's own code
  ahead of time, and the tab says so by the file's name. Two mods may ship a module under the same file name. Such a
  module finds the game's `main` by `svcQueryMemory`'s regions, which answer module by module as the kernel does
  (`HOS_QUERY_MEMORY_OLD=1`, for A/B, answers for the whole image as one region, and the module does not find the
  game).
- **Cheats** (`cheats/<build id>.txt`, the first 8 bytes of the code's build id in hex, any case) are listed on the Mods
  tab under their mod and switched there. Data cheats run every presented frame in a VM after Atmosphere's (opcodes 0 to
  A and C0 to C3); `{Master}` cheats are always on. A cheat that writes the game's code is listed as not supported.

## Discovery and order

- **Root.** `mods` beside the game executable, or `HOS_MODS=<folder>`. Either names the folder that holds mods, not one
  mod's `romfs`. `HOS_MODS` is read from the environment only, not from `longshot_env.txt`.
- **No mods.** `HOS_NO_MODS=1` starts the game without mods (the launcher's Safe start): no mod files and no cheats are
  loaded and the list is not read or written; the log says so in one line. ExeFS patches a build took are compiled into
  the game and stay until it is built again.
- **Depth.** A mod sits one to four levels below the root, e.g. `mods/<name>/romfs` or
  `mods/contents/<title id>/<name>/romfs`. The search does not go below a folder it took as a mod.
- **Patch sets.** A folder inside one named `exefs_patches` (any case) that holds `.ips` or `.pchtxt` files, and no
  `romfs`, `exefs` or `cheats` folder (with one it is a mod of the usual layout above, its code in its `exefs`), is a
  mod too, with its patch files right in it: Atmosphere's `atmosphere/exefs_patches/<name>/`, as in
  `mods/<pack>/atmosphere/exefs_patches/<name>/<build id>.ips`, the layout of a pack made for a Switch SD card. It is
  named by its path like any mod, so a pack's `atmosphere/contents/<title id>` (its `romfs`) and each of its patch sets
  are separate rows. The build (`nx2/exefs_patches.py`) and `host/mods.c` find it the same way.
- **Off.** A folder whose name starts with `-` or `_` is skipped with everything below it (logged as off); one starting
  with `.` is skipped silently. Prefixes inside a mod's `romfs` mean nothing. The Mods tab switches a mod off too.
- **Order.** The order is `mods.json`'s: the Mods tab's, the last to supply a path wins. A mod the file does not name is
  on and goes after the named ones, by its path below the root, ignoring case. With no `mods.json` the order is the
  paths', so numbering mods (`01-...`, `02-...`) at one level still sets it.
- **The list.** `mods.json` is the file `HOS_MODS_LIST=<path>` names, when it is set (the launcher keeps one list per
  instance and names it at every start; nothing is carried into it and the game leaves no note for the build, and takes away a note an earlier start left, so
  that a build not given the list does not take the acceptance of another list's mods); else it
  sits beside `longshot_options.ini` (the user folder, else the game folder):
  `{ "mods": [ { "id": "local/<path under mods>", "enabled": true }, ... ], "cheats": { "<key>": true } }`. The game
  writes only what the tab changed, onto the file as it is then; keys it doesn't know and entries of mods that aren't
  there are kept. A file that isn't a list leaves every mod on for that start and is kept as `mods.json.bad` once the
  player changes something; files of 1 MB or more are refused. A game folder's `longshot_mods.txt` is read once and
  renamed `longshot_mods.txt.imported`. The build reads the same list by the same rules: `make_game.py --mods <path to
  mods.json>` (the file the launcher names to the game with `HOS_MODS_LIST`) ahead of every other rule (a game folder
  built by tools that take it has a `mods_switches=` line in its `longshot_version.txt`, the mods' switches that
  folder's game reads, comma-separated: `HOS_MODS_LIST,HOS_NO_MODS`, `MODS_SWITCHES` in `nx2/make_game.py`; a launcher
  sets them only for a game that has them, and a folder without the line was built by tools from before them), then
  `make_game.py --user <folder>`, `HOS_OPTIONS_FILE`, or the note the game leaves in `modcache/mods_json.txt`. **A
  builder for a launcher instance must pass `--mods` with that instance's list:** the game started with
  `HOS_MODS_LIST` leaves no note, so a build without `--mods` reads the game folder's list (or none) and takes no mod
  the instance's list accepted.
- **An entry's `id`** is a manifest mod's own id (`owner/name`: the launcher installs one into `mods/<owner>/<name>/`,
  and a folder in an owner's folder that is not at its id's path is refused, [Ids](../../../assets/modding/docs/manifest.md#ids)), else
  `local/` and the mod's path under the mods folder, with `/` between folders (`local/contents/demo-title/00-nested`).
  A refused manifest folder is named the second way, and nothing of it is served.
- **`accepted`** (in the mod's entry of the trust file, `mods-trust.json`, [below](#the-trust-file), never `mods.json`):
  the code the player accepted, for a mod that changes the game's code (its
  `exefs` folder has patch files, `.ips` or `.pchtxt`, or code modules, `subsdk*`; any case; a patch set,
  `atmosphere/exefs_patches/<name>/`, has its patch files in the folder itself, and those are its code). A mod with
  code is off and asks first (the Mods tab's warning) unless this is the hash of its code as it is now; the game keeps it
  there when the player accepts (a confined game through the broker), and the build takes a mod's code only when it matches (else the mod's files are `unaccepted` in
  `exefs_patches.txt`). The hash, `"sha256:"` and 64 lower-case hex digits: SHA-256 over the mod's code files in the
  order of their names' bytes, each as its name's UTF-8 bytes, a 0 byte, its size as 8 bytes little-endian, and its
  bytes (`host/mods.c` `code_hash`, `nx2/exefs_patches.py` `code_hash`; a manifest mod's `native/` and `sites.toml`
  the same way, `manifest_code_hash` and `nx2/mod_sites.py`). It was FNV-1a 64 (`"fnv1a64:"`), which an author could
  make an update collide with: an `accepted` of that kind matches no hash now, so its mod asks once more. A code file over 64 MB is not read, and its mod is never accepted (the warning
  says a file cannot be read); then no file of its code is read again, by the game or the build. The build does not
  read the code files of a mod it does not take either (`unaccepted`, listed without their hash), and reads an
  accepted mod's once, the bytes its hash is made of being the bytes it builds in (`code_bytes`). Nor is a mod whose folder's name, or a code file's name, is not UTF-8 text or holds a
  tab, a carriage return or a line feed (possible on Linux): the trust file could not keep its acceptance, or
  `exefs_patches.txt` its lines (the warning says so; `listable` on both sides). An entry with `accepted` twice: the
  first counts, in the game and in the build; one that is not a string (`null` too) matches no hash and is no
  migration. An `accepted` in `mods.json`, where builds before kept it, is no acceptance (the confined game writes that
  file): such a mod asks once more. A launcher that shows the same warning writes the same field in the trust file; a
  launcher that does not leaves it alone, and the game asks. **Migration:** a mod with no `accepted` in the trust file whose
  every patch file, as it is now, the game folder's last build applied (`exefs_patches.txt`: its first line for the
  file has the kind `code`, `data` or `empty` exactly, as a build before wrote them, and the same FNV-1a 32 of its
  bytes; a line starting with `#` is a comment), and which has no code module, is taken as accepted once: the game writes
  the hash at that start and logs it; the build takes it the same way until then. Only from a list a build from before
  this rule wrote: the builds that ask start `exefs_patches.txt` with `# exefs_patches.txt 2:` (`LIST_HEADER`), and
  neither side migrates from such a list. Nor from an older list with a line of more than its five fields (a name with
  a tab, which could forge another mod's line). A mod that is on but was never built, or whose files changed since, asks.
- **Script mods beside code mods.** A folder with `mod.json`, or a `.lsmod` package, is a script mod (the loader of
  `host/modapi/`, [modding/manifest.md](../../../assets/modding/docs/manifest.md)): one row of the Mods tab under its manifest's id, off
  until its entry turns it on. Its entry's `granted` lists the permissions the player gave it (the permission prompt
  writes it), but the unsafe tier's (`native`, `memory.read`, `memory.write`, `hooks.unsafe`, `exefs`), which the trust file's
  entry keeps ([below](#the-trust-file)), as it keeps a code mod's `accepted`; the game and the launcher keep every key
  they do not write. The two never meet in one mod: a script mod brings no code by the emulator path (its
  `exefs` patches and `cheats` are not applied, in the game, `find_mods`, or the build, `nx2/exefs_patches.py`
  `find_mods`), so it never asks for `accepted`, and an emulator mod has no manifest, so it is never asked for permissions.
  The Mods tab turns a code mod on only with its warning accepted (`hos_mod_edit` op 4) and a script mod only with its
  permissions granted (the prompt first); `HOS_NO_MODS` starts neither.
- **A script mod's TypeScript is compiled by the game** (spec 7.2; the author's side:
  [How TypeScript runs](../../../assets/modding/docs/scripting.md#how-typescript-runs)). A module of the mod's that is a `.ts`, `.tsx`
  or `.mts` file (its entry, an import, a worker's or the content module) is compiled to JavaScript as the runtime
  loads it, by `longshot_ts`: [`host/ts`](../../../host/ts), a small Rust crate around oxc 0.157.0's parser,
  transformer and code generator (its crates vendored in [`third_party/oxc`](../../../third_party/oxc), offline),
  behind the C ABI of `host/ts/longshot_ts.h` (`lsts_transform`, `lsts_free`, `lsts_version`), linked statically into
  the game. Types stripped, enums and namespaces compiled, JSX for `longshot/ui/jsx-runtime`'s automatic runtime,
  target ES2023, a source map kept with the module for `host/modapi/sourcemap.c`. A module that does not compile is the
  mod's fault at its start, `src/main.ts:3:7: <message>`. A `.js` or `.mjs` file is not compiled. oxc lowers `using`
  with its runtime helper `usingCtx` (`import ... from "@oxc-project/runtime/helpers/usingCtx"`): the game serves that
  module from [`third_party/oxc-runtime`](../../../third_party/oxc-runtime) (embedded in `host/modapi/ts.c`), the fake
  game the same file of npm's `@oxc-project/runtime`; a module that needs another helper is refused by both
  (`HELPERS` in `host/ts/src/lib.rs`, `OXC_HELPERS` in mod-tools' `lib/compile.js`).
  - **The cache.** `modcache/js/<key>`, the key the SHA-256 of the compiler's version line (`lsts_version`, which names
    oxc's version and the options), the module's path in the mod and its source: `LSTS2 <key> <code bytes> <map bytes> <sha256 of code and map>`, then
    the code and the map; a record that names another key or whose bytes do not hash to its line is compiled again. A
    start with the same sources compiles nothing; a hot reload compiles the changed file again. A player's build
    fills it beforehand for the player's mods installed then (`nx2/mod_ts.py`, through the small `host/ts/lsts_tool.c`
    linked with the same library), so a first start compiles nothing either. **A system mod never uses it**: trusted by
    the hash of its shipped files, `src/` among them, it is compiled from those files at each start (about 1 ms for
    mod-inspector), so nothing in `modcache/js/`, which anything writing the game folder can change, runs with its
    trust. So that the frame that starts one (Discord's, at every start) compiles nothing on the game's thread, the
    loader compiles the modules of the system mods that start ahead, on a thread of its own from `modrt_start`
    (`modrt_system_prepare`: only from files that hash to the build's table, into memory, never the disk); the start finds
    each by the cache's key (the compiler, the path, the source's bytes) and verifies the files again as before. Nothing
    waits for that thread: a module not ready, or changed since, is compiled at the start as it was. A player's mod's record changed by hand into other code that passes the checks runs as that mod, with its
    own grants, as an edit of its source would.
  - **How players' builds get the library.** `python -I scripts/longshot_ts.py build [--target windows|linux]` builds
    `host/ts/lib/<target>/liblongshot_ts.a` with the Rust `scripts/renhdrum.py` pins (each part's SHA-256 checked) and
    the vendored crates alone (`--locked --offline`): Windows as `x86_64-pc-windows-gnullvm`, the archive llvm-mingw's
    lld links into `longshot.exe`, Linux as `x86_64-unknown-linux-gnu`. CI builds both (`build-windows.yml`,
    `build-linux.yml`); the Builder's package carries the Windows one (`tools/host/ts/lib/windows/`) and the AppImage
    the Linux one, so `nx2/build.py` links it into the game on the player's PC and nobody but CI needs Rust. A build
    without it is a game whose TypeScript mods do not start, saying why; JavaScript mods run as before.
  - **Its checks.** `scripts/check_third_party.py` checks `third_party/oxc` like every part (its tree hash; with
    `--upstream oxc`, each vendored crate against its crates.io archive and `host/ts/Cargo.lock`'s checksum, and every
    crate's licence in its `PROVENANCE.md`); `python -I scripts/longshot_ts.py vendor-check` that the vendored crates are
    exactly the lock file's. `tests/test_modapi_ts.py` compiles every example's sources with the library and with
    `oxc-transform` (the npm build of the same oxc release, the fake game's compiler) and wants the same bytes. A newer
    oxc: change the versions in `host/ts/Cargo.toml` and mod-tools' `package.json` together, `cargo update`, vendor
    again (`cargo vendor --versioned-dirs`), change `VERSION` in `host/ts/src/lib.rs`, and refresh the provenance.
- **`exefs_patches.txt`'s names:** a line a file, its fields between tabs. The build leaves out the line of a file
  whose mod's name or own name is not UTF-8 text or holds a tab, a carriage return or a line feed (a comment line
  counts them and the build's log names them), so no name makes a line or a field that the game reads as another
  mod's; a note's tabs and line breaks are written as spaces.
- **Lookup.** Paths are matched with `/` and lower case. Two files in one mod that differ only by case: which wins is
  not defined.
- **Links.** Inside a mod, links to folders (including a linked `romfs`) are not followed; links to files are. Finding
  the mods does not check for links: a mod folder, or a folder above it, that is a link is followed.
- **Limits.** At most 32 folder levels inside a `romfs`; paths are bounded by `MAX_PATH`.
- **Once.** Mods are indexed at start. A change, on the tab or on disk, applies at the next start, but for the switch
  of a live script mod (below), and what [hot reload](#hot-reload) applies while the game runs (next).
- **Hot reload rebuilds the layers while the game runs** (every player's; spec 7.6; the author's side:
  [hot reload](../../../assets/modding/docs/dev.md#files-content-and-patches)). `index_layers` marks each folder mod the start serves
  files of (`hot_watch`: a `romfs`, a `patches` folder, a content module's outputs), `host/modapi/watch.c`
  (`modrt_watch_content`) places the change notices of those folders, and one changed and quiet is handed to
  `hos_mods_hot`'s rebuild (`hot_layers`) at the acquire phase (order 30), on the main thread. It refuses while `layers_as_started` is false (a mod moved, or a
  layer's switch changed, since the start); else it walks every layer again into a new table (`romfs_build_begin`,
  `index_layers(1)`: counts reset, `romfs_merge_reset`, the content stage run again by `modrt_content_again`), compares
  it with the live one path by path (`romfs_build_changes`: a made file by its name, which is its content's, a mod's own
  copy also by its size and last write), and checks each changed path against the size table the game was served at
  the start (`hot_fits`: `size_entry`, fit_sizes's per-file step, into a copy of that table; the game reads the table
  once, so it is not served again). One that needs more keeps the live entry (`romfs_build_keep`); then the table is
  published (`romfs_build_publish`). Readers never lock: with the watching on (`romfs_counted`, before the first open) each
  `hos_romfs_resolve`, `hos_romfs_file` and `hos_romfs_dir_extras` counts itself in and out of the live table (the
  texture packs' upscale thread too, one `hos_romfs_resolve` a file, started after `romfs_counted`), and a
  replaced table is freed once that count is seen at 0 (`romfs_reclaim`), the argument of the hook tables'
  `hos_table_publish` ([hooks](hooks.md)). An archive several mods have that is made again goes to
  `modcache/archives/<path hash>-<key>-<name>` (`merge_one` under `hot_rebuild`), never over the start's file the game
  may have open; the other made files are in `modcache/files/` by content already. The Mods tab's counts are rebuilt
  under `edit_lock`, which `hos_mod_info` takes too. With `HOS_MODS_WATCH=0` no folder is watched, `romfs_build_begin`
  refuses and a reader counts nothing. `tests/test_mods_hot.py` checks it.
- **Script mods switched while the game runs** (MkwVkHost version 45; spec 7.6). A manifest mod is **live** when it is a
  script mod and nothing else: `"runtime": "js"` and an entry, no `romfs` or `patches` folder (`modrt_files`, from
  `resolve_manifests`), no `gfx.textures` permission, and no mod that is not live needs it (a required dependency,
  through others too: `decide_live`, once at `modrt_resolve`). Its switch on the tab takes effect at once:
  `hos_mod_edit` keeps it in `mods.json` as for every mod, then `modrt_switch` tells the loader, which applies it at the
  next acquire phase (`switch_frame`, in `on_update` after `modrt_dev_frame`): the resolver runs again over the mods as
  they run (every row that is not live as the start made it), a running mod that is off now, or needs one that is, gets
  `lifecycle.stopping` (order 18; dependents first, the reverse of the load order) and is stopped and reaped that
  frame as a fault stop reaps one; a mod turned on that the resolver loads beside every running mod is prepared as at
  the start (grants, the prompt, the unpack) and starts at the next frame, and one it does not load stays on in
  `mods.json`, says why, and starts once that changes. A waiting mod turned off has its prompts withdrawn
  (`modrt_perms_withdraw`). `state_key` leaves a live mod's switch out, so the restart line and question never name it
  (`menu_restart.h` `Mod::live`). The tab asks before it turns off a mod running mods need (`mod_dependents`), offers
  Restart now under the mods while a switch that is not live waits for a restart, and Start again for a mod stopped by
  its faults (`mod_restart`, `modrt_restart`). The author's side: [lifecycle](../../../assets/modding/docs/lifecycle.md).

The mods' files are layers of the RomFS (`host/romfs_layers.c`, the Modding API spec's file layers): the game's own
RomFS is layer 0 and is never indexed, each enabled mod is a layer above it in the list's order, and the last layer's
copy of a path is served. [Files in a mod](../../../assets/modding/docs/files.md) is the mod author's guide to the layers. A path no
mod supplies falls back to the game's file; a folder cannot replace a file. `HOS_FS_OVERLAY` (a test switch)
is looked at after mods and wins over them. Last, a texture an incomplete dump damages (zeros where its zstd frame
starts) is read as the stand-in the builder would have put there (`host/oot_damaged_files.c`), whether a mod, the
overlay or the game's romfs supplied it.

## The trust file

`mods-trust.json` keeps what lets a mod's code run as the player: the code the player accepted (`accepted`) and the
unsafe tier's grants (`granted`: `native`, `memory.read`, `memory.write`, `hooks.unsafe`, `exefs`). The sandbox lets a confined
game write `mods.json` in place, and a game taken over could otherwise accept its own code, or grant itself `native`,
for a later start that is not confined. So these live in a file the confined game can read and never write
([sandbox.md](sandbox.md)), and a key of theirs in `mods.json` counts for nothing. The code is
[`host/mods_trust.c`](../../../host/mods_trust.c) (its shape: [`host/mods_trust.h`](../../../host/mods_trust.h)).

```json
{ "mods": [ { "id": "local/ultrawide", "accepted": "sha256:<64 hex>" },
            { "id": "mooki/native-tools", "accepted": "sha256:<64 hex>", "granted": ["native"] } ] }
```

- **Where.** Beside the list, named after it: `mods.json`'s is `mods-trust.json`, `HOS_MODS_LIST`'s `x.json`
  `x-trust.json`; for a list in the game folder's `user/` folder, which the sandbox lets the game write, the game
  folder's own `mods-trust.json`. The build finds it the same way (`nx2/exefs_patches.py` `trust_file`). A list the
  launcher names must be in a folder the game does not write.
- **Its shape** is `mods.json`'s, read by the same rules (`mods_list_parse`), without the switches: an entry's `enabled`
  and the file's `cheats` mean nothing here and are not written. `accepted` is a SHA-256 hash as above; `granted` an
  array of the unsafe tier's names, each once. An id twice: its first entry counts. Keys it does not know are kept.
- **Who writes it.** An unconfined game (no script mod on) writes it itself, in place, and the launcher writes
  `accepted` after its own code warning, outside the game. A confined game asks the broker (`BROKER_TRUST`,
  `host/broker_frame.h`: the id, the key and the value), which keeps only a narrowing of the file: a `granted` whose
  names the file grants the mod already (an unsafe grant taken back), or the `accepted` it holds already. Code
  accepted and an unsafe grant added are refused, since the confined game may have been taken over and would then
  accept its own native code for the next *Rebuild for mods*: that yes lasts the run, and the Mods tab asks again at
  the next start. At most 256 a run; the broker's standard error says each.
- **What it does not stop.** Nothing a confined game sends widens the file. A player who keeps a script mod on accepts
  a code mod's code in the launcher, or in a start with that script mod off; a script mod's unsafe grant is kept only
  by a start that is not confined.
- **Read** by `host/mods.c` at the start (`read_trust`; a file that is not a list accepts nothing and grants nothing of
  the unsafe tier) and by the build (`read_trust`), which takes a mod's code only as this file accepts it. A grant of the
  unsafe tier reaches the loader from here alone (`mods_trust_granted`); the others from `mods.json`.

### The Dev profile and test runs

`longshot mod run` starts the game with `HOS_MODS_LIST=<game>/dev/mods.json`, so its trust file is
`<game>/dev/mods-trust.json`, and with `--user <game>/dev/user`: a list, a trust file and saves of the dev runs' own.
The tools make the list (empty) and the user folder (a copy of the player's newest save); they never write the trust
file: the player accepts and grants in the game, as always. A test run (`--mod-tests`) has a list of its own
(`modcache/mod-tests/mods.json`) but reads the trust file of the list it was started with (`HOS_MOD_TESTS_PLAYER_LIST`,
which `host/modapi/testing.c` sets from `HOS_MODS_LIST`; else beside the settings), never writing it: a tested mod is
granted its manifest's permissions, but of the unsafe tier only what that file grants it.

## A game with no mods

[Gate 5](parity-gates.md#gate-5-nothing-started) runs with `HOS_SYSTEM_MODS_OFF=*` and starts nothing of the mod
system but hot reload's watch, which every game starts and the gate allows, once and idle. A player with no mods of their
own, and the Discord status not switched off, pays for that watch and for the one `"always"` system mod,
`system/discord` ([what it costs](../../../assets/modding/docs/system-mods.md#what-it-costs)), and for nothing else:

- **At the start**: `modrt_system_scan` (`host/modapi/system.c`) reads the build's table of system mods, only the
  `"always"` ones' folders (a `"with-mods"` one is not looked at), `system_mods/discord`'s `mod.json`, and hashes its
  files against the build's; the script runtime starts with that one mod (`script runtime: started system/discord`): one
  QuickJS runtime, its `src/*.ts` compiled by the game's TypeScript compiler at every start (a system mod never uses
  `modcache/js/`), its heap about 625 KB idle. The compile runs ahead of the first frame on a thread of its own,
  `lsmod-prep` (`host/modapi/loader.c` `prepare_system_code`, a 4 MiB stack reserved, as the workers': oxc's passes
  recurse with the source's nesting), which ends once it is done; a module not ready by the mod's start is compiled
  there, on the game's thread.
- **Each frame**: the acquire phase runs the runtime's frame step for that mod: about 0.4 µs in the game-free harness
  against 2 ns with no mod (`tests/test_modrt.py` `check_discord_idle`), and 0 ns of its script with nothing due. No
  game service is read while no Discord client answers.
- **Every 15 s**, while no Discord client answers: a sweep of Discord's endpoints (up to 30 on Linux, 10 on Windows), an
  attempt after another, made by the in-process network engine (`host/broker_net.c`): its own thread (`engine_thread`),
  started at the first sweep, at the mod's start, for the rest of the run; and for each attempt a thread of its own
  (`ipc_main`, detached), which ends with the attempt, one at a time: up to 30 threads made and gone a sweep on Linux,
  10 on Windows. Each of the engine's threads has a 512 KiB stack and no name (`thread_spawn`). Its local connections
  need no libcurl. The mod's `player.state()` also starts, once, the game's heart-containers loader
  (`host/oot_heart_containers.c` `hos_oot_heart_containers_want`), a thread with no name that reads and ends.
- **With Discord running**: a look at the game every 2 s and at each map loaded, and a send at most every 15 s.
- **Hot reload's watch**, in every game, Discord or not (`hot_begin_empty`), so that a mod the launcher adds while the
  game runs is found: one thread, `lsmod-watch`, with a 256 KiB stack, asleep in the kernel (`poll()` with no timeout on
  an inotify descriptor and an eventfd, `host/mod_watch.c`; `WaitForMultipleObjects` with `INFINITE` on Windows) and
  woken only by a change in the mods folder or a file written in `mods.json`'s folder; two watches, about 68 KB, 6 µs of
  CPU in 10 s, and one load a frame at the acquire phase (`files_frame`) ([what it costs](#what-it-costs)).
- **The Mods tab's step**, in every game (`host/mods.c` `menu_phase`, order 120 of the acquire phase, added at every
  start): each frame one load for the tab's edits; and, since the renderer takes the tab's snapshot from its first frame
  (`gpu/vk/mods_view.cpp` `mods_view_frame`, every frame), `hos_mods_changed()` (`state_key` and `hot_restarts` over
  every row: with no mod of the player's, the system mods' rows), `modrt_prompt_serial()` (a spin lock) and a clock
  read, every frame, the tab open or not; a snapshot is built only when one of those changed, or every quarter second
  while the tab reads its rows. Where the
  system gives no notices it walks every 2 s instead, and says so in the log; gate 5 fails such a watch.
  `HOS_MODS_WATCH=0` starts none.
- **Not paid**: no broker and no sandbox (a system mod's script does not make the game confined, `host/sandbox_*.c`
  `script_mod_on`; nor can a player's script mod then start live in it: [hot reload](#hot-reload)) and no `modcache`
  folder.

Switched off in the Mods tab (`mods.json`), it does not run: the scan reads its switch and starts no runtime.
`HOS_SYSTEM_MODS_OFF=discord` (or `*`) does not even look at it. Safe start (`HOS_NO_MODS=1`) runs it as a game with no
mods does.

## Hot reload

On for every player (spec 7.6; `HOS_MODS_WATCH=0` turns it off for an A/B, `=poll` walks instead of asking the system;
[switches](switches.md#mods)). The mod inspector's Reload (`modrt_dev_request`) asks for a folder mod's reload, and Shift+F8
(`dev.c` `reload_key`, at the acquire phase; `input.c` holds an action on F8 back while Shift is down) for every one's
(`modrt_watch_all`), with the watching off too. Dev mode (`--mod-dev`, which `longshot mod run` passes, or a test run: `host/modapi/dev.c`) makes only
`dev.enabled()` true.

- **Started** at the end of `hos_mods_init` (`hot_begin`). A game that started with no mod (`hot_begin_empty`) starts only
  the watch: the thread asleep in the system's call on the mods folder (or, with none yet, on its parent for it to be
  made: `wait_root`) and on `mods.json`'s folder, and one load a frame at the acquire phase; no runtime, no table, no
  reader's count, nothing written (gate 5). Its first rescan (`hot_first_mods`) makes what a start would have for the
  rescan to list the first mods: the arrays, the loader's cache folder and hooks, the size table's name, the readers'
  count (`romfs_counted_late`: safe because the start's table is empty, so a reader that came in uncounted holds
  nothing a rebuild frees; `enter` hands each reader what it counted, `leave` takes the same off). The arrays the Mods tab's thread reads stop moving there (`mods[]`
  keeps `MODS_LATER` 64 places for mods found later, the loader's `found[]` and `rows[]` the same: `modrt_reserve`); each
  mod's fingerprint is taken (`fingerprint_of`: which of `romfs`, `exefs`, `cheats`, `patches`, `native` it has, its
  `mod.json`'s bytes, its code (`exefs/`, `native/`, `sites.toml`), its cheats, a package's size and time).
- **The watch** (`host/mod_watch.c`, game-free): inotify on Linux (one watch a folder of the mods folder's tree, added for
  each folder made or moved in, taken off one moved away; past 8192 folders the tree is walked instead) and
  ReadDirectoryChangesW on Windows (one handle, the tree), on the mods folder and on `mods.json`'s folder (its other files'
  notices dropped). Names starting with `.` and `node_modules` folders are neither watched nor told: the launcher stages a
  mod in `mods/.adding-<n>/` and moves it into place, one notice. Lost notices (`IN_Q_OVERFLOW`, a Windows buffer that
  overflowed, more folders than the limit) are a look at everything once. Where no notices can be had (no inotify, a
  folder the sandbox does not let it watch, `=poll`) the thread walks every 2 s: each watched folder's hash, the mods
  folder's shape (`hot_shape`: its mods' fingerprints and every other file's name, size and time) and the list's size
  and time; a script folder's change is due once two walks agree.
- **The thread** `lsmod-watch` (`host/modapi/watch.c`) waits in the system's call with no timeout while nothing is pending:
  no wake-ups, no walks. A notice is placed by its path: in a running script mod's folder (`modrt_watch_script`, from its
  start), its reload once the folder has been quiet 0.3 s and a walk of its files (not `src/`, `test/`, `node_modules` or
  `.` names at its top) finds them changed; in a served mod's `romfs/` or `patches/` (any file of a content module's
  folder), the layers' rebuild; anything else (a folder made, moved or removed, a package, a mod's `mod.json`, `exefs/`,
  `native/`, `sites.toml`, `cheats/`), the rescan; the list file, the list read again.
- **Applied on the main thread** at the acquire phase: `files_frame` (order 30) hands the list, the rescan and the rebuilt
  folders to `hot_watch_changed` under `edit_lock`; a script's reload is `modrt_watch_reloads`, from `modrt_dev_frame`
  after the frame's events (order 17, as before). While `modrt_hot_hold` is held (the co-op room's, spec 7.6 "not hot";
  nothing calls it until co-op is built) nothing is applied, and what came waits.
- **The rescan** (`hot_rescan`): a mod whose path is gone is `hot_gone` (`modrt_gone`: its script stopped, "its files were
  removed from the mods folder"; its layer left out of the rebuild; listed until the next start). Put back where it was
  (the launcher reinstalling it), it is `hot_returning`: `find_mods` finds it again as a mod not there before, and when it
  is the same mod (the same id, or an emulator mod) it takes its own row back (`modrt_returned`: the copy found before is
  retired, its manifest, grants and package read again) and is applied as one found now (`hot_found`); a fingerprint that
  differs from the start's gives `hot_restart` ("its mod.json changed", "its ExeFS code changed", "its native code or sites
  changed", "its cheats changed", "its folders changed"), shown on its row and counted by `hos_mods_changed` (the menu's
  restart question), and gone again when undone; a package that changed is unpacked again and reloaded when it is live and
  its `mod.json` is the same (`modrt_package_changed`), else a restart. `find_mods` walks again (`rescanning`: known
  paths and `.` names skipped, its log lines quiet) and appends what is new, switched as `mods.json` says: a live script
  mod is started (`modrt_added` 2: the switch's path, the prompt for what it lacks), a mod of files alone (an emulator mod's
  `romfs`; a manifest mod with no script, content module or texture pack: `modrt_added` 1) gets a layer at the end of the
  list (`start_index`, `start_enabled`) and the layers are rebuilt, anything else (code, cheats, a content module, a
  texture pack, native code, sites) is `hot_later_added`: "Found while the game runs: it loads at the next start".
- **A player's script mod starts only in a confined game** (`live_start_ok`, `host/modapi/loader.c`), at the start as
  while the game runs: the host's hook (`modrt_confined_hook`, `host/hos_main.c`) says the process is confined, or
  `HOS_SANDBOX=0` (`off`, `false`, `no`) turned the sandbox off on purpose. It fails closed: at the start, a script the
  sandbox did not confine the game for is not started, and its row says "Not started: the game is not confined ...", as
  the log does (a system mod's script, Longshot's own, is not asked about). The sandbox confines the game at its start only
  while a script mod of the player's is on (`host/sandbox.h`), so a script mod turned on (the Mods tab, `mods.json`,
  `longshot/mods`) or added while a game started without one runs has its row say "Not started: restart the game to start
  it (it runs confined)" (`confine_wait`, counted by `hos_mods_changed` through `modrt_needs_restart`), until it is
  switched off. Files alone are not scripts: they load. A mod
  applied, or off, carries `start_key` on with it, so the menu asks no restart for it.
- **`mods.json`** (`hot_list`): read again unless its bytes are those this run last read or wrote (`list_hash`: the game's
  own write is a notice too); each switch it changed is applied as the tab's (`hot_list_apply`: `modrt_switch` for a live
  mod, else at the next start; a code mod's warning still the tab's to accept), then `sync_tab`. Its order is the start's
  until the next start.
- **Not hot**: ExeFS patches and code modules, native code and sites (a build), cheats, a mod's `mod.json` (permissions,
  settings, entry), texture packs, a content module of a mod found later, and a file that needs a larger size-table entry
  than the game read. `tests/test_mods_watch.py` (the watch on a temp folder), `tests/test_modrt.py` `check_watch` (the
  thread, the debounce, the reloads, the hold, a mod added and removed, through the loader) and `tests/test_mods_hot.py`
  (the rescan and the list, through `host/mods.c`) check it.

### What it costs

Measured on this Linux PC (2026-11-20, `python -I -B tests/test_mods_watch.py --measure` through the queue, `timing-cpu`;
Windows and the sandboxes unmeasured, for a game run):

| What | Number |
|---|---|
| The thread idle, 1000 folders watched, nothing changing, 10 s | 0 notices, 1 return (the test's own timeout; the game's wait has none), 9 µs of CPU |
| Memory of the watch's tables | 100 folders: 70 KB (its 64 KiB read buffer); 1000: 95 KB; 5000: 258 KB (about 50 bytes a folder past the buffer), plus the kernel's ~1 KiB an inotify watch |
| Watching the tree at the start (`inotify_add_watch` a folder) | 100 folders 0.7 ms, 1000 folders 7.8 ms, 5000 folders 33 ms, on the watching thread |
| A game started with no mod, nothing changing, 10 s | an empty mods folder: 1 watch (and the list's folder's), 68 KB (the read buffer), 0 notices, 1 return, 6 µs of CPU; no mods folder yet: its parent's watch, 67 KB, 0 notices, 1 return, 8 µs. Besides: the thread's 256 KiB stack and one load a frame at the acquire phase |
| The RomFS readers' count, an open (`hos_romfs_resolve`, 20000 paths) | one thread: 99.7 ns without, 103.8 ns with (+4 ns; a second run +0.4 ns); four threads opening back to back: 105.8 ns, 178.6 ns (+73 ns; a second run +54 ns: the counter's cache line shared) |

A load opens hundreds to a few thousand files, so the count is well under a millisecond a load even at the contended
figure; how many a load opens is for a game run to count. With no mod at the start only the watch runs and nothing counts until
a first mod comes; with `HOS_MODS_WATCH=0` nothing is watched and nothing counts.

## Mods that change the game's code: the warning

A mod's `exefs` patches and code modules are built into the game's code, where nothing checks or limits them: they run
with everything the game can do, so they can crash it, damage a save, or do worse if the mod came from somewhere
untrustworthy. Such a mod is off when found, and the Mods tab shows the player a warning before it is turned on: what
the mod has (its patch files and code modules), that Longshot cannot check what the code does, that it can crash the
game or damage a save, to turn it on only if they trust where it came from, and that it goes in at the next build.
Accepting keeps the hash of the mod's code (`accepted`, above); a new version of the mod, or any change to a code file,
asks again. So for an author: every release of a code mod is asked about once by each player, and a file the mod
changes that is not code (its `romfs`, a readme in `exefs`) does not ask again.

A manifest mod's own hook sites (`sites.toml` beside its `mod.json`, with `hooks.unsafe`: the unsafe tier,
[assets/modding/docs/unsafe.md](../../../assets/modding/docs/unsafe.md)) are its code the same way: `host/mods.c` hashes the file as a code
file named `sites.toml` (`nx2/mod_sites.py` `code_hash` the same), the mod asks before it is turned on, and the build
takes its sites only as accepted, on or off. The build writes `mod_sites.txt` into the game folder (a line a site: mod,
hash, site, slot, thread, shape, at, can_return, rule, args, note; `*` for a mod left out whole), which the game reads
(`host/modapi/hooks.c`) to hold back whole a mod whose sites it was not built with ("waits for a build") or could not
place ("not available for your game version").

A native source mod's `native/` folder ([assets/modding/docs/native.md](../../../assets/modding/docs/native.md)) is its code with its
`sites.toml`: `host/mods.c` `manifest_code_hash` hashes every file of it (names with a leading `.` left out at every
depth) beside `sites.toml`, in the order of the names' bytes, as above, and `nx2/mod_sites.py` `code_hash` is the same,
which is what the build compares and `nx2/native_mods.py` builds. No hash, so never accepted: `"unnamed"` when a name
under `native/` is not UTF-8 text or holds a tab, carriage return or line feed (no file is read; that comes first),
`"unreadable"` when `native/` has no file, is more than 8 folders deep, holds more than 1024 files, or a file cannot be
read or is over 64 MB. A folder that cannot be listed counts as one with nothing in it.
`tests/test_native_code_hash.py` checks both against `tests/mod_vectors/native_code_hash.json`, which the launcher's
`Core/ModsCode.cs` `ManifestHash` passes too (its copy is `tests/fixtures/mod_vectors/native_code_hash.json`).

A code module of a mod that is not accepted is not read at all by the build (`unaccepted`). One that is
accepted is read by the build (`nx2/exefs_modules.py`) within bounds, so that a broken or hostile file is left out
with a note in `exefs_patches.txt` instead of making the build allocate gigabytes, run for ever or stop: the file at
most 64 MB, the memory its header asks for at most 64 MB, all the modules one build reads at most 128 MB together
(the later ones in the list are left out), and of what the loader takes from the module's own bytes (`image_refusal`):
MOD0's `.bss` end within the size the header gives, at most 512 dynamic entries, 24-byte symbols and at most 65,536
of them with names of under 16 KB, at most 262,144 relocations (`DT_RELA`, `DT_JMPREL` and `DT_RELR`'s unpacked),
4,096 start routines in `DT_INIT_ARRAY` and 262,144 entries in the unwind table, each table inside the module. A
module of a few hundred KB has some 30 dynamic entries and a few thousand symbols and relocations. Then `.text` at a
4-byte boundary and of whole instructions, `.text`, `.rodata` and `.data` in that order without overlapping, `DT_INIT`
in `.text`, and the relocations of the kinds the build applies, inside the module.

## Switching a code mod without a build

The build takes the patch files of every accepted mod with code, on or off, and translates each function they change
in every state of the mods that change it (`nx2/exefs_switch.py`); the game picks a version at its start
(`host/mod_switch.c`), before any of the game's code runs. So switching such a mod on the Mods tab takes a restart,
not a build. What follows is for a mod in `mods` when the game was built; one added, edited or accepted since waits
for a build, and is held back whole until then (Modding API spec 8.4, `host/mods.c` `hold_back`): while it is on and a
patch file or code module of it is not in the game as it is now, none of its RomFS files, size table or cheats is loaded
and its switch stays off, and the Mods tab says it waits for a build. Switched off, a mod whose code is built in for good
(below) has its files and cheats off at the restart, and the tab says its code stays until the next build.

- **The state the game is built in runs fastest.** Each switched function is written, in its chunk or the hot file
  (at -O2, in the profile's order), in the state its mods are in at the build that translated the game. The other
  states are in `a64_switch_1.c` to `a64_switch_3.c` (one version of a function a file, compiled with the chunks'
  flags and cut into pieces when a function is a giant), and the function's first line goes there when the switches
  are in another state. `a64_switch.c` has the tables: each switch's byte, and every byte a switch writes with the
  game's own first, then each mod's in the build's list order (the host writes those of the mods that are on).
- **Which mods share a translation.** The lift's key holds the bytes the accepted code mods write, the switches'
  numbers (given by what each mod writes, not by its place in the list) and, where two mods write one byte, their
  order. It does not hold which mods are on or the order of mods that do not meet, so another profile with the same
  code mods, a mod switched, or two mods moved that do not overlap keep the translation (Modding API spec 5.4). A
  build that keeps a translation keeps its state as the fast one: the state of the build that translated.
- **When a mod's state does take a build.** Where more than two switched mods change one function, the ones last in
  the switches' order are built in for good as they are at that build, and switching one of them waits for a build:
  the next build translates again exactly when such a mod is in the other state (`exefs_switch.rebuilt_for`). A mod
  that is no switch at all (below) is in the key by its bytes, so turning it on or off is a new translation too.
- **Not switched, built in or left out whole as at the build** (its files' note says why: "switched only by a
  build: ..."): a mod with a code module (`exefs/subsdk*`: the module starts with the game whatever a switch says,
  and is built in only while its mod is on); a mod that writes one of the game's import stubs (PLT); two mods whose
  hooks' ways back depend on each other; past 64 mods with code.
- **A mod with a patch that writes a place Longshot hooks** (the hook sites of widescreen, the field of view and the
  camera jitter: `exefs_patches.PORT_SITES`) is refused whole (Modding API spec 8.4): every ExeFS patch file and code
  module of it is left out, `unsupported+hooked` in
  `exefs_patches.txt`, each note naming the place, the hook and the file that writes it, and Longshot's hook stays
  (`exefs_patches.port_hooks`, before anything else looks at the mods' bytes; `nx2/exefs_modules.py` for the modules).
  The game holds such a mod back whole, as one waiting for a build: none of its RomFS files, size table or cheats is
  loaded, and the Mods tab says it is left out and why. A place one of `nx2/oot_patches.py`'s
  edits of the lifted C changes is not found this way. `LONGSHOT_PATCH_SWITCH=0` at the build makes no switches; `=on` only for the
  mods that are on, so no code of a mod that is off is in the game ([build switches](build.md#build-switches)).
- **Two switched mods that write the same bytes**, both on and in another order than at the build: the game keeps
  the build's order (the later one's bytes, and the code made for it) and both mods' lines on the Mods tab and the log
  say it waits for a build. In the build's order, or with one of them off, nothing is said. The same for a switched mod
  and a mod built in for good that write the same bytes differently, both on and swapped.
- `exefs_patches.txt` marks each switched file `code+switch<n>` (or `data`), `n` its switch's number, and lists a
  switched mod that is off too. A file of a mod built in for good that writes bytes switch `n` writes differently is
  marked `+over<n>` (it was lower in the list, its bytes win) or `+under<n>` (higher). Longshot's own edits of the lifted C (`nx2/oot_patches.py`) are made in every version;
  where one is found in a version and not in another (the mod changed the code it looks for), the build says which.

## Archives several mods have

One exception to "the last mod supplying a path wins": a path several enabled mods supply that is a SARC archive of
the game's in a `.zs` file (an actor pack, a layout archive, a text archive). `merge_archives` serves one archive made
of the mods' copies (`restbl_sarc_merge`), from `modcache/archives` beside the executable: each member from the mod
whose copy differs from the game's for it, the last such mod where several do (named in the log and counted on the
Mods tab), members a mod adds included, and a member of the game's left out only when the last mod leaves it out. A
member that is itself an archive is taken whole. When a copy, or the game's own, cannot be read as such an archive,
the last mod's whole file is served as before and the log names the copy. The archive is made again when a copy, the
order or the game's file changes; mod files are only read. Each is kept as `<hash of the path>-<file name>`, with a
`.txt` record of what it was made of beside it; deleting the folder only makes them again at the next start.
`tests/test_mods_archives.py` checks this on made-up archives. Files that are not archives (a `.byml` table, a `.bntx`
texture file) are not merged. The same fallback holds when the one archive would be larger than
the copies together or than 256 MiB. Every copy is compared with THIS game version's archive: a mod's copy made from
another version's archive counts each member that version differs in as that mod's change, as it does when the mod is
used alone. The merged archive is a few percent larger than the copies (padding: each member keeps the alignment its
own archive gave it) and is kept uncompressed.

A mod's folder named as an archive (`romfs/<archive>.zs/<member path>`) puts that member into the archive by its path,
and into every pack of the game's that carries a member of that path (`host/romfs_merge.c`, `restbl_sarc_put`); the
packs are made in `modcache/files/`, by content, and served in the game's packs' place.
[Files in a mod](../../../assets/modding/docs/files.md#pack-members-by-their-path) has the rules; `tests/test_mods_members.py` checks
them on made-up packs.

A mod's `patches/<path>.json` files are typed patches (`host/mod_patch.c`, `host/byml.c`): keys of one BYML file set,
added or removed, applied in the list's order onto the file the layers serve (or a member in every pack that carries
it), with two mods setting one key to different values named as a conflict.
[Files in a mod](../../../assets/modding/docs/files.md#typed-patches-changing-keys-not-whole-files) has the format;
`tests/test_mod_patch.py` checks it. Three more kinds take rows of a table by key (`"rows"`), placements of a map by hash
(`"placements"`) and texts of a text archive's message file by label (`"texts"`, `host/mod_text.c`), with conflicts named
the same way ([Rows, placements, texts and flags](../../../assets/modding/docs/files.md#rows-placements-texts-and-flags); `tests/test_mod_content.py`).
A text archive's patches build on the archive `host/texts.c` reworded for the PC where no mod serves one (`merge_base_file`).

## The content stage

A script mod's content module (mod.json's `"content"`, [modding/content.md](../../../assets/modding/docs/content.md)) runs in
`hos_mods_init`, in the list's order, before the mods' files are indexed: `modrt_content` (`host/modapi/content.c`) runs it
once in a runtime of its own (context `content`), or takes its plan from `modcache/content/plans/` when its script files
are the same, and makes its outputs in `modcache/content/<key>/` (`host/mod_content.c`). `index_content` serves them as the
mod's own: `romfs/` as its RomFS files (its models and textures), `patches/` as its typed patches (the actor tables' rows,
every language's texts, the maps' placements), and each `packs/<name>.txt` as a new actor's pack, made at the end of the
merged-file step (`romfs_content_pack`, `host/mod_content_pack.c`) of the pack the layers serve for the actor it copies.
The size table sizes the new packs and their members as files the game lacks. What the game defines, and what a game run
has to confirm: [content.md](content.md).

## Resource size table

The game sets aside a fixed size per file in its `System/Resource/ResourceSizeTable.*.rsizetable.zs`
(`ResourceSizeTable.Product.111.Nin_Ounce_NVN2.rsizetable.zs` in the current version). At a start with mod files,
Longshot serves one table made from the final files: the game's own, with the button prompts' font entry raised in
it, every enabled mod's own table merged in (the larger entry wins, a mod's own table is a floor) and the entry of every
file the layers serve raised to what its size needs; a
file the game doesn't have gets an estimate unless a mod's table gives it. Two mods that each grow files load together.
The table is written to `modcache/rsizetable.zs` in the game folder. A mod file whose path is in another case than the
game's takes the game's entry. A mod's table for another game version only raises the entries of its own mod's files.
The files inside a pack a mod serves have entries of their own and are raised the same way (`restbl_pack_raise`);
`tests/test_mods_packs.py` checks that on made-up packs. The table is kept with a record of what it was made of
(`modcache/rsizetable.txt`: the game's table, the prompts', each mod's own table and each served file, by their content
hashes in `modcache/hashes.txt`): a start with the same files serves it as it is and reads no file whole, and one
changed file, another order or another mod switched makes it again. A file's hash is read again only when its size or
last write changes, so a file rewritten in place with the same size within the file system's time step (two seconds on
FAT) is not seen as changed: stop the game, change the file, start it.

If the table can't be made, the last enabled mod's own table is served, with `host/prompts.c` merging the button
prompts' entries into it (the larger size of each), keyed by the game's own table name; a table it cannot merge is
served as it is, and the game's own button icons are used.

Without mods, `host/prompts.c` serves the table the game opens as the RomFS's own table of that name with the font's
entry raised, written to `cache/prompts/rsizetable.zs` at the start. No table is made at the build: the RomFS can hold
another version's tables beside the game's (a base dump with an update over it), or be another dump than the one the
build read, and a table that isn't the game's own makes it drop files it needs at the start (a crash reading guest
`0x1030`, #1109). When the RomFS has no table of the name the game opens, or no font entry in it, the game gets its own
table and its own icons. The prompts' copies of the textures and layouts are left out the same way when they are not the
size of the RomFS's files.

`host/texts.c` rewords one of the game's texts for PC; a mod with its own copy of that file wins.

## What the build stamps for the launcher

A game folder's `longshot_version.txt` (one `key=value` a line, written by `nx2/make_game.py`) tells the launcher about
the build without starting it. For mods, three lines side by side:

- `mods_api=<major>.<minor>`: the script mods' API version this game runs (`LSAPI_VERSION` of
  `host/modapi/longshot_api.h`, generated from `modapi/schema/api.toml`), as in `mods_api=0.1`. The launcher leaves out
  of Browse and of an install a mod whose manifest's `api` is another, which this game would turn off (`api`,
  [the resolver's reason](../../../assets/modding/docs/manifest.md#why-a-mod-is-off-the-reason-codes)). A folder built without the
  header has no such line: the launcher then decides nothing from it.
- `mods_switches=<names>`: the mods' switches this folder's game reads, comma-separated (`HOS_MODS_LIST,HOS_NO_MODS`,
  `MODS_SWITCHES` in `nx2/make_game.py`; [the list](#discovery-and-order)).
- `system_mods=<name>:<sha256>:<flags>,...`: the system mods this game trusts
  ([assets/modding/docs/system-mods.md](../../../assets/modding/docs/system-mods.md)), comma-separated in the table's order (by name), from
  the table compiled into the game (`modrt_system_mods` of `host/modapi/system_mods.h`, which `modapi/generate.py`
  writes from `assets/modding/system/`; `system_mods_trust` in `nx2/make_game.py`), as in
  `system_mods=mod-inspector:cba8...bee9:1`. `<name>` is the folder `system_mods/<name>/` of the game folder and the id
  `system/<name>` (`a-z`, `0-9`, `.`, `_`, `-`; never `:` or `,`). `<sha256>` is 64 lower-case hex digits, the tree
  hash the game checks that folder against at every start (`host/modapi/system.c` `tree_hash`, `nx2/system_mods.py`
  `tree_hash`): sha256 over `<path>\n<sha256 of the file's bytes>\n` for every file of the folder, `<path>` its
  `/`-separated UTF-8 path under the folder, the paths sorted by their bytes. In the installed folder every file
  counts, dot files too, and a link, a device, a mod's folder with no file, more than 256 files,
  more than 8 folders deep or a file over 4 MB means the game does not trust it. `<flags>` is the decimal sum of
  `MODRT_SYSTEM_*`: 1 on unless the player switched it off, 2 it loads in a game with no mod of the player's too, 4
  required (no switch); 8 is reserved, never reused (it was `"with-presence"`, gone 2026-11-20: the Discord status is an
  `"always"` system mod now). A game with no system mod has the line with nothing after `=`; a folder built before the line
  has none, and the launcher then decides nothing from it. A system mod's row the launcher shows as trusted only when
  its folder hashes to the line's hash; one in `system_mods/` the line does not name, the game never reads.

## The Mods tab

The Insert menu's Mods tab (`gpu/vk/vk_menu.cpp`, between `can_mods` and `draw_mods`) is drawn from the host's
functions (`mod_info`, `mod_edit`, `cheat_info` from version 35, and version 45's `mod_code`, `mod_build`, `mod_page`,
`mod_setting`, `mod_permission`, `mod_prompt`, `mod_live`, `mod_dependents`, `mod_restart`, `mod_dev`, `mod_reload`),
not from the menu model: its lines come and go with the mods, so none is a
`gpu/vk/menu/` module row and none has a key in `longshot_options.ini` (the switches and the order are `mods.json`'s).
It has three pages, one shown at a time (`mods_view`):

| Page | Lines (`ModLine.kind`) |
|---|---|
| The list (`MODS_LIST`) | Safe start's line (`S`, `HOS_NO_MODS`), **Built in** (`b`) and **Your mods** (`u`) over the mods (`m`, a short status from `mod_status`), **Restart now** (`R`) under them while a switch waits for a restart |
| A mod's page (`MODS_PAGE`) | its name (`t`), **Enabled** (`e`), **Permissions** (`p`), **Settings** (`g`, `v`, `P` its own settings page), **Cheats** (`h`, `s`, `c`), **About** (`a`, `i`: Version, State, Has, Notes), **Start again** (`x`), **Move in the list** (`M`, not for a system mod), **Debug** (`D`, while it has a debug page mounted: `mods_open_debug`; the Open debug page key is a `v` line, `sub` `MKWVK_MOD_SETTING_DEBUG_KEY`) |
| Its Permissions (`MODS_PERMS`) | the title (`t`), a permission each (`q`): its words, a risk mark, an optional one's switch; a system mod's read only |

- **Opening and Back.** Enter (or a click: `mods_click_press`) on a mod's line, on Permissions or on Move goes to its
  page (`mods_go`). Back (`mods_back`, from `menu_tick` before Esc closes the menu) puts a picked-up mod down, closes a
  code warning, a keybind's wait or the mod's own settings page, else goes up a page and selects the line it came from
  (`mods_select`): the Permissions line, then the mod's line on the list. On the list Back closes the menu. The Debug
  line closes the menu under the mod's debug page (`vk_modui.h` `modui_open_debug`); the page's close calls
  `menu_mods_debug_closed`, and the next `menu_tick` opens the menu on the mod's page, the Debug line selected
  (`mods_debug_reopen`, `mods_debug_back`), before any key is read, so the press that closed it is not Back too. In play,
  `mods_debug_keys` takes each debug page's key (read again only when the pages change or the menu closes).
- **The page follows its mod by name** (`mods_view_valid`): found again when its place changed, the list when it went.
- **The switch** keeps the tab's rules: a code mod's warning before On (`mod_code`, `mod_edit` op 4), Off for a library
  running mods need asked twice (`mod_dependents`), a script mod's switch at once (`mod_live`), the host's refusals
  (a required system mod stays on). The Discord status is the system mod `system/discord`, switched here like any
  other mod: no other tab has a row for it.
- **The list's status** (`mod_status_text`): On or Off, Faulted (stopped by its faults or its entry failed), On, waits
  for permissions, On, not loaded, then ", waits for restart" or ", needs a rebuild" for a switch that waits, and
  ", unsafe" (its "Has" line starts with Unsafe: native code or its own sites; or it holds an unsafe permission). A
  fault or the unsafe mark puts a red diamond on the line.
- **Moving**: Move in the list goes back to the list with the mod picked up; Up and Down move it a place
  (`mod_edit` op 2 and 3, never above a system mod), Enter or Back puts it down.
- `tests/test_mods_menu.py` builds this part of the source against a fake host, with no Vulkan or ImGui, and walks the
  pages: the list, a page, its Permissions, Back to each line, moving, the warning, the dependents, Restart now, Start
  again, Reload, the Built in group.

## Log lines

`mods: <n> mods from <root>: <n> RomFS entries`, `mods: <mod>: <n> RomFS files (<n> replace the game's, <n> added)`
(with `, ExeFS patches` and `, cheats` when it has them), `mods: <path> <- <file>` (the first 200 files read from mods),
`mods: none in <root>`, `mods: ... is off`, `mods: <mod>: off (the Mods tab)`, `mods: the list (the order and the
switches) is <file>`, `mods: <mod>: ExeFS <file>: <state>`, `mods: resource size table: ...`,
`mods: <path> is a link to a folder: left out`.

## The checked example

`tests/test_mods_size_table.py` builds the files below in a temporary folder, runs the real `host/mods.c` and
`host/prompts.c` against them through a Linux file-system stand-in, and checks the results. It reads this block, so
keep its markers. The paths are invented; this is test input, not a format Longshot reads. There is no `mods.json`, so
the order is the paths'.

<!-- romfs-example -->
```json
{
  "mods/01-example/romfs/Example/message.txt": "first mod\n",
  "mods/01-example/romfs/Example/only-first.txt": "kept from the first mod\n",
  "mods/02-override/romfs/Example/message.txt": "second mod\n",
  "mods/_disabled/romfs/Example/off.txt": "not enabled\n",
  "mods/contents/demo-title/00-nested/romfs/Example/nested.txt": "nested mod\n",
  "mods/contents/demo-title/00-nested/romfs/Example/message.txt": "nested mod wins by its full path\n",
  "mods/03-code-only/exefs/ignored.txt": "not a real patch; not loaded\n"
}
```
<!-- /romfs-example -->

| Open | Result |
|---|---|
| `Example/message.txt`, `example\MESSAGE.TXT` | The nested mod's: `contents/...` sorts after `02-override` |
| `Example/only-first.txt` | The first mod's |
| `Example/off.txt`, `ignored.txt`, `Example`, `Example/missing.txt` | No replacement |

It also disables mods one by one, runs with and without `HOS_MODS`, and checks that `HOS_MODS` pointed at one mod
loads nothing. On Windows and macOS the file-system part is skipped.

## Not part of the contract

For an emulator mod (no `mod.json`): no version field, dependencies, catalog, per-mod save profiles, or code modules
other than the kind above. A script mod has its manifest for those ([modding/manifest.md](../../../assets/modding/docs/manifest.md)).
Removing a mod does not undo what was saved with it, and an ExeFS patch stays in the game until it is built again.
