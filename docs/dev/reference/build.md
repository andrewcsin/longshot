# The build

How to run `longshot-build`: its commands and options, the switches it reads, the compiler memory gate, the guest
profile, how long a build takes, and what each error means. How the builder works inside (the lift, the units, gen/,
the caches' keys) is in [the builder](builder.md); what a launcher reads from it is in [its events](build-events.md). To
set up a PC, see [setup](../setup.md); for quick builds against a base, see [developing](../developing.md#build-quickly).

## Build a game folder

`longshot-build` is in `rust/target/release/` once built (`cd rust && cargo build --release`), and in every player's
builder beside the tree it builds from. It finds that tree (`host/`, `gpu/vk/`, `third_party/`, `assets/`) at or above
its own folder; `--root` or `LONGSHOT_ROOT` names another.

```sh
longshot-build build --game <file.nup> --out <game folder>     # a first build
longshot-build update <game folder>                            # the same folder again, from what it was built from
longshot-build check --game <file.nup>                         # the supported build? (exit 0: yes; 1: no)
longshot-build share <game folder> [--out <dir>]               # the pipeline list zipped for the "Submit your pipelines" issue
longshot-build --version
```

`--game` is a .nup, or a folder with `romfs/` and `exefs/` in it (an unpacked dump: a developer's; its romfs is
hard-linked into the game folder, a copy across drives). A game folder built from a .nup reads its romfs from the .nup
in place: **keep the .nup where it was**, or the game stops with `nup_moved` and the folder must be built again
([the romfs, read in place](builder.md#the-romfs-read-in-place)).

| Option | What it does |
|---|---|
| `--work <dir>` | The work folder. Default: one per game folder in the per-user cache ([where things are](#where-things-are)) |
| `--store <dir>` | The stores' folder (the object store and the lifts' store), shared by every work folder. Default: `LONGSHOT_STORE`, else the cache's `store/` |
| `--root <tools>` | The tree to build from. Default: `LONGSHOT_ROOT`, else found beside the program |
| `--jobs N` | Workers for every step that runs side by side: the lift's units, the compilers, the prompts' textures, the shader preparation. Default: `LONGSHOT_JOBS`, else one per CPU thread but one; `0` is the default. The [memory gate](#the-compiler-memory-gate) holds back the big compiles either way |
| `--json` | [Events](build-events.md) as JSON Lines on stdout, and nothing else there. Without it, the same as text for a person |
| `--language <code>` | The game's language (`en-US`, `en-GB`, `fr`, `fr-CA`, `de`, `it`, `es`, `es-419`, `pt-BR`, `nl`, `pl`, `ru`, `ja`, `ko`, `zh-Hans`, `zh-Hant`). Default: the folder's, else the system's (`LC_ALL`, `LC_MESSAGES`, `LANG`, `LANGUAGE`), else `en-US`. `update` keeps the folder's |
| `--upscaler dlss,fsr4\|none` | Upscalers built in. `dlss` needs NVIDIA's SDK in `LONGSHOT_NGX_SDK` ([setup](../setup.md#upscaler-sdks-optional)). `update` keeps the folder's unless given |
| `--compile-shaders most\|all` | What the shader preparation builds, written to `longshot_options.ini` (`compile_shaders=`): `most` (default), or `all`, the predicted pipelines too (about 40 % more time) |
| `--no-prepare-shaders` | Leave the shader preparation to the game's first start |
| `--user <folder>` | The user folder the game is started with: its `mods.json` says which mods' ExeFS patches go in |
| `--log <file>` | A second copy of the log, beside the work folder's `build.log` |

Exit status: 0 done, 1 stopped (the `error` event says why), 2 a command line it does not take (said on stderr with the
usage).

### One stage at a time

For developers, to run and time a stage alone. Each takes `--json`.

| Command | What it does |
|---|---|
| `longshot-build image --game <...> --work <dir> [--out <folder>] [--user <folder>]` | The read stage: `<dir>/exefs/` and `<dir>/image/` (the mods read from `--out`'s, default `<dir>/folder`) |
| `longshot-build index --game <file.nup> --out <folder>` | The romfs's index alone, into `<folder>` |
| `longshot-build lift --work <dir> [--store <dir>] [--jobs N]` | The lift, from `<dir>/image/` to `<dir>/gen/`, with the tree's tables and guest profile |
| `longshot-build compile --work <dir> [--store <dir>] [--jobs N] [--upscaler ..]` | The compile of `<dir>/gen/` and the tree into `<dir>/build/`, with the environment's switches (a release build only with `RX_RELEASE=1`) |

The lifter has its own command for its parts, `longshot-lift` (`lift`, `discover`, `sites`, `profile`, `words`,
`decode`; [the builder](builder.md#the-whole-lift)).

## What builds again

Everything is cached by exactly what makes it ([the builder](builder.md#the-lifts-cache)):

- **The read stage** runs every build (about a second): the exefs, the patches, the image, and the romfs's index
  beside the lift and the compile.
- **The lift** is skipped when its key is the same (0.2 s). Otherwise only the units whose functions' keys changed are
  lifted again, and only units whose text changed are written: a mod, a hook site or an ExeFS patch that changes one
  function lifts one unit.
- **An object** is compiled again only when its compiler, flags, source or a header it read changed. A header edit
  compiles the files that include it; a new builder version that lifts the same units compiles nothing of the game.
  `host/version.c` and `gpu/vk/vk_version.cpp` carry the version line, so they compile again when the version or the
  sources' fingerprint changes.
- **A link** is skipped when nothing it reads changed.
- **The assets** are each cached by their inputs: one changed text archive remakes that language, one face's picture
  that face's prompts.
- **The shader preparation** has real work only when the shader translator's stamp changed ([the
  builder](builder.md#the-compile)): any code change to `gpu/vk/eden`, `gpu/vk/sirit`, `gpu/vk/compat`,
  `vk_shader.cpp`, `vk_bank.cpp` or `vk_state.h` makes every player translate every program again
  ([switches](switches.md#adding-or-removing-a-switch)).

## Build switches

Read by the builder, not the game, so they are not in `switches.def`. An on/off switch follows the game's rule: unset,
empty, `0`, `false`, `off` or `no` is off.

**Where and how much**

| Switch | What it does |
|---|---|
| `LONGSHOT_CACHE=<dir>` | The per-user cache: the work folders and, by default, the stores. Default: `%LOCALAPPDATA%\Longshot\Build` on Windows, `$XDG_CACHE_HOME/longshot-build` (else `~/.cache/longshot-build`) elsewhere |
| `LONGSHOT_STORE=<dir>` | The stores' folder (`--store` wins) |
| `LONGSHOT_ROOT=<dir>` | The tree to build from (`--root` wins) |
| `LONGSHOT_JOBS=<n>` | Workers (`--jobs` wins); `0` or empty: one per CPU thread but one. Not a whole number: `bad_jobs` |
| `LONGSHOT_MEM_GATE=0` | Compilers start by the job count alone ([below](#the-compiler-memory-gate)) |
| `LONGSHOT_MEM_LIMIT_GB=<n>` | Memory the compilers may reserve together, whatever is free now |
| `LONGSHOT_MEM_RESERVE_GB=<n>` | Memory the gate keeps free (1.5) |
| `LONGSHOT_NO_PREPARE=1` | Leave the shader preparation to the game's first start (as `--no-prepare-shaders`). A preparation that dies or hangs inside the GPU driver's compiler is started again without that shader: [shader preparation](shader-preparation.md) |

**The compile**

| Switch | What it does |
|---|---|
| `LONGSHOT_IR_LEVEL=<level>` | The lifted units' level (`O1`) |
| `RX_HOT_OPT=<level>` | The guest profile's hot units' level (`O2`; `O1` for a fast build, never measured) |
| `RX_A64_RT_O2=0` | The lift's runtime (`gen/rt`) at the lifted units' level instead of `-O2` |
| `RX_MARCH=<level>` | The game's CPU level. Default: this PC's CPU (`-march=native`); `cpu_unknown` when clang cannot say what that is |
| `RX_VK_PGO=gen\|<file>` | The renderer counts branches for a profile, or builds with this one. Default: `assets/profiles/longshot_vk.profdata.xz` ([recording one](../developing.md#record-the-renderers-play-profile)) |
| `RX_RELEASE=1` | A release build: no console window, shaders prepared before the title. `build` and `update` always are; `compile` only with it |
| `LONGSHOT_THIRD_PARTY_OBJECTS=<dir>\|0` | The prebuilt third-party objects. Default: the tools' `third_party_objects/`; `0`: compile them |
| `LONGSHOT_TRACY=1`, `LONGSHOT_TRACY_FIBERS=1` | A Tracy build ([profiling](profiling.md#tracy)); the game's fibers told to Tracy |
| `LONGSHOT_NGX_SDK=<dir>` | NVIDIA's NGX SDK, for `--upscaler dlss`; ignored by a build that did not ask for DLSS |
| `LONGSHOT_VERSION=<name>` | The release's name. Default: a `VERSION` or `version.txt` file at the root, else `git describe` of the version tags |

**The tools**

| Switch | What it does |
|---|---|
| `EMSDK=<dir>` | Where clang and lld are looked for when not on the PATH (`~/emsdk`, `C:\emsdk`) |
| `RX_TARGET=windows`, `LONGSHOT_MINGW=<dir>` | The Windows game, with llvm-mingw's clang, headers and libraries (on Linux: the Windows game built there; its shaders are prepared on the PC that plays it) |
| `LONGSHOT_SYSROOT=<dir>` | The root a Linux build compiles and links against (the AppImage's) |
| `RX_CPM=<dir>` | A CPM package cache, looked in first for the Vulkan, SPIR-V and VMA headers and FFmpeg |
| `LONGSHOT_VULKAN_HEADERS`, `LONGSHOT_SPIRV_HEADERS`, `LONGSHOT_VMA_HEADERS` | Each a package root or its `include/` |
| `LONGSHOT_FFMPEG=<prefix>` | FFmpeg's static libraries (Linux; else `pkg-config`'s) |
| `LONGSHOT_SDL2=<file>` | `libSDL2-2.0.so.0` to put beside a Linux game |
| `LONGSHOT_TOOLS`, `LONGSHOT_BUILDER_EXE` | Set by a packaged builder: the game folder gets the builder's launcher, and `longshot_version.txt` names the builder |

**The read stage** takes `HOS_MODS` and `HOS_OPTIONS_FILE` as the game does, to find the same mods' ExeFS patches. The
shader preparation runs the game without the builder's own environment (its `LONGSHOT_*` switches, the AppImage's
libraries), but with `LONGSHOT_SHADER_STORE`, so it prepares in the store the game plays with.

<!-- TODO(dev.py): build_compile reads RX_VK_ONLY and RX_GAME_ONLY (Mode::RendererOnly, Mode::GameOnly), but
longshot-build's compile_options sets Mode::Game, so neither reaches a longshot-build command today; dev.py vk and
dev.py pack's game-only packs need a way in (an option, or compile_options keeping the mode). -->

## The compiler memory gate

`build_core::memory::Gate` starts each compiler by the memory there is, not only by `--jobs`:

- A compile starts when the free memory, less what the running compilers may still take on top of what they hold now,
  keeps its own peak (an estimate from the unit's size and its largest function) and `LONGSHOT_MEM_RESERVE_GB` (1.5)
  free. With `LONGSHOT_MEM_LIMIT_GB` the needs of those running and its own must fit in that instead, whatever is free.
- Some always run: up to 4 on Windows (half the threads on smaller CPUs), which pages rather than fails; one on Linux.
- **What a running compiler holds** is the resident memory of the compiler and all its descendants. A compiler that
  has ended counts 0, and so does a counter that can't be read.
- The free memory is read again every second, so a program opened during a build makes later compiles wait.

The scheduler starts the costliest units first; when the first waiting one does not fit, the next that does starts
instead, so the CPUs stay busy while a big one waits for room.

## Where things are

The work folders and the stores are in the per-user cache, apart from the game folder and the tools:

```
<cache>/work/<game folder's name>-<hash>/    exefs/, image/, gen/, build/, build_times.json, build.log, longshot-build.lock
<cache>/store/compile/                       the object store
<cache>/store/lifts/<key>/                   whole lifts
```

The layout and what each holds: [the builder](builder.md#the-stores-and-the-work-folder). A first build writes about
6 GB of lifted IR and 2 GB of objects there; the builder warns (`low_disk_space`) below 9 GB free for a first build
and 1 GB in the game folder. Keep the work folder to keep updates quick; deleting it, or the whole cache, only makes the
next build a first build. The game folder must not be inside the work folder, the stores or the tools, nor hold them
(`game_folder_overlaps`).

## The guest profile

The lifter places and optimises the game's code by the guest profile, `assets/profiles/guest.profile` ([the
builder](builder.md#the-guest-profile)). It replaces the hot list and the hot pieces' clang profile. It holds
addresses, hashes and counts, nothing of the game's code, so it is committed.

### Record the guest profile

1. Build a game folder as usual: `longshot-build build --game <file.nup> --out <folder> --work <work>`.
2. Lift it instrumented and compile it: `longshot-lift lift --work <work> --repo . --exefs <work>/exefs
   --profile-generate`, then `longshot-build compile --work <work>`.
3. Put `<work>/build/longshot` (`longshot.exe`) over the folder's game, and play the scenes the profile should cover
   with `HOS_GUEST_PROFILE=<raw>` set: `host/guest_profile.c` writes the counts every 10 s and at exit. Create
   `<raw>.reset` to clear the counters (after the loading), `<raw>.dump` to write them now.
4. Make the profile, adding to the committed one: `longshot-lift profile --map <work>/gen/profile_map.txt --raw <raw>
   --into assets/profiles/guest.profile --out assets/profiles/guest.profile`. Several `--raw` files add up.
5. Build again: the profile is in the lift's key, so the next build lifts and compiles the game with it.

A profile changes the game's code layout and levels: measure it like any perf change (the
[measure skill](../../../.claude/skills/measure/SKILL.md)), on this PC and another GPU.

<!-- TODO(main): steps 2-3 are read from the code (longshot-lift lift --profile-generate, longshot-build compile,
host/guest_profile.c, host/hos_paths.h) and not run end to end; no guest.profile is committed yet. -->

## Build times

Measured on a Ryzen 9 7900X (12 cores, 30 GB), NVMe SSD, Linux, `--jobs 6`, from `build_times.json` in the work
folder: a **first build** of the game's 1,011 units took 7 minutes (421 s, the compile 419 s of it; its lift came from
the store, and a cold lift adds about 15 s at 6 jobs), and an **update with nothing changed** 2.2 s (read 0.8 s, lift
0.1, compile 0.3, finish 0.9). A rebuild that compiled two changed units and linked took 10.3 s. The shader preparation comes after and is not in these times: about 5 minutes on an RTX 3090 with `most`.

These numbers are quoted in the player docs (`docs/user/`): change them together. How to measure them again:
[developing](../developing.md#measure-the-build-time).

## When a build stops

Every failure a player can act on is an `error` event with a stable `code` and a sentence for the player; the full
list is in [the events](build-events.md#codes). The builder's own failures (`io`, `tool_failed`, `bad_data`) ask for
the build log, `build.log` in the work folder.

| Code | What happened | What to do |
|---|---|---|
| `game_not_found`, `game_folder_incomplete`, `not_a_nup` | `--game` is not a .nup, nor a folder with `romfs/` and `exefs/` | Choose the .nup the dumper wrote |
| `nup_missing`, `nup_incomplete`, `nup_unreadable`, `nup_locked`, `nup_drive_error` | The .nup can't be opened, ends early, is locked by another program (Windows: a backup, sync or virus scan), or its drive failed a read | Close what holds it, copy it again, or build from a copy on another drive |
| `nup_moved` | The game folder's index names a .nup that is gone or not the one it was built from (said by the game at its start) | Build again from the .nup where it is now |
| `unsupported_build`, `not_a_module` | Not the supported version (program `0400486024DEC000`, v131072, build `e0f3ccfa`) | Dump the supported version; `check` says which build it is |
| `romfs_incomplete`, `dump_damaged`, `dump_has_links`, `dump_unreadable` | Files missing or damaged (more than the stand-ins can cover), or links in an unpacked dump | Dump again; `longshot_damaged_files.txt` lists what was damaged |
| `work_folder_busy` | Another build holds the work folder | Wait for it, or stop it |
| `game_folder_not_writable`, `game_folder_link`, `game_folder_overlaps` | The game folder can't be written, has a link in it, or is inside the builder's own folders | Choose a folder of your own |
| `game_running`, `stage_failed` | The new files could not replace the old (the game is running from there) or could not be written; the old game is untouched | Close the game, free room, build again |
| `disk_full`, `drive_error` | No room, or the drive could not read its own files | Free room; repair the drive (`chkdsk <drive> /f` on Windows) |
| `not_built_here` | `update` of a folder this builder did not build (no `longshot_build.json`) | `build` into it once |
| `tools_incomplete`, `stage_not_ready` | The tree is not beside the program | Install the tools again, or `--root` |
| `compiler_missing`, `cpu_unknown`, `vulkan_headers_missing`, `ffmpeg_missing` | A tool or a package is missing | [Setup](../setup.md#3-set-up-the-compiler); `RX_MARCH` for `cpu_unknown` |
| `dlss_sdk_missing` | `--upscaler dlss` without `LONGSHOT_NGX_SDK` | Fetch the SDK, or build without DLSS |
| `compile_failed`, `link_failed`, `renderer_link_failed` | A file did not compile, or a module did not link | Read `build.log`. The next build does not fail the same way at once: a lifted unit that failed is lifted again, a failed link's objects compiled again |
| `image_missing`, `lift_missing` | `lift` or `compile` alone, before the stage before it | Run `image`, then `lift` |
| `bad_jobs`, `bad_language`, `bad_upscaler`, `bad_compile_shaders` | An option's value | The text names what it takes |

Warnings do not stop a build: `slow_disk`, `low_disk_space`, `asset_not_made` (the game shows its own text, prompts or
shaders without it), `shaders_not_prepared` (the game prepares them at its first start), `old_romfs` (an older build's
romfs folder in the game folder, removed), `romfs_copied` (an unpacked dump's romfs copied, not linked: another drive),
`no_npdm`.

A [hook site](hooks.md#why-a-build-stops-here) that does not resolve stops the lift with its own message, naming the
site.

## Where dev data lives

Everything the development tools keep goes in one **development folder**, apart from the player's data
(`~/.local/share/longshot`, `%APPDATA%\Longshot`): `~/.local/share/longshot-dev` on Linux (`$XDG_DATA_HOME`),
`%LOCALAPPDATA%\longshot-dev` on Windows, or `LONGSHOT_DEV_HOME`. `python -I scripts/dev.py paths` prints it and each
part; `dev.py paths <part>` prints one, for scripts.

| Part | What | Its own variable |
|---|---|---|
| `bases/` | Shared bases, one per commit of main (`dev.py base`) | |
| `builder/` | `tools.lock`'s build tools, one folder per `tools.lock` | |
| `stores/` | The builder's stores, which every base and pack shares (`compile/`, `lifts/`) | `LONGSHOT_STORE` |
| `queue/` | The job queue's `history.jsonl`, jobs' `tmp/`, `nvcache/` | `LONGSHOT_QUEUE_STATE` |
| `config/` | `dev_build.json`, `job_queue.json` | |
| `work/` | `mise run build`'s work folder (`work-windows/`: `RX_TARGET=windows`) | `--work` |
| `sdk/` | `scripts/fetch.py`'s SDKs: `ngx-linux/`, `ngx-windows/`, `ffx/`, `xess/` | `LONGSHOT_NGX_SDK` |
| `runs/` | Game runs: `control/` (`longshot_ctl.py`), `memtour-*`, `cover-*` | `--root`, `--out` |
| `update/` | `dev.py update`'s worktree `tree/`, `work/`, the game folder's `backups/`, `history.md` | |
| `tools/` | glslang (`mise run setup`) and Tracy's capture tools (`mise run tracy-tools`) | |

<!-- TODO(dev.py): confirm dev.py gives longshot-build --store <dev folder>/stores (it had stores/objects and
stores/lifts through LONGSHOT_OBJ_STORE and LONGSHOT_LIFT_STORE, which longshot-build does not read), and that
`mise run build` runs longshot-build with work/ as its --work. -->

The queue's tickets are in `$XDG_RUNTIME_DIR/longshot-queue` (Windows: `%LOCALAPPDATA%\Longshot\queue\tickets`).
Tooling's sign-in and chat files stay in `~/.config/longshot` (`%APPDATA%\Longshot`). A checkout keeps its own
`build-linux/` (`build-windows\`: runtimes, `dev.py game`'s folders, `deps/`). On a PC set up before the development
folder, run `python -I scripts/dev.py migrate` once, with no job in the queue (`--dry-run` says what would move). The
Test Farm sets its stores and `HOME` itself.

## Tools

| Tool | Purpose |
|---|---|
| `longshot-build` | A game folder from your dump, and each stage alone |
| `longshot-lift` | The lifter's parts: discovery, the sites, the whole lift, the guest profile, single words |
| `cargo run -p build-compile --example plan -- --work <dir>` | What the compile would build, and with which flags |
| `cargo run --release -p build-assets --example assets -- <step> ...` | One asset step alone |
