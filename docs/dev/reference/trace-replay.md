# One frame recorded and played with no game

A trace is one frame of what the game asks of the renderer, in a file: every call the host makes to it between two
presents, and the guest memory it reads. `longshot --play-trace` plays it to the renderer with no game running, so one
fixed frame can be drawn again and again: for pictures (`RX_VK_SHOTS`), under the validation layer
(`RX_VK_VALIDATION=1`), or to time the renderer alone.

**A trace is made from the game** (its textures, geometry and shader code are in it, and the pictures the game had
rendered into its render targets, which are game data just the same): it never leaves your PC
([CONTRIBUTING.md](../../../CONTRIBUTING.md#the-rule-with-no-exceptions)). Never attach, upload or send one; write it to a
folder of your own on a disk (a game folder's, or `work/`), not to `/tmp`.

**When to use it.** For a change to how a frame is drawn (the draw code, descriptors, programs and pipelines, pass
building, a removed switch), play a trace before and after instead of starting the game each time: a play needs no boot,
no save and no walk to the spot, and it draws the same frame every time, so two pictures can be compared pixel by pixel
and two timings are not a different camera or a different moment.

```
# once per build and scene: record (a game run; RX_VK_ASYNC=0 keeps the renderer on the game's thread while it records)
RX_VK_ASYNC=0 HOS_RX_TRACE=work/traces/kokiri.trace HOS_RX_TRACE_AT=12000 ./longshot
# as often as you like: play 30 rounds, a picture every 10th
RX_VK_SHOTS=work/traces/shots RX_VK_SHOT_EVERY=10 ./longshot --play-trace work/traces/kokiri.trace --frames 30
# the same, each round starting from what the round before left (what builds up over frames, over a still camera)
RX_VK_SHOTS=work/traces/shots RX_VK_SHOT_EVERY=10 ./longshot --play-trace work/traces/kokiri.trace --frames 30 --carry
```

Pick the present from a run's log: the renderer's `vk: N presents, ... a frame: D draws` lines say which presents are in
play (a loading screen runs at hundreds of presents a second with a handful of draws, so the number is larger than
the seconds suggest).

Record once with the base build, then play the same trace on each dev pack laid over that base. **A trace plays on any
build whose trace format, `MKWVK_API_VERSION` and layout digest match the recording's** (the digest,
`rx_trace_struct_check` in `host/rx_trace_format.h`, covers the NVN structs and op records the file stores); the build
that recorded it is told in the log and is not compared. A build that changed one of those is refused with both values
(`was recorded with other layouts ... digest A; this build B: record it again with this build`), and wants its own
recording. A change to the renderer that touches none of them (a decoder, a draw path, a shader) is played on the same
trace, which is what a before-and-after needs. Through the job queue like any run: `--mode shared` for pictures, `--mode
timing` for numbers.

To play one trace on two runtimes and compare them round by round, `scripts/trace_compare.py` does both runs through the
queue, takes a picture of every round, and prints the difference of each round (the mean absolute RGB difference, 0 to
1: 0.001 is about a quarter of a level on 8 bits) with a difference image, and exits 1 when a judged round is past
`--max`:

```
python -I scripts/trace_compare.py work/traces/kokiri.trace --a work/rt-base --b work/rt-pack --frames 12 --from-round 2 --max 0.001 --out work/traces/cmp
```

Its pictures hold the game's graphics: `--out` outside the repository or under `work/`.

**What a round starts from.** The snapshot is taken once the present `HOS_RX_TRACE_AT` named has been made, and holds
what the next frame starts from: guest memory, and every image whose content the GPU wrote (render targets, shadow maps,
the tables the game computes from the time of day, textures it drew once such as a button prompt), read back from the
renderer. By default **every round starts from the snapshot**: the player takes back what the frame's memory records
wrote, puts back and marks every other page of guest memory that the renderer wrote since (it keeps a copy of the
snapshot's pages: about 770 pages a round in Kokiri Forest, and a round costs a 3 GB compare) and has the renderer put the
images back before the round's first submit, so each round draws the recorded frame,
and a round of one build can be compared with the same round of another, pixel by pixel. That is the default because
it is what a before-and-after comparison wants: no round depends on how many came before it. With `--carry` only the
first round starts from the snapshot and each later one from what the round before left, as the game's frame N + 1
starts from frame N; use it to watch something that accumulates.

**Round 1 is a warm-up, by rule.** Rounds 2 and later came out equal to within 0.00001 (the mean absolute RGB difference,
0 to 1) in every play of the final build, of Kokiri Forest, the market and the AMD GPU, and in all but one of the earlier
plays made with the upload fix: the first play on a fresh runtime (a cold pipeline cache, 9,800 pipelines made during it)
drew rounds 2 and 3 with the whole frame 0.027 different from the rest, which no later play did. Round 1 differs from
them, by 0.0047 to 0.044 (0.00003 once), and the player says so at the start (`round 1 is the warm-up`): compare pictures from
round 2 (`scripts/trace_compare.py --from-round 2` is its default). What was found: every round draws the same 773 draws
with none left out, so it is not skipped draws; the player prints `play: round N: D draws, L left out, P pipelines made`
for every round to show it. The renderer deferred new ASTC textures to a later frame once a frame's uploads took 12 ms
(`RX_VK_UPLOAD_BUDGET_MS`; the log said `99 new ASTC textures left for a later frame`, then 88, 72 and 60 more in the
next rounds), which gave round 1 a difference of 0.044 and rounds 2 and 3 a smaller one; the player now sets that budget
to 0 unless the run sets it, which removed it from rounds 2 and 3 and lowered round 1 to 0.005 to 0.015. What is left in
round 1 is not explained: it did not depend on a warm pipeline cache, and making the renderer wait for pipelines and
programs (`RX_VK_SYNC_PIPELINES=1`, `RX_VK_SYNC_SHADERS=1`) did not remove it, so those are not the player's defaults.

**Against the live frame.** A round is meant to be the picture the game showed for that frame, and the player's last
lines say what stands in the way: `play: the first round: N images the GPU wrote put back (M MB), ... not, ... not in
the trace, ... of those used by the frame`. An image "not" put back (this run made that texture's image another way:
other settings than the recording's) or one "not in the trace" that the frame used (multisampled or sparse: not read
back) is a place the picture can differ. What a round does not have, whatever those lines say: the renderer's own
history that no texture of the game holds (a temporal upscaler's, frame generation's: compare with those off, or
expect the first rounds to differ), and the limits below. Two recordings are not comparable with each other: the game
has a time of day, so a frame recorded in another session has other light, another sky and other shadows.

**What has been checked** (RTX 4070 Ti, Linux, one frame each; HumanBean's Windows run of the first version, an RTX 4070
with 12 rounds, is credited in the pull request and was not repeated on this head). Kokiri Forest and Castle Town's
market (the `market` scene of `tools`' `gamerun`, the bridge's teleport 3) were each recorded and played 12 rounds: rounds
2 to 11 agree to within 0.00001 in every play; the played round against the live frame of the same present was 0.0001
to 0.0005 in the market and in the forest on the first recording (the live frames two presents either side of it,
which the game drew in other places, 0.001 to 0.007). On the AMD integrated GPU (`RX_VK_DEVICE=1`, RADV) the forest was
recorded and played: rounds 2 to 11 identical, played against live 0.0004. Under `RX_VK_VALIDATION=1` a play ran to its end
with two message kinds, ten of each: `VUID-RuntimeSpirv-MeshEXT-10883` (a mesh shader with a task payload and no task
shader) and `Undefined-Value-ShaderOutputNotConsumed-DynamicRendering` (a fragment output with no colour attachment): the
renderer's own, not the player's. Not covered: Intel; Windows on this head; any other scene; the render thread on. One
recording of the forest was 0.027 from its own plays on a frame the game drew right after the snapshot's stall: pick the
live frame by the picture, or two presents before.

**What it does not replace.** A play is a quick check, not the run in the game a pull request needs
(`--tested-in-game`). It does not exercise:

- how the game's thread, the render thread and the presenter pace each other: the player has no game thread and runs
  the renderer unthreaded, so a frame-pacing change shows nothing here;
- anything built over many frames in the renderer or the game's streaming: a temporal upscaler's history, frame
  generation, textures streaming in, an area loading, VRAM filling over a long session;
- the game reading results back and acting on them (exposure, culling): the trace holds what the recorded run read;
- another GPU, driver or OS: a trace cannot be sent anywhere, the Test Farm included.

| Switch | What it does |
|---|---|
| `HOS_RX_TRACE=<file>` with `HOS_RX_TRACE_AT=<n>` | Records the frame after the game's n-th present (counted from 1, as the host hands them to the renderer) into `<file>` (`host/rx_trace.c`): once that present is made, a snapshot of what a player needs to start from, then every call up to and with the next present. The game stops for the seconds the snapshot takes to write (several GB: every page of the memory pools that is not zero, and every image the GPU wrote, uncompressed). It needs the replay on the game's thread, `RX_VK_ASYNC=0`: with the render thread the renderer refuses to hand its images over, and no trace is written (the log says so). The log says `rx trace: snapshot at present ...` and then `rx trace: the frame after present <n> is written`. Both must be set; a path, so from the environment only, not `longshot_env.txt`. Unset, each call to the renderer tests one variable and nothing else |
| `longshot --play-trace <file> [--frames N] [--carry]` | Plays the trace N times (once by default) with no window, as `HOS_HEADLESS` renders, and ends (`host/rx_trace_play.c`). Every round starts from the snapshot; with `--carry` only the first does (above). Each round ends in a present, so `RX_VK_SHOTS=<dir>` with `RX_VK_SHOT_EVERY=1` writes a picture a round; a picture is read back at a later present, so ask for two or three rounds more than the pictures you want. The log's `play:` lines say what was played, and name guest memory the renderer read that the trace does not hold. The exit code is 0 when it played to the end |

What a trace holds, in the order it is written (`host/rx_trace_format.h` has the layout): a header (the format, the
build's version, a check of the structs' sizes, the guest window's address, the aspect ratio and depth mode the game
ran with); the images the GPU wrote (each as the renderer describes it, `MkwVkTraceImage` in `gpu/vk/vk_api.h`, and its
texels: every aspect, mip level and layer); the memory pools and the virtual pools' page tables; the pools' pages; the samplers and textures
registered, the textures and programs alive and the value of each event the game signalled, at the snapshot; then the frame's
calls, each after the guest pages written since the call before it and the programs outside the pools that its
command recordings bind. A submit carries the texture objects its recordings name (the host's own copies, whose
addresses mean nothing in another process).

Its limits, for now:

- **A trace plays on builds with the same layouts, on the same PC.** The command records hold the structs and host
  pointers into the guest window, and the pages hold what that run's GPU wrote into guest memory (exposure sums,
  culling counts, event values). The player refuses a trace whose format, renderer interface version, layout digest or
  guest window differs, and says both values. The settings are this PC's options file as it is when the trace plays,
  not as it was when it was recorded. A field that keeps its place and changes its meaning is not seen by the digest:
  whoever changes one bumps `RX_TRACE_VERSION`.
- **The renderer's own images are not in it**, only the game's textures: a temporal upscaler's history and frame
  generation's start empty. Multisampled and sparse images are not read back (the recording's log names them, and the
  player counts those the frame used).
- **The game's choices are recorded, not made again**: the render size, the scene's format, the shadow resolution, the
  field of view and the camera jitter are what the game submitted in that frame. Renderer-only settings can differ.
- **A round costs more than the frame did** (the images and 3 GB of pages are put back and compared): 255 to 450 ms in
  Kokiri Forest. Time the renderer with `--carry`, where nothing is put back after the first round.
- **Recording needs `RX_VK_ASYNC=0`** (the images are read from the replay on the game's thread); with the render thread
  on, the default, the recorder says so and records nothing. One frame only. Not recorded: the bytes the game reads back
  (`nvn_read_texels`, invalidates) and compares, so a wrong result the game reads back does not show in a picture.
- **Not recorded:** fence waits (`nvnSyncWait`), the window's resize, and the calls made before the snapshot other
  than those above. The snapshot's programs load as the player announces them, so the first rounds can leave draws
  out while they do (`vk: a frame: ... draws left out (not ready)`).
- **The renderer is not threaded while it plays** unless `RX_VK_ASYNC` or `RX_VK_RECORDER` is set: the player sets
  `RX_VK_ASYNC=0` and `RX_VK_RECORDER=off` (each stands over the Threaded rendering row for its half; the renderer's
  `vk: Threaded rendering:` line still says what the row alone would choose), so each call's work is done before the
  next call's memory goes in. Timing-dependent behaviour (pipelines still
  compiling when first drawn, background imports, memory pressure) is the playing run's own.
- **Recording races the renderer's own capture** on the game's other threads: a page can be in the trace one call
  later than the live frame saw it. That shows as a difference from the live frame, not as a trace that fails.

The format's game-free check is `python -I -B tests/test_rx_trace_format.py`.

## Measured: a played frame against the live one

A Kokiri Forest frame (RTX 3090, 1920x1080, no upscaler), recorded at present 12000 with a live picture taken five
presents before it:

- The snapshot held 223 images the GPU wrote (828 MB, read back in 0.6 s), 3,142 MB of guest pages and 12,472
  programs; the trace is 4.0 GB.
- The played frame is the live picture: the same light, the button prompt, the ground. Mean absolute difference 0.009
  (of 1), where two live sessions of one build differ by 0.007 to 0.018. Before the images were in the trace the played
  frame was dusk-dark and had no prompt.
- **The rounds converge; they are not yet the same from the first.** Round 2 differs from round 7 by 0.031, round 3 by
  0.007, round 6 by 0.0004. Something a round writes is still carried into the next (the playing renderer's own
  write-backs into guest memory are not rewound: the exposure the game reads is the likely one). Compare pictures from
  round 6 on.
- A round took 754 ms, most of it putting the 828 MB back. `--carry` plays without that, for timing.

Next steps, not done here, with what they would cost: **recording with the render thread on** (the default): the renderer
applies calls in its job queue's order, not the order they reach `host/rx_backend.c` (a present waits for the main thread's
event signal), so each job needs a sequence number handed to the recorder by one new `MkwVkHost` callback, and the images
must be read from the render thread; a medium change in `gpu/vk/vk_replay.cpp`, `host/rx_trace.c` and an API bump.
**More than one frame**: a frame is 4 to 5 GB uncompressed (3 to 4 GB of pool pages, 0.7 to 0.9 GB of images, 40 to 80 MB
of calls), so a second of play at 60 frames is far past a disk unless pages are stored once by content and compressed:
a large change to the format. **Recording the bytes the game reads back** (`nvn_read_texels`, invalidates, `wait_writebacks_reading`) and
comparing them in play, so a change that gets a read-back wrong shows without a picture: medium, and what the memory-sync
work needs of a trace.
