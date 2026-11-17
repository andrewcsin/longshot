# One frame recorded and played with no game

A trace is one frame of what the game asks of the renderer, in a file: every call the host makes to it between two
presents, and the guest memory it reads. `longshot --play-trace` plays it to the renderer with no game running, so one
fixed frame can be drawn again and again: for pictures (`RX_VK_SHOTS`), under the validation layer
(`RX_VK_VALIDATION=1`), or to time the renderer alone.

**A trace is made from the game** (its textures, geometry and shader code are in it): it never leaves your PC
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
```

Pick the present from a run's log: the renderer's `vk: N presents, ... a frame: D draws` lines say which presents are in
play (a loading screen runs at hundreds of presents a second with a handful of draws, so the number is larger than
the seconds suggest).

Record once with the base build, then play the same trace with each dev pack laid over that base: a pack that changes
the structs the records hold is refused, and wants its own recording. Through the job queue like any run: `--mode
shared` for pictures, `--mode timing` for numbers.

**Compare a play with a play, not with the game.** A played frame is not the picture the game showed: a frame recorded
in Kokiri Forest plays with all its draws (2,686, none left out) but darker and hazier than the live frame, without a
button prompt and some ground detail, because what earlier frames left on the GPU is not in a trace (the limits below).
What a play is good for is the difference between two builds playing the same trace. Two recordings are not
comparable with each other either: the game has a time of day, so a frame recorded in another session has other light,
another sky and other shadows.

**What it does not replace.** A play is a quick check, not the run in the game a pull request needs
(`--tested-in-game`). It does not exercise:

- how the game's thread, the render thread and the presenter pace each other: the player has no game thread and runs
  the renderer unthreaded, so a frame-pacing change shows nothing here;
- anything built over many frames: a temporal upscaler's history, frame generation, textures streaming in, an area
  loading, VRAM filling over a long session;
- the game reading results back and acting on them (exposure, culling): the trace holds what the recorded run read;
- another GPU, driver or OS: a trace cannot be sent anywhere, the Test Farm included.

| Switch | What it does |
|---|---|
| `HOS_RX_TRACE=<file>` with `HOS_RX_TRACE_AT=<n>` | Records the frame after the game's n-th present (counted from 1, as the host hands them to the renderer) into `<file>` (`host/rx_trace.c`): at that present a snapshot of what a player needs to start from, then every call up to and with the next present. The game stops for the seconds the snapshot takes to write (1.5 to 3 GB: every page of the memory pools that is not zero). The log says `rx trace: snapshot at present ...` and then `rx trace: the frame after present <n> is written`. Both must be set; a path, so from the environment only, not `longshot_env.txt`. Unset, each call to the renderer tests one variable and nothing else |
| `longshot --play-trace <file> [--frames N]` | Plays the trace N times (once by default) with no window, as `HOS_HEADLESS` renders, and ends (`host/rx_trace_play.c`). Each round ends in a present, so `RX_VK_SHOTS=<dir>` with `RX_VK_SHOT_EVERY=1` writes a picture a round; a picture is read back at a later present, so ask for two or three rounds more than the pictures you want. The log's `play:` lines say what was played, and name guest memory the renderer read that the trace does not hold. The exit code is 0 when it played to the end |

What a trace holds, in the order it is written (`host/rx_trace_format.h` has the layout): a header (the format, the
build's version, a check of the structs' sizes, the guest window's address, the aspect ratio and depth mode the game
ran with); the memory pools and the virtual pools' page tables; the pools' pages; the samplers and textures
registered, the textures and programs alive and the value of each event the game signalled, at the snapshot; then the frame's
calls, each after the guest pages written since the call before it and the programs outside the pools that its
command recordings bind. A submit carries the texture objects its recordings name (the host's own copies, whose
addresses mean nothing in another process).

Its limits, for now:

- **The build that recorded it plays it, on the same PC.** The command records hold the build's structs and host
  pointers into the guest window, and the pages hold what that run's GPU wrote into guest memory (exposure sums,
  culling counts, event values). The player refuses a trace of another build and says which it was. The settings are
  this PC's options file as it is when the trace plays, not as it was when it was recorded.
- **Nothing that lived only on the GPU is in it.** The snapshot is taken in the middle of a run: what earlier frames
  drew into textures (temporal history, cached shadow maps, textures the game drew once) is not there in the first
  round, and from the second round on it is the round before's. Compare pictures from the third round on; a temporal
  upscaler sees a camera that does not move.
- **The game's choices are recorded, not made again**: the render size, the scene's format, the shadow resolution, the
  field of view and the camera jitter are what the game submitted in that frame. Renderer-only settings can differ.
- **From the second round on a page holds what the frame left in it** until the round's first record for it, where
  the recorded run had what the frame before left. Texture creations and registrations the frame made are made again
  each round.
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
