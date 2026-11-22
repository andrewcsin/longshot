# Architecture

Longshot runs the game's Switch 2 code natively on x86-64 Windows and Linux. Its AArch64 code is translated to C ahead
of time from your own dump and compiled with clang. Horizon OS and NVN2 are implemented natively in the host, and the
game's GPU work is replayed on Vulkan. Nothing is emulated at run time.

This page covers how the parts fit together, how a frame moves through them, how the renderer accounts for memory and
decides per PC, and the rules the code keeps. To build and run it, see [setup](../setup.md) and [the build](build.md). For switches, see
[switches](switches.md). For timing tools, see [profiling](profiling.md).

## The parts

| Part | Where | What it is |
|---|---|---|
| The lifter and build | [`nx2/`](../../../nx2) | Reads the dump, lays out the image, lifts each guest function to C, and compiles and links the game |
| The host | [`host/`](../../../host) | Horizon OS: threads, SVCs, memory, file system, HID, audio, display, and NVN2 (`nvn_native.c`) |
| The renderer | [`gpu/vk/`](../../../gpu/vk) | The Vulkan back end: replays NVN2 command streams, translates shaders, presents, runs upscalers and frame generation |
| Vendored code | [`third_party/`](../../../third_party), `gpu/vk/eden`, `gpu/vk/sirit` | a64-kit (NSO loader and lifter), Eden's SM86 shader recompiler, SDL, ImGui, the upscaler SDKs. Each part of `third_party/` is checked against its `PROVENANCE.md`; `gpu/vk/eden` and `gpu/vk/sirit` are adapted copies kept in the tree |

The lineage: mkw-recomp (Mario Kart World) supplied the lifter, runtime, NVN2 layer and Vulkan back end, and Longshot
continues [Hookshot](https://git.magicbean.dev/MagicBeanDev/Hookshot). `nx2/`, `host/` and `gpu/` stay close to mkw-recomp so
its fixes still apply as a patch, which is why game-specific code goes in new files where possible.

### From dump to game folder

[`nx2/make_game.py`](../../../nx2/make_game.py) runs the whole build (see [setup](../setup.md)). The stages:

```
.nup dump ──nup.py, unpack.py──▶ exefs + romfs   (ZBIC-compressed NSOs rewritten as plain ones; third_party/zbic)
   │  a64-kit nso.py + nso2.py (DT_RELR)
   ▼
modules ──image.py──▶ image in Eden's layout from 0x80000000 (rtld, main, subsdk*, sdk), imports bound; standalone.py hooks the HLE set
   │  lift.py --standalone (a64-kit + insn.py, lift_fixes.py, poll.py, chunks.py, rtgen.py)
   ▼
one C function per guest function, in chunks (<work>/sa/gen)
   │  build.py --standalone: clang -O1 (hot functions at -O2, split_hot.py), x86-64-v3 where the CPU has it, lld
   ▼
longshot(.exe) = lifted game + host/      longshot_vk.dll / longshot_vk.so = gpu/vk, loaded by host/rx_backend.c
```

The game folder holds `bin/longshot.exe` beside its launcher. Its own files stay in the folder above `bin`. What the game
writes at run time goes in two subfolders, which the host creates (`host/game_layout.c`, `gpu/vk/vk_paths.h`):

- `cache/`: the program cache (`longshot_programs.bin` and `.idx`), pipeline caches, this PC's pipeline state list
  (`longshot_pipeline_states.bin`) and `longshot_driver_faults.txt`. The caches are made for this build and GPU, so they
  can be deleted. Deleting the driver faults file sends the programs that crashed the driver's compiler to it again, and
  deleting the state list loses the pipelines this PC's play recorded.
- `logs/`: logs and traces.

With mods, `host/mods.c` adds `modcache/`: what it makes from the mods (merged archives, the size table, content
modules' outputs, compiled TypeScript in `modcache/js/`). It can be deleted: the next start makes it again
([mods](mods.md)). The build puts the system mods, which the game only reads, in `system_mods/`
([system mods](../../../assets/modding/docs/system-mods.md)).

The programs' SPIR-V is not in `longshot_programs.bin` but in the player's **shader store** (`gpu/vk/spirv_pack.h`):
`%LOCALAPPDATA%\Longshot\shaders` on Windows, `$XDG_CACHE_HOME/longshot/shaders` (else `~/.cache/longshot/shaders`) on
Linux. Each program's SPIR-V is kept there once, by its content, for every game folder, and a record names its place
and hash: a read gives those words or nothing, whatever is at that place now. Builds with different translators share
nearly all of it (99.6% of programs between a stable and a nightly), so a further build adds about 0.15 GB of records
instead of about 8 GB. The cache file's head names the store, and a cache of a store that is gone starts over. Deleting
the store while no game runs is safe: each game folder prepares again. A store made again is new files put in the old
ones' place, never the old ones cut short, so a game still reading them keeps them (Linux), and while one has them open
they are not replaced (Windows). The builders keep `LONGSHOT_SHADER_STORE` for the game they start (the shaders' preparation
at the build, the AppImage's Play), so the shaders are prepared in the store the game plays with.

### The host

- **The SDK is replaced at the `nn::` boundary.** `HLE(<mangled name>)` functions in `host/` stand in for the SDK's
  OS-facing functions. The rest of the SDK (libc, `nn::util`, `nn::mem`, NVN2's front end) runs as lifted code. Any
  OS-facing import with no implementation gets a generated stub that logs its first call.
- **Memory** is one reservation of 512 GB (`host/hos.h`). The image sits at `0x80000000`, the heap grows up from 64 GB,
  and address regions grow down from 512 GB. Memory is committed when it is handed out or first touched.
- **Guest threads** run on virtual cores (`HOS_VCORES`, on by default).
- **Game-specific hooks** are gated on the game's build ID, never matched by guest address alone. For example, MKW's
  hooks check `hos_game_is_mkw`.

### Game services

What host code (and the script runtime above it, Modding API plan M3) knows of the game, each read in one place under
`host/game/`. Every guest read is bounded (`game_peek`, `flags.h`): an address outside the guest window reads as
nothing, never a fault, so any thread may read; none takes a lock or allocates, and only the flag writes and the pause call into the game. They are made for the
frame phase `GAME_PHASE_ACQUIRE` (the main thread, between its frames). There the game's background threads (actor
create/delete, loading, placement) still run and the job workers' join is not proven (spike S1), so a value is as the
game left it at its read: whole within a field, but two fields can straddle a change for a frame (the old map's name with
the new load's flag), and Link's position can mix two frames if his update overlaps the read. A field that cannot be read
is left out (`have`), never guessed; each service says which fields this build can give (`*_features()`, none on MKW).

| Service | Fields | How each is read and kept safe |
|---|---|---|
| `flags.h` | the game's flags by name (Bool, Int, Float, Enum, String64, UInt) | GameDataMgr's tables, the table size capped, an entry past the count none, a String64 copied whole and ended |
| `state.h` `game_state_read` | mode (title, loading, play, paused, movie), map (the game's name), age, loading, paused, event, movie | the flags (`Sequence_CurrentBanc`, `_IsLoadingBanc`, `_IsChildhood`), EventMgr's event (+104), the movie pacing's last movie update (`host/nn_vi.c`) and when Link was last updated (`player.h`). Title: no flags, no map, Link never updated or not for 90 s; play: Link updated within 250 ms; paused: not for longer (inferred: the pause menu stops his update, and nothing else of it is read; back at the title it reads paused until the 90 s pass). Time of day: the world's clock, as `QueryWorldGetCurrentTime` reads it (`GAME_WORLD_*`, read from the code, not run) |
| `player.h` `game_player_read` | present, position (m), facing (degrees, 0 toward +z), life and max life (quarter hearts), rupees | Link's actor as his last update handed it (`hos_oot_lift_player`), used only within 250 ms of it and while his vtable and his movement's back pointer still name him; the position finite and within 1e6 m; life, rupees and facing from the flags. Velocity: his character controller's body (+0xe0); wallet: the Int flag `0xe0010a50` the pouch's caps name for rupees (both read from the code, not run) |
| `flags.h` writes | a switch (`game_flag_set_bool_queued`, `flag_set.c`), a counter (`game_flag_set_int`); the Debug tab's raw `game_flag_set_bool` | a switch through the game's own Bool setter (`game_call`), which queues the save's copy and applies at the game's next update: the only service that calls into the game, so only from a guest thread (the acquire phase's main thread is one); a counter as one 32-bit store in place. Script mods reach them only through `host/modapi/writes.c`'s deny list and ranges ([writes.md](../../../assets/modding/docs/writes.md)) |
| `pause.h` | the game held still (`game_pause_hold`), its 2D layer hidden (`game_hud_hide`) | the game's pause manager asked for and given back `DebugPause` (its camera row cleared in its mask meanwhile), and the event action `OneShotSetLayerVisible` called with `Layer2D`, both through `game_call` from the acquire phase's main thread; the manager's and the layers' tables read bounded, the counts capped. Script mods reach them through `game.pause()` and `longshot/ui`'s `hideGameHud()` ([camera.md](camera.md#pause-and-the-hud)) |

The control bridge's samples (`host/oot_state_tap.c`) read the map, load, age, event, position, facing, life and rupees
through these; `tests/test_game_state.py` checks them over made-up guest memory.

### The renderer

- `host/nvn_native.c` implements NVN2 over guest memory in place: objects live wherever the game puts them. Command
  buffers record an op stream (`gpu/render/rx_nvn.h`), and queue submits hand that stream to the back end.
- `gpu/vk` replays it on Vulkan 1.3. Guest pools are imported as host memory and mirrored in VRAM. SM86 programs go
  through Eden's recompiler to SPIR-V, and mesh and task programs use `VK_EXT_mesh_shader` or a compute fallback
  (`RX_VK_MESH_SHADERS`).
- Its threads: the game's own, one render thread that replays every command buffer, from 6 cores a recorder thread that
  makes the driver's calls for it and ends and submits each part the render thread hands it, and a presenter thread
  ([threads.md](threads.md)).
- `gpu/vk` is the only renderer. Without a usable Vulkan nothing is drawn, and the log says "no renderer".
- The interface between the host and the renderer is `MkwVkHost` / `MkwVkRenderer` in
  [`gpu/vk/vk_api.h`](../../../gpu/vk/vk_api.h). Any change to it bumps `MKWVK_API_VERSION`, and both binaries are rebuilt
  together.
- The host publishes small samples that the renderer reads, such as the pointer (`MkwVkPointer`,
  `host/display_pointer.h`) and the frame's jitter (`MkwVkJitter`). Each sits behind a short lock of its own. The
  renderer never calls the window system for them, and no window call runs while one of those locks is held.

Why Vulkan: the game draws its detailed geometry with NVN2 task and mesh programs, which `VK_EXT_mesh_shader` runs as
they are. `VK_EXT_external_memory_host` lets the GPU use the game's pools in place instead of through copies, SPIR-V
comes straight from Eden's IR, and descriptors are bindless like NVN's own pools. The renderer is a library of its own
(`longshot_vk.dll`, `longshot_vk.so`), loaded by `host/rx_backend.c`. Where its code comes from is in
[`gpu/PROVENANCE.md`](../../../gpu/PROVENANCE.md).

## The frame pipeline

With the render thread on (Threaded rendering, `RX_VK_ASYNC`), a frame passes through four stages. In order: the game's
threads, the render thread (`replay_thread_main` in `vk_replay.cpp`), the presenter thread if it is on, and the GPU.

Notation: `P(k)` is present k, `S(k)` is the main thread's CPU signal for frame k, and `G(k)` is when the GPU finishes
frame k.

1. The main thread and its Presentation Thread hand over frame k's submits (`submit_q`: a capture of the pages
   written, then a job). The game's queues stop at an `nvnCommandBufferWaitEvent` on an event the CPU signals, so
   nothing can be recorded yet.
2. The Presentation Thread calls the present. It is held until `S(k)`.
3. The main thread runs **the game's frame wait**: `nvnSyncWait`, with no timeout, on the previous present's fence. The
   wait ends at `G(k-1)`.
4. The main thread signals `S(k)` (`nvnEventSignal`), with a capture of what was written since the submits.
5. `P(k)` is handed over (`RX_VK_PRESENT_AFTER_SIGNAL`, on). The render thread replays jobs as they come: the submits'
   memory work, then the signal's job, which records the frame's draws in parts and submits each part when it ends: a
   part ends at the first place the game has ended its render pass from `RX_VK_PART_MIN` (120) draws on (a submission's
   first from `RX_VK_PART_FIRST`, 32), and at `RX_VK_PART_MAX` (512) at most ([threads.md](threads.md)). With **the
   frame gate** (`RX_VK_FRAME_GATE=1`, a test) it starts frame k's jobs only once `P(k)` is handed over: whole frames.
6. The present's job records the copy into the window and calls `vkQueuePresentKHR`. On Linux, NVIDIA's driver holds
   that call until the copy is done.
7. Meanwhile the game's threads build the next frame. Each readback (`nvnBufferInvalidateMappedRange`) waits for the
   part that writes its range back.

So a frame is a ring: `G(k-1)` releases the frame wait, the signal follows, the render thread records frame k, and the
GPU runs it until `G(k)`. Nothing of frame k can be recorded before `S(k)`, and `S(k)` follows the frame wait.

### The waits

| Wait | Where | Why |
|---|---|---|
| The game's frame wait | the game | It keeps the game at most one frame ahead of the GPU. It also puts each read of GPU results (the exposure meter, the culling tables) one frame after its frame, and guards the per-frame memory the game fills in turn |
| The present after the signal (`RX_VK_PRESENT_AFTER_SIGNAL`, on with the render thread) | `vk_replay.cpp` | Present k is handed over after `S(k)`, once the game has written the frame's data; at most `RX_VK_FRAME_GATE_MS` (1000) |
| The frame gate (`gate_ready`, `RX_VK_FRAME_GATE=1`, off: a test) | `vk_replay.cpp` | Whole frames: a frame's jobs start at its present. Jobs a game thread waits on go through at once (`gate_upto`), and so does any job held past `RX_VK_FRAME_GATE_MS` (1000) with no present behind it. Off, jobs replay as they come |
| One present ahead (`RX_VK_PRESENTS_AHEAD`, 1) | `vk_replay.cpp` | Present k+1 is not accepted until present k is replayed |
| The present | the driver | NVIDIA on Linux returns when the frame's GPU work is done; other drivers return at once. `RX_VK_PRESENT_THREAD=1` (off) moves the present to a thread and queue of its own |

### What does not shorten the frame

The GPU idles at the start of each frame while the render thread records, and this is a property of the design, not
something to tune away. These have all been measured and do not help:

- **Recording faster at the end of the frame.** The GPU is behind by then, so the time saved goes to the present's wait.
- **Feeding the GPU sooner at the frame's start.** The idle time moves to mid-frame instead.
- **More presents ahead, or the presenter thread alone.** Frame k+1's draws still wait for `S(k+1)`.
- **Recording ahead of the signal.** The game writes per-frame data just before every signal, so a
  frame's first part is never final early.
- **Answering the frame wait early.** The frame's last recording both reads and writes the game's memory, so the only
  earlier answer is two frames ahead, and that made shadows flicker.

The way to a shorter frame is recording the geometry passes faster, because that is where the GPU outruns the render
thread.

### What the log counts

Every 600 presents, `vk: frame overlap (600 presents)` gives the GPU's idle time and upload time per frame, measured with GPU
timestamps. It splits them into the time before the frame's first recording with a draw and the time after. A second
line, `vk: frame overlap, by place`, gives a pair for each of the 2nd to 12th recordings, so you can see where in the
frame the GPU waited (`gpu/vk/frame_overlap.h`). The `vk: frame ahead` lines count what arrived with the signal.

## Memory budget

[`gpu/vk/mem_account.h`](../../../gpu/vk/mem_account.h) is the one place where the renderer's roughly twenty memory pools
meet. Each pool reports what it holds. One log line sums them beside the driver's count, and one arbiter asks the pools
for memory back when the card is nearly full. `tests/test_mem_account.py` checks it.

### The budget line

The line appears every 600 presents, after `vk: memory:`, `vk: memory heaps:`, `vk: image blocks`,
`vk: render target images:` and `vk: VRAM:`:

```
vk: budget: VRAM <sum> of <allowed> MB (<used> MB by the driver, <unaccounted> MB unaccounted): <pool> <MB>, ...; RAM <sum> MB (the process's private memory <private> MB): <pool> <MB>, ...
```

Pools are listed largest first. Pools under 1 MB are grouped as `others`. Each pool is listed under the heap its memory
is in. On Linux, the guest memory behind `imports` is shared memory, so it is not part of the private figure.

| Pool | What it holds |
|---|---|
| `textures`, `sparse textures`, `textures in RAM` | The texture cache |
| `target pool` | Images from dead render targets, kept for the next target of the same shape |
| `dead images`, `dead buffers` | Allocations that are released but still wait for the GPU |
| `other images`, `other buffers` | Every image or buffer made through `vk_vma.cpp` that no other pool reports: upscaler and frame generation images, recording streams, the 24 MB guest page table, mesh rings |
| `blocks free` | Free space inside the allocator's blocks (the driver counts a whole block as used) |
| `mirrors`, `shadows` | VRAM copies of the game's pools, and the write-back's second copy |
| `staging` | The texture upload arenas |
| `captures`, `capture spares`, `capture staging spares`, `capture table` | Submit-time copies of guest pages, plus spares kept for reuse |
| `imports`, `retired imports`, `retired records` | Guest memory the driver has pinned for the GPU |

`unaccounted` is the driver's count less the VRAM sum. It is the memory the renderer did not allocate itself: the
swapchain, the driver's pipelines and its own objects, memory the upscaler libraries allocate internally, two small
buffers made outside the allocator, plus a few tens of MB of timing noise. It reads `n/a` without
`VK_EXT_memory_budget`.

### The arbiter

At every eviction pass (every 10 presents), the arbiter compares `pressure` (the driver's count less the free space the
textures could still take) against two thresholds:

| Level | Trigger |
|---|---|
| 1 | `pressure` past 90% of the driver's allowance |
| 2 | the driver's count itself past 97% of the allowance |

At level 1 or 2, the pools that keep memory only for reuse are asked in order, until the excess is covered:

1. `capture spares`: trimmed to 32 MB (`cap_free_trim`). This happens only where the spares are device memory, as on an
   integrated GPU.
2. `staging`: idle VRAM arenas are released at the next present.
3. `blocks free`: compaction runs at the next present.
4. `target pool`: `pool_trim`, keeping half its cap at level 1 and nothing at level 2.

Steps 1 to 3 run once each time the level rises, and memory counts as calm again after 60 looks in a row at level 0.
Without that rule, a pool that is costly to remake would be freed and remade every pass. What the pools return comes
off the 90% rule's excess, not the 97% rule's. Mirrors, shadows, imports and captures in use are never
asked. Mirrors keep their own budget instead (`gpu/vk/mirror_budget.h`). Each return is logged as
`vk: budget: gave back`.

What the pools leave comes off the texture cache's budget. Within the allowance that budget never falls below a floor
(`gpu/vk/vram_compact.h`: 1800 MB on a card the driver allows under 8 GB, a quarter of the allowance above, and on the
smaller cards a floor that rises with an idle card up to half the allowance), so a full card does not evict the textures
in use one pass after another. Past the allowance there is no floor (`floor_within`): the driver pages VRAM out to system
memory there, and only the textures used in the last 60 presents stay.

### Each heap's budget

The allowance above is the sum over the device-local heaps, and one heap can be full while the sum has room. A card
without resizable BAR, and an AMD APU on Windows, has a second device-local heap of 256 MB that the CPU can write: the
window of VRAM (or of the UMA carve-out) behind the BAR. VMA puts a host-visible buffer the GPU reads there, the staging
arenas among them. On a Legion Go (8 GB UMA) a save load's staging took that heap to 252-277 MB of the 243 MB AMD's
driver allows while VRAM as a whole stood at 1.9 of 7.8 GB, and the driver refused every submit after
(`vk: submit ... failed (-2)`, VK_ERROR_OUT_OF_DEVICE_MEMORY): a black screen with the sound going on (#1879).

- `create_buffer` makes a host-visible buffer within its heap's budget first, so VMA takes the next memory type the
  buffer can use (system memory) when that heap is full, and makes it as before where no heap has room
  (`RX_VK_BUFFER_BUDGET=0`: as before). The `vk: memory heaps:` line shows each heap's use and budget.
- A submit the driver refuses for want of memory is made again, up to three tries, after the GPU's earlier work has
  finished, and the next present frees the idle staging arenas and the image reaper's queue (`gpu/vk/submit_retry.h`,
  `vk_replay.cpp`'s `submit_or_retry`; `RX_VK_SUBMIT_RETRY=0`: dropped, as before). Nothing is destroyed under the
  queue's lock. `RX_VK_TEST_SUBMIT_REFUSE=<n>` refuses the first try of every n-th submit, so any card plays the path.

## The memory check

`RX_VK_MEM_CHECK=1` counts breaks of the memory-sync rules. It never changes what the renderer does, and with it unset
each hook costs one flag test. It logs the first eight cases of each kind
and a summary every 600 submits (`vk: mem check`). Counts are totals since the start.

The renderer keeps several copies of each guest page: the pages captured at each submit, the VRAM mirrors, and the
write-back shadows. Most flashes and stale frames have come from two of those tables disagreeing, and the check tells
you which rule broke and on which page.

| Counter | Rule |
|---|---|
| `take_open`, `collect_open` | A capture is taken, and written pages are collected, only between recordings |
| `seq_mismatch` | Each submission takes the capture its own submit made (`takes not paired` counts paths the check does not cover) |
| `live reads` | Nothing the replay reads comes from live guest memory ([rule 2](#rules-from-mkw)), broken down by why no capture had the page |
| `gen_back` | The 64-bit page generation counter only goes up |
| `sync_over_gpu`, `sync_over_gpu_only` | Candidates only: a mirror sync copied over a page the GPU wrote. The check reads the page back. `replaced` means a word went back to its previous value, which is either a loss or the CPU resetting a counter, and the bytes cannot tell those apart. `on a page no CPU write made dirty` is the certain part: a real loss |
| `pages late at the replay` | Not a break. These are pages the replay found late (`RX_VK_LATE_AT_REPLAY`, on). Use `=0` to A/B against the behaviour without it |

The rules and counters are in [`gpu/vk/mem_check.h`](../../../gpu/vk/mem_check.h), which has no Vulkan in it and is
driven by `tests/test_mem_check.py`. The hooks are in `vk_memory.cpp` (`memory_capture_submit`, `memory_take_capture`,
`mirror_sync`) and `vk_replay.cpp` (`submit_q`, `submit_memory_work`).

The check has blind spots:

- A GPU write of more than 64 MB in one binding is tracked as a range, so every page in it counts as written.
- With `RX_VK_CAPTURE_WAIT=0`, every page the GPU ever wrote is a candidate.
- Host writes that carry no write mark are not covered. `tests/test_host_guest_writes.py` holds those to the rule by
  their source text instead.

## Device policy

[`gpu/vk/device_policy.h`](../../../gpu/vk/device_policy.h) is where the renderer decides by the PC: the GPU's vendor and
driver, VRAM, RAM, CPU count and OS. `tests/test_device_policy.py` runs every rule on made-up PCs.

- **`DeviceFacts`** is what `create_device` (`vk_main.cpp`) learns once, before the device is made. Rules ask the
  facts, never Vulkan.
- **`device_policy(facts)`** gives each rule's default for this PC.
- **`device_policy_env(policy, facts, get)`** applies the switches and records which fields a switch set. The result is
  `dev.policy`.

Each field's comment says **read** (its site uses `dev.policy`) or **site** (its site still decides with its own
switch, and the header only mirrors the rule for the log and the test). Sizes that depend on the driver's allowance are
computed in `policy_rule`, and each site calls the rule again at its first use.

The program cache's stamp covers `vk_shader.cpp`, `vk_bank.cpp`, `vk_state.h`, `eden/`, `sirit/` and `compat/`
(`nx2/translator_files.py`). `device_policy.h` is not in the stamp, so every field `vk_shader.cpp` reads must be folded
into `translator_stamp`. The test fails if one is not.

### How switches are read

`device_policy_env` reads every switch it handles by one rule:

- **Yes/no:** unset or empty gives the default. `0`, `false`, `off` or `no` turns it off (any case, surrounding spaces
  ignored). Any other value turns it on.
- **Number:** decimal digits only, within the field's range (`RX_VK_EQ_BIAS` allows one decimal point). Anything else is
  ignored, the default stays, and the log says so.

The shader translation's switches keep their own parsing: `RX_VK_FETCH_BOUNDS`, `RX_VK_NAN_BITS` and
`RX_VK_GATHER_OFFSET` in `device_policy_fixes_env`, and `RX_VK_WARP64` and `RX_VK_FRAG_SHUFFLE_FALLBACK` in
`make_profile`.

### The log

After `vk: driver:`, six `vk: policy:` lines appear: the facts, the driver fixes, what the card can do and what was
measured, sizes by the allowance, auto settings and threads, and finally the switches. A `*` after a value means a
switch set it, and the last line names those switches along with any ignored values. A field still decided at its site
shows only its default.

### Adding or changing a rule

1. Write the rule in `device_policy()` as a test of the facts. Test the **driver** (`driver_id`) when the cause is a
   driver's code, and the vendor only when it is the hardware. Add a version bound when a report names the driver that
   fixed it. The field's comment says which PCs it applies to, why, the issue, the driver version and the switch.
2. If you need a fact the struct lacks, add it to `DeviceFacts` and fill it in `create_device`.
3. If the rule has a switch, read it in `device_policy_env` and give it an `Sw` value and a row in
   [`switches.def`](../../../gpu/vk/switches.def). Prefer a default that is right for every PC over a new switch.
4. Make the site read `dev.policy`, not Vulkan, the vendor ID or the environment.
5. Add the field to `tests/test_device_policy.py` (`BOOLS` or `NUMS`), with its value on every made-up PC and a case for
   its switch.
6. If the rule changes what a GPU gets, say which GPUs and how in the pull request.

Some rules are keyed on a fact that may be the wrong one, and settling each needs a run on that hardware:

- **The native float add list** (`native_fadd_listed`).
- **Intel vendor rules** (the equal-depth margin, the part split before a draw, the uniform snapshot). These also catch
  Mesa's Intel driver.
- **"NVIDIA" rules.** These also catch NVK.
- **`mesh_no_optimizer`** on RDNA 3 and 4.
- **Small-card sizes**, such as the mirrors' third of VRAM on a 4 GB card.
- **The worker counts' thresholds.**

## Rules from MKW

These rules come from mkw-recomp. The code that keeps each one carries a `// doc:` comment pointing here, so
read the rule before you simplify that code.

1. **Cross-queue `nvnCommandBufferWaitEvent` is honoured.** The game's queues hand stages back and forth with events,
   and replaying them in arrival order on one Vulkan queue causes flashes. `submit_job` (`vk_replay.cpp`) replays each
   submission as far as its waits allow, keeping state per queue. A stopped queue's submits still do their memory work
   in submit order and run later, when what they wait on is signalled.
2. **Nothing the replay reads comes from live guest memory.** Games write per-frame data ahead of the GPU. Every read
   comes from submit-time captures, and pools up to `RX_VK_CAPTURE_POOL_MB` (64) are captured from their creation, not
   from their first GPU use (`vk_memory.cpp`). Check: `live reads` in the [memory check](#the-memory-check) stays near 0.
3. **Texture and sampler registrations are queued in order with the submits** (`register_texture_queued`), never
   applied out of band. Applied at once, a frame being replayed would sample the next frames' render targets, which
   have another size.
4. **GPU timestamps drive dynamic resolution.** Counter reports (`NOP_REPORT_COUNTER`, `vk_replay.cpp`) give the time
   since the frame's present, scaled by `RX_VK_TS_SCALE` (0.1), in the 19.2 MHz counter ticks the game reads. The game's
   resolution controller has to settle where the PC can actually keep up. If the controller read the replay's real
   clock, it would see the replay's lag instead of GPU time and drop to its floor. Check: the render size it picks over
   time.
5. **Clears after draws, and draws that sample a target their pass already wrote (or write a target an earlier draw of
   the pass sampled), get passes of their own** (`clear_after_draws`, `draw_hazards` in `vk_draw.cpp`). Within one pass
   the GPU orders attachment writes only with each other, not with texture reads. A draw that samples a target it
   writes itself stays in the pass.
6. **2D views of 3D textures need `VK_EXT_image_2d_view_of_3d`.** Without the extension, such a sample gets no view.
7. **The CPU saturates first.** The game's threads, the replay, captures and pipeline compiles share the cores, and
   extra helper threads have lowered fps before. Measure thread counts (`HOS_THREAD_TIMES`, `HOS_SAMPLE`); never raise
   them by default (`RX_VK_CAPTURE_THREADS`).

## Frame generation's presents

These rules apply to a fixed frame generation multiplier. Breaking any of them looks as if frame generation were off:
the FPS counter and the display thread's counts say the frames were made on time, but the screen shows the game's
frame rate. `tests/test_framegen_fixed_pace.py` runs the timing functions through a model of the display loop.

1. **Frame pacing is measured on the screen, not in the log.** The display thread's `shown on time` and `shown apart`
   counts measure its present calls, and a present can still wait for the GPU after the call. Use PresentMon's
   `DisplayedTime` (the share under 2 ms, p10 to p90). To find where a frame waited, compare `DisplayLatency` against
   `CPUBusy` and `GPULatency` + `GPUTime`. The method is in the
   [measure skill](../../../.claude/skills/measure/SKILL.md).
2. **A set is shown on the game's timeline, in every present mode** (`fixed_on_timeline`, `fixed_dues`, `pace_lead`
   in `vk_framegen.cpp`), whatever the Frame pacing setting says.
   - Under immediate (V-Sync Off), a set presented as it arrives shows almost only the game's frame.
   - Spacing a set's frames evenly makes the motion stutter as much as the game's frame times vary.
   - Under FIFO, a frame goes at its time but no sooner than a refresh after the frame before (`fifo_slot`).
   - `RX_VK_FG_TIMELINE=0` turns this off for an A/B.
3. **The GPU's delay is fed back only from sets taken as they came** (`pace_delay`, and `as_came` in `display_main`).
   A set that was late for another reason (no free swapchain image, the display thread busy) would raise the delay by
   its own lateness. That pushes the next set's copies later still, and at 4x the delay grows to a whole game frame.
4. **A set presented ahead needs a frame slot for every frame of both sets in flight, plus two sets' spare swapchain
   images** (`present_slots_for` in `vk_replay.cpp`; `create_swapchain` in `vk_main.cpp`; `present_ahead_wanted`).
   - Each present waits for the copy last made in its slot. With fewer slots, a set's copies wait behind each other, or
     behind the shown set's copies and all the game work queued before them.
   - Under FIFO, a set too big for the chain to hold, or a display whose refresh is unknown, gets one set's spare images
     and frame slots, not two: the frames then go out as they come, and two sets would only deepen FIFO's queue.
   - The slot count is `dev.swap_slots`, at most `kPresentSlotsMax` (8). `RX_VK_FG_TIMELINE=0` keeps 3 slots.
   - An app may hold only imageCount - minImageCount acquired images, so the next set's copies go out as images come
     free (`copy_up_to`), never all-or-nothing.
   - Whatever a copy reads must live through `kPresentSlotsMax` presents after it: the overlays' staging buffers and
     old textures (`kFramesLater` in `vk_imgui.cpp`), and Dear ImGui's vertex buffers (`ImageCount`).
5. **A present waits on the queue it is made on.** On the replay's graphics queue it waits behind the game's next
   frame. A compute family's queue runs beside it and gives far more even frames (`RX_VK_PRESENT_QUEUE`,
   `create_device`). It is **off by default on every PC**, because with frame generation it lost the device on
   an RTX 5080 and gave an RTX 4090 a black screen. The cause has not been found.
6. **Under FIFO the made frames do not queue** (`fifo_catch_up` and `fifo_pick` in `vk_framegen.cpp`;
   `fifo_min_interval_us` in `vk_reflex.cpp`). FIFO shows one frame per refresh. Once the game's rate times the
   multiplier passes the refresh, the sets would queue, hold the game back and show each game frame later and later.
   - FIFO's catch-up keeps the most frames of a set that still let its game frame (its last) appear within a refresh
     of its time. The frames left out are spread evenly over the set (6x with 3 shown: the 2nd, 4th and 6th), and their
     copies are never made.
   - At most all made frames but one are left out, so 2x keeps its made frame.
   - The GPU's delay is still fed back against the set's first frame.
   - `RX_VK_FG_FIFO_CAP=1` (off) uses Reflex to cap the game at the multiplier's share of refresh − refresh²/3600.
     This suits G-SYNC and FreeSync displays only: on a fixed-refresh display it leaves refreshes without a new frame.

## Rules for resources and presentation

Each line below is enforced by a game-free check under `tests/` ([run the checks](../developing.md#run-the-checks)).

- **CPU reads of GPU-written mapped memory** take three steps: a copy-to-host-read barrier
  (`capture_host_read_barrier`), a wait on the owning fence or timeline value, and `invalidate_mapped` before the read.
  This covers screenshots, frame dumps and frame-log slots.
- **CPU writes to mapped memory are flushed before GPU use:** texture staging slices (aligned to
  `nonCoherentAtomSize`), UI texture uploads, and each recording's streams. Mapped memory need not be coherent.
- **Per-frame constants live in the recording's upload stream** (FSR's included), never in a ring sized by CPU frames.
- **Release on the GPU timeline, not by present count.** Anything retired waits for `vk_retirement_value()`. This
  covers FSR images from an old size and retired samplers.
- **A failed creation is never cached as a handle.** Samplers, image views and texel buffer views retry, at most once
  per present (or texture frame) per key. An object is published only when it is complete: frame generation's
  pipelines and images, recording streams and descriptor pools, and imports (`vkBindBufferMemory` is checked).
- **Samplers stay under `maxSamplerAllocationCount`.** One sampler is kept per distinct create info, and from 3/4 of
  the room the least recently used one is retired (`sampler_room` in `vk_draw.cpp`). `bind_descriptors` refuses a
  draw with a failed sampler and never substitutes another filter.
- **Texel buffer views** are keyed by the imported `VkBuffer`, not by guest address, and are released before their
  buffer (`destroy_import_buffer`).
- **`VK_ERROR_DEVICE_LOST` is terminal everywhere,** presentation included. `device_lost()` writes its report, then
  `replay_fatal()` flushes the log and exits.
- **A failed swapchain replacement still retires the old chain.** It is dropped, and the next present recreates the
  chain before acquiring. Reflex checks the swapchain generation before it marks a frame.
- **Files are written to a temporary and replaced atomically:** PNGs and the pipeline caches. The pipeline caches are
  read and written through file mappings, never a cache-sized buffer.
- **Presentation geometry** lives in `vk_present_rect.h`. A crop is clipped by `present_source_rect`, and an empty
  crop gets a black clear. The host's aspect describes the picture after the crop.
- **Temporal history is reset in the same frame when camera reprojection fails.** This applies to every upscaler path
  and to frame interpolation.
- **Float colour outputs are kept finite** (`GuardFragmentOutputs`, `RX_VK_NAN_GUARD`). A single NaN spreads through
  the bloom to the whole picture.
- **Fog and exposure come from the game's own values.** No Longshot factor scales them.
- **A program the driver's compiler faulted on is never sent to that driver again**, in this run or later ones
  (`gpu/vk/driver_faults.h`, `RX_VK_DRIVER_FAULTS`).
- **The renderer's own compute pipelines are asked again without the optimizer** when the driver refuses the optimized
  build (`extern_guarded_compute`; `texture_compute_pipeline` for the texture pipelines and the upscale helpers, through
  the pipeline cache). Intel's Windows driver on the Arc A-series answered `VK_ERROR_UNKNOWN` for optimized builds it made
  without the optimizer, and the GPU ASTC decoder was lost to it: every ASTC texture decoded on the CPU (#1874).
- **Render conditions read reports from earlier in the same stream**, so they cannot be resolved at record time.
- **Mesh compute fallback pipelines** use a static vertex stride. Binding one invalidates dynamic strides, so the draw
  path drops both vertex-bind skip caches at that bind.

## Mod UI in the renderer

Script mods describe their UI as trees the host keeps (`host/modapi/ui.c`); the renderer lays them out and draws them
(`gpu/vk/vk_modui.cpp`, `gpu/vk/modui_layout.cpp`). The channel, its caps and its elements are
[modding/ui-channel.md](../../../assets/modding/docs/ui-channel.md). These rules keep the two threads apart and the game untouched when no mod has a UI.
`tests/test_modui.py` checks them in the source and runs the host's side; `tests/test_modui_layout.py` runs the layout.

1. **The renderer reads one immutable snapshot, never a tree being edited.** The host builds a snapshot of every mounted
   tree, composed across mods, at the end of the acquire phase on the game's main thread, into one block it never
   changes, and publishes it with an atomic exchange (`modui_frame_end`). The renderer takes it once a present on the
   thread that presents (`MkwVkHost.ui_snapshot`, `modui_tick`) and reads it until its next call; the call that returns a
   newer one hands the older back on a lock-free stack, and the host frees it at its next build. No lock is shared
   between the two (the events coming back take a short spin lock of their own, `modui_host_post`), and no pointer into a
   snapshot is kept past the next call.
   The Mods tab is read the same way (`MkwVkHost` version 46): `host/mods.c` copies the whole Mods page (each mod's row,
   texts, page, settings and permissions, every string, with the restart question's answer and the permission prompt
   waiting) into one snapshot on the main thread, at a step of the acquire phase of its own (order 120, at every start:
   with no script mod, and at a Safe start, the runtime adds none), after an edit, a change of the list, of that answer
   or of the prompt, and every quarter second while the renderer reads its rows; the renderer takes it as the frame
   begins (`mods_snapshot`, `gpu/vk/mods_view.cpp`, before `menu_tick`) and answers the tab's calls from it alone. The game's
   thread rewrites its live rows on a reload, so an edit names its mod by the row's id (`mod_edit_id`, a setting by its
   id, a permission by its name), and the main thread finds it again and makes it, in order
   (`tests/test_mods_menu_race.py`, `tests/test_mods_tab_edits.py`).
2. **Nothing without a mod UI.** With no mod that has mounted anything there is no snapshot: `ui_snapshot` is one relaxed
   load that returns NULL, `modui_tick` returns after it, `modui_shown` is a pointer check, and the menu's record makes no
   ImGui frame for it (`menu_record`). Nothing in `host/modapi/ui.c` is allocated before a mod's first commit (gate 5,
   [parity-gates.md](parity-gates.md)).
3. **A focused mod window holds the game's input back as the menu does, and the menu stays on top; only the player (a
   click) or the mod's own `focus: true` gives a window the focus.** Its keys are taken from the window's queue before
   the menu reads them (`modui_tick` runs first in `menu_tick`; `MkwVkHost.take_key_press` on Windows and on Linux,
   whose SDL window notes a key going down in `keys_update`), so Esc closes the window instead of opening the menu. One
   place closes a window with the input (`modui::window_step`): Back (Esc, B, a right click) or a key its mod binds
   (`menu_mod_keys`), after what is open inside it (a field typed into, a Keybind waiting), and the mod hears `close` as
   a notice it cannot refuse; the
   game sees option 1 set (`MkwVkRenderer.option`) and the mouse is let go (`WM_APP + 8`, told by `menu_tick` alone for
   the menu and the windows). An open window without the focus takes nothing: the game keeps its input, and the window's
   thread hands the renderer only the clicks on the windows' places (`MKWVK_UI_RECT_MSG`). F1, Insert and the controller's
   menu button still open the menu, which then has every input, and draws over the mods' HUD and windows.
4. **The renderer never changes a mod's value.** A press, a step of a Choice or a Slider, a Toggle flipped is an event
   (`MkwVkHost.ui_post`) for the mod's next frame; the value shown is the mod's until it sends another. A text field's
   text while it is typed into is one exception (shown at once, sent as change events), a window's place and size while
   the player drags or resizes it another (the renderer's until the mod gives other props; `move` and `resize` tell the
   mod when the drag ends), and a window the player closes is hidden by the renderer at once and by the host when its
   event arrives, whatever the mod does (its `close` is a notice). A Canvas hears the pointer only in the window with the
   input, its moves capped at 30 a second (`kPointerEvery`) and coalesced by the host to one a frame.
5. **The World roots' depth test never waits, and costs nothing without a World root.** The thread that presents publishes
   the World roots it draws (`modui_tick`, `world_depth_publish`). At the frame's gameplay upscale, where the scene's
   depth is whole (`vk_draw.cpp` `world_depth_at`, before any upscaler takes the dispatch; `vk_temporal.cpp`
   `temporal_world_depth`, with the camera `temporal_note_scene_draw` took, engine or not), the recording copies five
   depth texels around each root's point into a small mapped buffer (`vk_world_depth.cpp`). A later present reads that
   copy only once `vk_timeline_completed()` has passed the recording's value. If every copy is still in flight, the
   frame goes untested: no fence or timeline wait is added anywhere. Each tap's depth goes back to a distance through the
   scene's own projection (`world_depth.h`; `fsr3_math.h`'s model), and the result reaches the host as
   `MKWVK_UI_EVENT_OCCLUDED` for its `mods: world:` line. With no World root that asks, each place that would test is one
   relaxed load (`world_depth_wanted`). `tests/test_world_depth.py` checks this. A root of `occlude="depth"` drawn in the
   scene is not tested here: the world layer tests each of its pixels ([the world layer](#the-world-layer), rule 7).
6. **A mod's pictures and drawing are data the snapshot holds, never work of the render thread's.** A mod's PNG is read and
   decoded by the host on a thread of its own and capped (`host/modapi/ui_images.c`); a Canvas's draw list is checked and
   made one block by the host (`host/modapi/ui.c` `op_draw`). Both are held by each snapshot that lists them, so the
   renderer reads them as it reads the rest of its snapshot. It copies an image into a texture once, by the image's id,
   through Dear ImGui's own texture path (`gpu/vk/vk_imgui.cpp` `user_texture`, uploaded on the present's command buffer),
   gives it back when no snapshot names the image, and draws a canvas's commands into the draw list of the frame, cut to
   its box (`gpu/vk/vk_modui.cpp` `draw_canvas`). With no mod image there is no decoding thread.

## Texture packs replace at upload

How a texture pack's image takes a game texture's place (the Modding API spec's 6.3, spike S5; a pack's author reads
[assets/modding/docs/textures.md](../../../assets/modding/docs/textures.md)). The rules live in `gpu/vk/texture_pack.h` (no Vulkan, tested by
`tests/test_texture_pack.py`); `gpu/vk/vk_texture.cpp`'s `pack_*` functions and `host/texture_packs.c` follow them.

1. **A texture is known by its bytes, never by its address.** The renderer's texture is a GPU address and a descriptor, and
   the game moves its textures (`host/oot_tex_compact.h`), so nothing else names it. A local index lists every BRTI of the
   player's own `**/*.bntx.zs` (file, name, format, size, data offset), made from each file's header alone (its first 16 KB,
   more for an archive of many textures) and only when a pack is on: `host/texture_packs.c` makes it at the first start with
   one, and again when a RomFS folder's time changed; `nx2/texture_index.py --list` makes the same file for a pack's author.
   The game's build makes none, so a player's build is not longer for it. For each texture a pack replaces, the host takes its
   data's size, signature and full hash from the file the game is served (cached in `modcache/texture_hashes.txt`). The
   index is made from the game: it stays in `modcache/`.
2. **Two stages, and the second only on a candidate.** At a texture's first whole upload, for each replaced size equal to the
   storage's or up to `kSlack` (256 KB) below it, the shape-free `texture_ahead::signature` (eight runs of 64 bytes, read where
   they are); only when one matches, the full XXH64 over that size as `astc_reuse::Hasher` makes it. An ASTC texture's
   `blocks_hash`, made at every first whole upload already (0.08 ms/MB), is that hash when the sizes are equal. Other formats
   are hashed only while a pack is on.
3. **The override is a separate image, for sampling only.** The game's image is uploaded as always; the pack's image (any
   size, its own full chain of levels made by blits, RGBA8 viewed as UNORM or sRGB as the game's view is) is used by
   `texture_view(..., ViewUse::Sample)` for a view of the whole texture (every level from the first, one 2D layer) in a
   normalized format of up to 10 bits a channel (the 8-bit ones, the 5-6-5, 5-5-5-1, 4-4-4-4 and 10-10-10-2 packings, BC1 to
   BC5 and BC7, ASTC). Its swizzle is the game's from the descriptor and the view, before what the game's own image needs for
   its storage (the 5-5-5 formats' R and B swap): the pack's image is plain RGBA. A channel the game's format lacks reads as
   it would there (G and B zero, A one: an R8 or BC4 texture's replacement gives red alone). Copies, render passes, storage
   views and views of some levels keep the game's image, so the game's content is never lost and nothing the game reads back
   changes. A shader's texel fetch through a sampled view cannot be told from a sample there: it reads the pack's image at
   the game's coordinates (a limit; textures loaded from `.bntx` files are sampled).
4. **The override follows the texture's bytes.** `texture_written` (the GPU rendered, copied or stored into it) takes it
   away. An upload after the first (the CPU wrote the storage, a page it shares was written, a parallel segment uploads it
   again, the game made a texture again in storage it used before) looks the texture up again: the override stays with the
   same bytes, goes with others, and comes with another replaced texture's. When it comes or goes the draws' resolved views go
   stale by `texture_pack_generation`, which only `texture_view_of`'s cache checks: not `destroy_gen`, which the upscalers read
   as a texture gone. A view still resolved to an image let go would sample freed memory.
5. **The game's thread never waits for a pack, and a pack's images are in the budget.** Images are decoded by the host on the
   renderer's `lsmod-texdec` thread (a PNG, size capped: `host/png_decode.c`); until one is ready its textures sample their
   own image (a KTX2 file, uncompressed 8-bit, is read the same way: `host/ktx2_decode.c`). At most `kPackFrameBytes` (64 MB) of them go to the GPU a frame, the rest the next. One image serves every
   texture with those bytes; while held its bytes count in the texture cache's (`total_bytes`), and the ones no texture uses
   are kept up to `kPackKeep` (512 MB), then let go oldest first, once the GPU is done with them. In a parallel replay an
   image is sampled only by the segment whose uploads filled it and later ones.
6. **No pack, nothing runs.** `pack_on()` asks the host once (`MkwVkHost` version 45); with no replacement nothing is hashed
   beyond what the ASTC reuse does, no thread is made, and the host reads neither the index nor a game file.
7. **Unverified (S5): the uploaded storage is the BRTI's data byte for byte**, including the padding of its levels
   (`host/nvn_layout.c`'s L.size equals the BRTI's image size for the five textures checked by hand). The check is one game
   run, twice: `RX_VK_LOG_TEX_HASH=1` in one area (each first whole upload's L.size, full hash and signature; with a pack on,
   also over the replaced sizes the slack reaches), written to `logs/longshot_texture_hashes.txt`, never to the log (the
   lines are hashes of the game's data, and the log goes into crash reports and the Bug report); copy that file aside after
   each run, then `python -I nx2/texture_index.py --check-log <file 1> <file 2> --index <game folder> --romfs <romfs>`. It reports how many uploads the files' data knows by signature (how many through the
   slack), how many of those have the file's full hash, and how many hashes the two runs share.

## Screen effects

Script mods' own fragment shaders over the picture (`longshot/gfx`, the Modding API spec's 10.3; an author reads
[assets/modding/docs/gfx.md](../../../assets/modding/docs/gfx.md)). The template is `gpu/vk/fx_spirv.h` (plain C, no Vulkan), the host's list
`host/modapi/gfx.c`, the renderer's passes `gpu/vk/vk_effects.cpp`; `tests/test_gfx_effects.py` checks them.

1. **No effect, nothing runs.** The host's `fx_generation` (MkwVkHost version 45) is 0 until a mod makes an effect, and
   `fx_poll` (once a present, beside `temporal_idle`) returns on it. The dispatch path asks `fx_any()`, one relaxed load,
   before it looks for the upscale's picture or input; `upscale_picture` is looked for only with FSR 3.1 interpolation or an
   effect on. `RX_VK_FX=0` keeps every effect off for an A/B.
2. **Nothing but checked SPIR-V reaches a driver.** The host checks a shader against the template when the mod makes the
   effect (so the mod gets the reason), and the renderer checks the same words again before `vkCreateShaderModule`. The
   template allows one fragment entry point, the picture at set 0 binding 0, uv at location 0, one vec4 output, a push
   constant block of float vectors (the params, read by name from the module), and nothing else: no buffer, storage image,
   specialization constant, discard, atomic, barrier or pointer cast; every loop a counted one (constant start, bound and
   step, the counter left alone by the body), at most 1,024 turns through loops inside each other and calls; back edges only
   from a loop's continue block; no recursion. The renderer never compiles GLSL: `longshot-mod shaders` does, with the
   pinned glslang, and `-g` keeps the source, which the host compares with the mod's `.glsl`.
3. **The points are the gameplay upscale's.** Before it: the network's input (`fx_run(..., MKWVK_FX_BEFORE_UPSCALE)` ahead of
   every stand-in in the dispatch path), square-root encoded, decoded for the shader and encoded again. After it:
   `upscale_written`, on every path that writes the picture (FSR 3.1's, the temporal chain's, the TAAU stand-in's, the
   network's own dispatch, the upscale stub's), **before** `framegen_hud_before`, so frame generation's HUD-less copy and its
   made frames carry the effect. `beforeHud` is the same moment in OoT (its HUD is drawn right after the upscale), after the
   `afterUpscale` effects. The input is not written where the network reads it in another format than the image's (the
   fixed shares' RGB9E5 bits in a B10G11R11 image) or on the stub's path: the effect is told `unsupported`.
4. **The passes are the renderer's own images, the game's picture written once.** `fx_load.comp` copies the picture into an
   RGBA16F image of the effects' own (one pair per size: render, output), each effect draws one full-screen triangle from
   one into the other (dynamic rendering, push descriptors, the params as push constants), and `fx_store.comp` writes the
   last back in the picture's format, finite and not below 0 (the float outputs rule above). Full barriers around them,
   `texture_written` after, and the draw path's binds made again (`bound().reset()`, `descriptors_disturbed`).
5. **GPU time is measured and capped.** Two timestamps around each effect's pass, read back at the present without waiting
   (a ring of 4 a effect); over `MKWVK_FX_BUDGET_US` (2 ms, `RX_VK_FX_BUDGET_US`) averaged over 8 frames, or 8 times it in
   one frame, the effect is stopped for the session and the host told why (`fx_note`, which the mod reads with `info()`).
   Its pipeline is let go on the GPU timeline, as everything retired is.

## Render-target recipes

A mod with `gfx.textures` may size some of the game's render targets with a `recipe.json`, and ask for an upscale of its textures
([assets/modding/docs/textures.md](../../../assets/modding/docs/textures.md#recipes)); `host/modapi/recipes.c` reads it at the mods' start, the
renderer asks `gfx_recipe` (MkwVkHost version 45).

1. **Only the renderer's own list.** `gpu/vk/mod_gfx.h` lists the scalable targets and their sizes; each is a target the
   renderer or the host already sizes for a setting, and a recipe picks one of those sizes (the largest not over the scale
   asked). `sunShadow` is the Shadow resolution row's sizes (host/oot_shadow.c: the game's own 1600, 2200, 3072). Adding
   a target means one more setting that sizes it through code already proven, never a new size the game's code was not
   run with.
2. **The player's setting wins.** `menu_shadow_res` takes the recipe only where the row is Auto.
3. **No recipe, nothing read**: one file looked for in each `gfx.textures` mod's folder at the start.
4. **An upscale recipe runs no model in the game.** Its `upscale` part ([textures.md](../../../assets/modding/docs/textures.md#upscale-recipes))
   is checked by `recipes.c` (a `https` address, a SHA-256, a weight-only format: ONNX or safetensors; a scale of 2 to 4;
   name patterns) and becomes a job number made from the whole recipe. `host/texture_packs.c` (after the recipes: `host/mods.c`)
   writes the launcher's runner its job, `modcache/upscale/<owner>__<name>/<job>/job.json`, the textures the patterns name in
   the player's index, and, once the runner's `done.json` says that job, walks the job's `textures/` as the mod's pack before
   the mod's own `textures/` (authored images win). What the runner makes is made from the game: it stays in `modcache/`.
   The game fetches nothing for a recipe and starts no runner.
5. **The runner reads the game's own pictures, which the game writes off its start.** For a job not done, the start only
   collects the textures (`upscale_collect`: plain 2D, made at most 8192 a side, 2^28 input pixels a job); a thread of their
   own (`upscale_main`, below normal priority) reads level 0 of each from the file the game is served for it
   (`hos_romfs_resolve`: a mod's file in the game's place is what is upscaled), has the renderer decode it on that thread, and
   writes `in/<file>/<name>.png` (RGBA, miniz's `tdefl`), then `job.json` last, each texture with its `"in"`. The decoder is
   `gpu/vk/texture_decode.cpp`'s `mkwvk_texture_decode`, an export looked up by name as `mkwvk_close_asked` is
   (`rx_texture_decoder`, as soon as `rx_start` loaded the module, before its start): suyu's unswizzle (the Switch 2's GOB)
   and CPU ASTC decoder, the renderer's own, and bcdec (`third_party/bcdec`) for BC1 to BC5 and BC7; plain R8, R8G8, RGBA8
   and BGRA8. Values as stored (no sRGB conversion), one channel as grey, two as red and green. A format it does not take
   (float, signed, 16-bit) is left out of the job, which the runner takes whole only when every texture has its picture.
   `in/sources.txt` holds each picture's served file (path, size, time): a later start makes only what changed, and none
   without a recipe whose job is not done (gate 5). With no decoder (the renderer did not load) no job is written.
   `tests/test_texture_decode.py` (the decoder, on block-linear textures made in the test), `tests/test_texture_packs_host.py`
   (the job).

## The world layer

What script mods draw inside the 3D scene (`gfx.world` of `longshot/gfx`, the Modding API spec's 10.1; an author reads
[assets/modding/docs/world.md](../../../assets/modding/docs/world.md)). The host keeps the shapes (`host/modapi/gfx_world.c`), the list's layout is
`gpu/vk/mod_world.h`, the renderer's pass `gpu/vk/vk_world_layer.cpp` with its math in `gpu/vk/world_layer.h` and its
shaders `shaders/world.vert`, `world.frag`; `tests/test_gfx_world.py` checks them. The same pass draws the UI's World roots
of `occlude="depth"` (rule 7).

1. **The renderer reads one immutable list, never shapes being changed.** At the end of the acquire phase, after the UI's
   (`modrt_world_frame_end` after `modui_frame_end`: the images' states settled), the host makes one block of every
   running mod's shapes as primitives (a box its 12 edges, a circle its 48, a shape that follows an actor at its position
   this frame) and publishes it, only when something changed, a shape follows an actor, or an image became ready. The
   thread that presents takes the newest once a present (`world_layer_poll`, beside `fx_poll`: `world_take`) and gives the
   one it held back; a list given back, or replaced while not held, is freed by the main thread at its next frame's end,
   which drops its images' references there (`ui_images.h`: the main thread's). The published pointer and the holds are
   under a short spin lock of the host's.
2. **Nothing without a shape.** Before any mod draws in the world `world_take` is one relaxed load that answers NULL,
   `world_layer_poll` returns on it, and the dispatch path asks `world_layer_any()`, one relaxed load, before it looks for
   the upscale's picture (`upscale_picture`, and the stub's path) or keeps the scene camera (`temporal_note_scene_draw`).
   An empty list (every shape released) leaves `world_layer_any()` false. `RX_VK_WORLD=0` draws nothing for an A/B (gate 5,
   [parity-gates.md](parity-gates.md)).
3. **Drawn on the gameplay upscale's picture, as part of the scene.** In `upscale_written`, on every path that writes the
   picture, before the screen effects after the upscale (so a grade applies to it) and frame generation's HUD-less copy
   (so made frames carry it), at the output's size (lines and letters stay sharp, and nothing is fed to a temporal
   upscaler without motion vectors). The camera is the scene's own (`temporal_world_scene`: the view-projection and
   projection `temporal_note_scene_draw` took this frame, kept in a copy of its own, `world_cam`: every upscaler takes the
   chain's camera as it draws, before the world layer runs), its jitter taken out in the vertex stage; the viewport is
   upside down as the game's own draws are.
4. **Each fragment is tested against the scene's depth, never waited for.** The fragment stage fetches the scene's depth
   texel under its pixel (the scene fills the picture) and turns it into a view distance through the scene's projection
   (`world_depth.h`'s model), compared with the fragment's own (its clip w) less a bias (`world_layer.h bias`: 5 cm and
   0.4%); `hide` discards it behind, `fade` keeps a third of its alpha, `none` never tests. The depth is the frame's own,
   whole at the upscale, in GENERAL as the renderer keeps every image; nothing is read back to the CPU.
5. **Data only reaches the GPU.** The quads (`world_layer.h build`: 80 bytes each, grouped by texture) are copied into the
   recording's stream (`stream_copy`, flushed with it) each frame the layer draws; a mod's image is uploaded once by its id
   through the stream (RGBA8 sRGB, sampled as linear colour; at most 32 MB a frame) and let go on the GPU timeline when no
   list names it; texts use the bundled Libertinus Sans Bold baked once by `stb_truetype` (Dear ImGui's copy, private to
   the file) into one R8 atlas, at the first list with a text. No shader of a mod's runs: the pipeline is the renderer's,
   one per picture format, blended where the format can be (`COLOR_ATTACHMENT_BLEND`, else not drawn, said once).
6. **Caps.** 2,000 shapes and 16,384 primitives a mod (the host's `LimitError`), 65,536 quads a frame for every mod
   together (the host's list and the renderer's build stop there), a text 128 bytes.
7. **World roots drawn in the scene (`occlude="depth"`) are the UI's drawing in the world layer's pass, never a wait.** The
   thread that presents lays such a root out as any World root and draws it with Dear ImGui into its cell of one atlas
   (`world_layer.h` `Atlas`: 2,048 x 1,024 texels of the overlays' own format, 64 cells, each kept while its root's size
   fits; `vk_world_layer.cpp` `world_labels_atlas` makes it at the first such root). Its list is drawn on the present's
   own command buffer, after the frame's textures are up and before the window's pass (`vk_imgui.cpp` `offscreen`: the
   atlas cleared whole, then the labels; the backend's vertex buffers doubled, as a frame draws twice), and the present
   publishes the labels with their points and sizes (`world_labels_publish`, under the layer's lock). The world layer
   draws each as a quad (`label_quad`: on its point, in pixels as high as the root is over the picture, or in metres),
   after the shapes, the nearest last, its texels unmultiplied, tested as rule 4 says with `hide`. The atlas is written and
   read on one queue only, each side after a full barrier: a recording after a present's submit reads that present's
   labels; a cell let go is taken again only `Atlas::kReuse` (8) presents later, so a recording that named it on its way
   to the queue reads nothing there rather than another label; labels are published only once the atlas has been drawn
   into once (its layout is never `UNDEFINED` when sampled). Nothing is read back. Without such a root no atlas exists,
   the labels' bit of `world_layer_any()` is clear (one relaxed load for both), and publishing none is one relaxed load;
   the atlas is let go 600 presents after the last root, destroyed in the poll past the timeline's value then. A root with
   no cell, an HDR window, a format without 8 bits a channel or `RX_VK_WORLD=0` draws it over the picture as `hide`.

## The process sandbox

The game confines itself while a script mod of the player's is on, or always with `HOS_SANDBOX=1` (spec 12.2; what and why:
[the sandbox](sandbox.md)). These rules keep it confined without stopping a start. `tests/test_sandbox_linux.py` and
`tests/test_broker_frame.py` hold them.

1. **Confine before the first thread** (`host/hos_main.c` main, `host/sandbox_linux.c` `hos_sandbox_start`). Landlock and
   seccomp bind the calling thread and what it starts later; a thread already running stays outside. So the sandbox comes
   after `longshot_env.txt` and the settings file are read and before SDL, the sound, Vulkan, the log's writer or anything
   else starts one. Landlock's TSYNC (ABI 8) and seccomp's TSYNC cover the others anyway, but nothing may rely on
   them. Anything moved ahead of it that starts a thread (the control bridge, Tracy) is outside on older kernels.
2. **The broker starts before the sandbox, and only it holds the network** (`hos_broker_launch` before `apply_landlock`).
   A process the confined game starts is confined too; a broker started later would have no network. A restart hands its
   channel down (`LONGSHOT_BROKER_FD`) rather than start another from inside. Adopting it never counts as confined:
   the new run is not confined a second time only when the kernel refuses it a network socket and a write of the
   trust file (the domain and the filter came through `execve`), and confines itself again otherwise
   (`confined_already`).
3. **The broker trusts its own reading, never a client's.** The crash report's address and the links it opens come from
   the game folder's `longshot_version.txt`, read by the broker before the game was confined, and from Longshot's own
   pages; a request names neither. A frame that breaks the framing
   loses its channel.
4. **What the game writes must be there before its rule.** Landlock's rules name what exists when they are made: the user
   folder's `save/`, `save-work/`, `temp/`, `cache/`, `nfc/` and `modstore/`, the game folder's own folders, `language.txt`, the
   settings, `mods.json` and the mods' items journal are made first, as the game would make them later anyway.
5. **Nothing a confined run writes may loosen the next run.** The game folder is read only but for its listed folders and
   files; `HOS_SANDBOX` comes from the real environment only, never `longshot_env.txt`; the launcher's own folder in the
   user folder is neither read nor written.
6. **A failure confines less, never stops the start** (`HOS_SANDBOX=strict` aside). A socket's right a kernel refuses on a
   file skips that socket alone; any other refused rule drops the whole Landlock part (a partial ruleset would deny what
   the missing rule should have allowed); a refused seccomp filter leaves the network open; all are logged. What stays open
   on the kernel's ABI is logged too.
7. **What the broker relays it reads whole first.** A net message and a D-Bus message from the game are
   parsed with every length checked against what came before anything is sent on; a broken one ends that channel or
   connection. The session bus's filter lets through a list of calls, each matched on its destination, path, interface,
   member and signature exactly, and answers anything else itself (`host/dbus_proxy.h`): a new call is a row there, never
   a wider match.

On Windows (`host/sandbox_windows.c`, `host/broker_windows.c`; `tests/test_sandbox_windows.py`) the same ends, kept another
way:

8. **Relaunch before anything starts a thread or opens the log** (Windows' `main` in `host/hos_main.c`, after
   `longshot_env.txt` and the settings file are chosen). The outer process becomes the broker and never runs the game:
   it must not have moved the log, started the crash window's helper, or loaded SDL or Vulkan.
9. **The container has no capability.** `PROC_THREAD_ATTRIBUTE_SECURITY_CAPABILITIES` with none: a capability is a way
   out (`internetClient` is the network), so adding one is a decision of the spec's, not a fix.
10. **Grants come from outside and are recorded.** Only the outer process sets an ACL, before the game starts; every ACE it
    adds goes to the user folder's `sandbox_grants.txt` (which the container cannot write), so `--sandbox-revoke` can
    take them back. Nothing at or above the player's own folders, and nothing on a share (`sbxw_add`).
11. **The broker serves its own game only.** The pipe's DACL names the container's SID alone (no
    `FILE_CREATE_PIPE_INSTANCE`, so the game cannot stand in for the broker), its first instance is made with
    `FILE_FLAG_FIRST_PIPE_INSTANCE`, and each client is checked to be in the job and the container. The broker
    impersonates a client only to open the crash report it names, and reverts at once.
12. **The game is in the job before it runs** (started suspended, assigned, then resumed), so a restart and the crash
    window are in it too, and the broker ends when the job is empty.

## The Insert menu

Every row of the Insert (F1) menu belongs to a feature module: one feature's rows in a file of `gpu/vk/menu/`, with the
code that is theirs (state, texts, hints, actions), placed by the module itself. `gpu/vk/menu_model.h` is the model (no
ImGui or Vulkan in it), `gpu/vk/menu_module.h` what a module includes, and `vk_menu.cpp` draws what the model builds. The
build compiles every `gpu/vk/menu/*.cpp`, so a new feature is a new file. A section and its rows (`gpu/vk/menu/hdr.cpp`):

```cpp
MENU_MODULE(hdr) {
    menu::tab("graphics")
        .heading("hdr", "HDR", menu::after("screen"))
        .row({.key = "hdr", .label = "HDR", .help = "...", .value = &opts.hdr, .lo = 0, .hi = 2, .preset_exempt = true,
              .text = [](int v) { return std::string(tx_hdr(v)); }, .hint = hdr_sdr_hint});
}
```

- **Its key is its line** in `longshot_options.ini` and its name over the control bridge. Every saved key is in FROZEN in
  `tests/test_menu_ini_keys.py`: a new row's key goes there, and a row renamed or moved keeps its key, or players lose
  that setting.
- **Its texts are the translations' keys**: a row moved keeps its label, help and choices to the character.
- **Where it goes**: `after(key)` / `before(key)` beside a row, `first()`, `last()`, `order(n)`, `at(n)` within its
  section; a section (`heading(id, label, place)`) is placed among its tab's the same way. The tabs are `graphics`,
  `audio`, `gameplay`, `controls`, `nfc`, `mods`, `debug` and the pages `motion`, `fps_details`, `recordings`, `controls_page`. The
  order is worked out once, whatever order the modules register in.
- **Kinds**: Choice, Toggle, Slider, headings, Action (a button: `on_activate`, `verb`, `confirm`) and Page (`opens`).
- **Hooks** instead of checks by label elsewhere: `shown`, `locked`, `text`, `hint`, `step_fn`, `on_change`,
  `on_activate`, `restart_value`, `stops_at_ends`, `restart`, `preset_exempt`.
- **What needs the renderer is fenced**: the checks compile every module with `MENU_LAYOUT_ONLY`, without Vulkan. Such
  code goes under `#ifndef MENU_LAYOUT_ONLY` and its hooks are `MENU_HOOK(...)`. What a module asks of the renderer is
  declared in `menu_module.h`'s "what modules ask the renderer" section.
- **Room for 256** module rows and headings (`kModuleRowsMax`, `tests/test_menu_module_slots.py`).

`vk_menu.cpp`'s own table keeps only the core's three section headings (`resolution`, `screen`, `developer`) and the
custom rows it still draws itself (Custom output size's text field, the Controls row's bindings grid, the Debug tools'
panel: `Custom` items in the model, `bespoke_row`); the Mods tab's pages (the list, a mod's page, its Permissions) are
drawn by `draw_mods` from the host's functions, not the model ([the Mods tab](mods.md#the-mods-tab)). Checks:
`tests/test_menu_modules.py` builds every module (no game) and fails on a missing anchor, a cycle or a doubled key; a
check that reads rows uses `tests/menu_model_fixture.py` (`menu_text()`, `built_menu()`), and
`tests/test_settings_table.py` compares the menu as built with the settings table in
[graphics and controls](../../user/graphics-and-controls.md).

## Tools

| Tool | Use |
|---|---|
| `scripts/memtour.py` | Drives a game through areas and writes the `vk: budget:` figures to `mem.csv`, one column per pool |
| `scripts/perf.py chain` | Walks each frame back from its present in a `HOS_CHAIN` recording |
| PresentMon | Frame generation's pacing on screen ([rule 1](#frame-generations-presents)) |
