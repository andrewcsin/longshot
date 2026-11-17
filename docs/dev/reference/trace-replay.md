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

Record once with the base build, then play the same trace with each dev pack laid over that base: a pack that changes
the structs the records hold is refused, and wants its own recording. Through the job queue like any run: `--mode
shared` for pictures, `--mode timing` for numbers.

**What a round starts from.** The snapshot is taken once the present `HOS_RX_TRACE_AT` named has been made, and holds
what the next frame starts from: guest memory, and every image whose content the GPU wrote (render targets, shadow maps,
the tables the game computes from the time of day, textures it drew once such as a button prompt), read back from the
renderer. By default **every round starts from the snapshot**: the player takes back what the frame's memory records
wrote and has the renderer put the images back before the round's first submit, so each round draws the recorded frame,
and a round of one build can be compared with the same round of another, pixel by pixel. That is the default because
it is what a before-and-after comparison wants: no round depends on how many came before it. With `--carry` only the
first round starts from the snapshot and each later one from what the round before left, as the game's frame N + 1
starts from frame N; use it to watch something that accumulates.

**Against the live frame.** A round is meant to be the picture the game showed for that frame, and the player's last
lines say what stands in the way: `play: the first round: N images the GPU wrote put back (M MB), ... not, ... not in
the trace, ... of those used by the frame`. An image "not" put back (this run made that texture's image another way:
other settings than the recording's) or one "not in the trace" that the frame used (multisampled or sparse: not read
back) is a place the picture can differ. What a round does not have, whatever those lines say: the renderer's own
history that no texture of the game holds (a temporal upscaler's, frame generation's: compare with those off, or
expect the first rounds to differ), and the limits below. Two recordings are not comparable with each other: the game
has a time of day, so a frame recorded in another session has other light, another sky and other shadows.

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

- **The build that recorded it plays it, on the same PC.** The command records hold the build's structs and host
  pointers into the guest window, and the pages hold what that run's GPU wrote into guest memory (exposure sums,
  culling counts, event values). The player refuses a trace of another build and says which it was. The settings are
  this PC's options file as it is when the trace plays, not as it was when it was recorded.
- **The renderer's own images are not in it**, only the game's textures: a temporal upscaler's history and frame
  generation's start empty. Multisampled and sparse images are not read back (the recording's log names them, and the
  player counts those the frame used).
- **The game's choices are recorded, not made again**: the render size, the scene's format, the shadow resolution, the
  field of view and the camera jitter are what the game submitted in that frame. Renderer-only settings can differ.
- **What the playing renderer itself writes into guest memory** outside the frame's memory records (its write-backs
  of a round) is not taken back between rounds; texture creations and registrations the frame made are made again each
  round. Putting the images back each round copies all of them (hundreds of MB): a round takes longer than the frame
  did, so time the renderer with `--carry`, where only the first round does.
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
