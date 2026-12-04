# Game events

How the mods' reads of the game and its moments work inside the game: `game.state`, `player.state`, `game.flags`, and
the events `mapLoading`, `mapLoaded`, `saveWriting`, `flagChanged`, `paused`, `eventStarted`, `eventEnded`, `flowStep` and the filter `textShown`. What a mod sees
is [Game events](../../modding/game-events.md) in the modding docs.

| What | Where |
|---|---|
| The API: the reads, the events, the filter | `game/crates/api/src/services/game.rs` |
| A map's load, the save requests, the watched flags | `game/crates/game-core/src/watch.rs` |
| The game's state: mode, map, age, time of day, loads | `game/crates/game-core/src/state.rs` |
| Link's numbers: position, velocity, life, rupees, wallet | `game/crates/game-core/src/player.rs`, `game/crates/game-core/src/layout/player.rs` |
| The event flows as they run | `game/crates/game-core/src/flows.rs` |
| The texts a message box shows | `game/crates/game-core/src/texts.rs`, `game/crates/game-core/src/layout/texts.rs` |
| The pause manager behind `paused` | [Camera: the game's pause manager](camera.md#the-games-pause-manager) |
| Which features a build has | `game/crates/api/src/services/features.rs` |
| The checks | `cargo test -p api`, `cargo test -p game-core` |

## Reads and events

Every read is bounded (game-core's, never a fault), made on the main thread at the acquire phase, and carries the frame it was
made in. The events are polled once a frame while a mod listens; with no listener every watch is off and nothing of the
game is read.

- **A map load** is the game's flag `Sequence_IsLoadingBanc` going on and off again, the map being
  `Sequence_CurrentBanc` (both read by `game_core::state`). The map left is the last one read while nothing loaded and the
  game was not on the title screen. A load that starts and ends between two polls, or a map changed with no load
  seen, is told as both events.
- **A save request** is the save manager's, at the site `save.request` (past the Transition autosave's suppression):
  counted on the game's thread (`game_core::watch::note_save`) and taken at the next poll.
- **A watched flag** (up to 256, `game_core::watch::FLAGS_MAX`) is read by its hash through `game_core::flags` once a poll and
  compared with the last read. The game's flags have many writers on many threads, so no writer is hooked: a change and
  its change back between two polls are not seen.
- **`paused`** reads the game's pause manager: the pause menu's types and the game over screen's are what its `game`
  means. Loads, warps and cutscenes pause too, and are not `paused`.

## The time of day, the wallet and Link's velocity

Three fields read from the game's code since 2026-11-20, each absent (null) when its read fails:

- **`state().timeOfDay`**, 0 up to 24: the world's clock as `QueryWorldGetCurrentTime` reads it (`game_core::state::hours`).
  The world's holder, the world, its clock and the clock's record are followed pointer by pointer, and the read is
  made only when the clock's time method in its vtable is the one the build's locations name
  (`state_worldClockTime`). The record holds whole seconds since midnight in one of two fields, chosen by a flag bit,
  taken modulo a day. Not read on the title screen.
- **`player.state().maxRupees`**: the wallet's size, the Int flag the pouch's caps' struct names for its member Rupee
  (`0xe0010a50`), which `QueryIsRupeeMax` (f_80a876a0) compares the rupees with. Left out (0) while the game has not
  set it.
- **`player.state().velocity`**: the linear velocity, in metres a second, of the body of Link's character
  controller, reached through his actor's components. Read only when the controller's `ChangePosition` method is the
  game's (`actors_cctChangePosition`), and only while he is present; finite and within 10 km/s, else not read.

## Event flows

`eventStarted`, `eventEnded` and `flowStep` (`game_core::flows`). The game runs its flows with NintendoWare's evfl
library; `FlowchartContext::ProcessContext` (`f_81248840` in e0f3ccfa) steps each work item of a context. For a query
(a switch event) it finds the actor's query by name, calls it, and matches the answer with the event's cases; for an
action it finds the actor's action by name and calls it with a done handler. The structures are the `.bfevfl` file's,
relocated in memory (every offset a pointer is a pointer; `content::evfl` reads the file).

| Site | At | Registers |
|---|---|---|
| `flows.query` | `f_81248840` +0x258, just after the query returned (before `mov w22, w0`) | `x19` the context, `x21` the event (`ResEvent`), `x25` the work item, `w0` the answer |
| `flows.action` | `f_81248840` +0xb60, before the action's lookup (before `mov x0, x24`) | the same, `x8` the action's name |

- **A step** is read on the game's thread from the work item (its first word the flowchart's binding, whose first word
  is the `ResFlowchart`: name +0x20, actors +0x28 at 0x38 each) and the event (name +0x00, actor index +0x0c, action or
  query index +0x0e, parameters +0x10). An actor's name is +0x00, its sub name +0x08, its actions' and queries' name
  tables +0x18 and +0x20. Parameters are a container (type 1, count at +2, its names' `ResDic` at +8, items' pointers
  from +16); an item's type is its first byte, its value (or an array's count at +2, items) from +16. A `ResDic`'s
  entry 0 is its root: the names are entries 1 to n. Names are bounded to 255 bytes, 64 parameters, 16 array items.
- **The steps are queued** (256 between two takes, more counted and dropped) and taken by the API at the acquire phase.
  The sites are owned only while a mod listens to `flowStep` (`game_core::flows::watch`); the first step seen logs
  `flows: first step seen here:`, whose thread prefix names the thread the flows run on.
- **The event playing** is EventMgr's (`state.eventMgr`, the pointer `game_core::state::event` reads). Its flowchart
  context is inline in that event, but at an offset that depends on the event's kind (+0x13c8 in the title's event,
  +0x1398 in a save's load, as the step sites' `x19` showed in game). It is found by its +0x48, a word that points back
  to the context, searched for between +0x1000 and +0x2000 of the event and checked by the names it gives; it is
  found once an event (`game_core::flows::event_context`). The context's flowchart index and entry point index are its +0x88 and
  +0x8c, its flowchart bindings at +0x28 (0x30 each), and the entry point's name is entry index + 1 of the
  flowchart's entry points' `ResDic` (+0x38). The API compares the event's pointer with the last frame's: another is
  an end and a start.

## textShown

`game.textShown` lets a mod's filter change a message box's text. It is **Preview**: built and tested without the game,
not yet run in it, so `features.rs` lists it as absent (`has("game.textShown")` is false). Two sites, both on the
game's job threads, are on only while something watches (`game_core::texts::watch`):

- **`text.opened`**, before the dialog's text lookup is tested (f_80a8c460 +0x50): the lookup answered 0, so the text is
  at the screen's text fields, from the file and label the call was given (x20, x21). The text (up to 4,096 bytes), its
  file and label are copied into a queue the main thread empties at the acquire phase. Nothing of the game is changed.
- **`text.set`**, before the screen's update hands the text to its letter animation's set-text (f_80795090 +0x4d0: x0
  the animation control, x1 the text, w2 its bytes). A text a mod changed has a buffer waiting, found by the text's
  hash and length: x1 and w2 are pointed at it. The pane keeps the pointer and copies nothing, so the buffer lives
  until that control's next text.

The buffers are a pool of 16 entries of 4,096 bytes from the system region, each free, filling, ready or shown; the
state is the only word both threads write, by compare-and-swap. A ready entry no set-text took within 600 frames is
freed.

### What a game run must show

- Whether a frame passes between the two sites. The filters run at the acquire phase between them: if the box sets the
  text in the same frame it took it, the change comes too late for that text, and the box needs holding for a frame.
- That a changed text is shown whole and the buffer is freed at the control's next text.
- That with no filter the sites stay off and cost nothing.
