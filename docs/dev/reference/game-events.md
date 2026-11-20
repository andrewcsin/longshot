# The game's moments: where they come from

`longshot/game`'s `mapLoading`, `mapLoaded`, `saveWriting` and `flagChanged` ([for authors](../../modding/game-events.md)),
and the `textShown` filter that is not built yet. The game's side is one service, `host/game/watch.c` (`watch.h`); the
script runtime's, `host/modapi/game_events.c`. Checked without a game by `tests/test_game_watch.py` (the service over
made-up guest memory, `tests/game_watch_test.c`) and `tests/test_modrt.py` (`check_moments`: the runtime over a
scripted service).

## How they are seen

None of the three is a hook on the moment itself. Each is **polled at the acquire phase** (the main thread, once a game
frame, `host/game/phases.h`), after `dev.reloading`: `modrt_game_events_frame` in `host/modapi/loader.c`'s
`on_update`.

| Event | What is read | Where it comes from | Confidence |
|---|---|---|---|
| `mapLoading`, `mapLoaded` | The Bool flag `Sequence_IsLoadingBanc` and the String64 flag `Sequence_CurrentBanc` (`host/game/state.h`), through the flags service | The flags the Discord status, the bridge's samples and `game.state()` already read for "loading" and "the map" | Medium: the flags are known and used; that every load (a door, a warp, a song, a save loaded, a respawn, a game over) sets the load flag for at least one frame is not confirmed in a game run |
| `saveWriting` | A count the save request adds to | The site `save.request` (`f_80bc72d0`, the save manager's request, `host/hos_main.c` `hos_oot_trace_save`), past the Transition autosave's suppression, beside the storage's and the items' notes | High for "a request reached the save manager" (the site is an engine site that runs today); whether every request is a save the player sees (and none is dropped by the manager after) is not confirmed |
| `flagChanged` | Each watched flag's hash, as `game.flags.get` reads it (Bool, then Int, Enum, UInt) | GameDataMgr's containers (`host/game/flags.h`) | High for the reads (the same as `flags.get`); a change shorter than a frame is not seen, by design |

The flags have many writers on many threads (the game's setters, the save's load, its events, the reset loop), so no
writer is hooked: a watched flag is read once a frame and compared with its last read, as the items' checks compare
the Bool64bitKey container (`host/game/items.c`) and the actors' poll compares life (`host/game/actors.c`).

### Map loads, in detail

`game_watch_maps_poll` keeps the last poll's load flag and the map read while nothing loaded:

- load flag 0 to 1: `loading`, with the map left; none (`""`) when `game_state_read`'s mode is `title` at that frame;
- 1 to 0: `loaded`, with `Sequence_CurrentBanc` as the load left it, whatever the mode reads (Link may not have
  updated yet in the new map: the mode is still `title` after a load from the file select). A load that ends with no
  map tells nothing;
- the map changed while nothing loaded: a load the polls did not see, told as both in one poll;
- the first poll after the watch goes on is a baseline and tells nothing (a load under way then is told at its end,
  from no map).

The mode's `title` is inferred (`host/game/state.h`: Link not updated for 90 s, or never), so a load from the file
select within 90 s of quitting a playthrough says the playthrough's last map as `from`. A game run should confirm it.

## Parity gate 5

With no listener, nothing is read: the map and save watches are off (the save request's note is one relaxed load), and
the flags' set is empty. They go on only while some running mod granted `state.read` has a live listener of that event
(`modrt_game_events_frame` walks the running mods' subscriptions each frame), and off again when the last such
listener goes or no mod runs (`on_update`'s early return calls it too). `tests/test_game_watch.py` checks the source
for all of it.

## flagChanged's filter

`flagChanged` is a **watched event**: its `[[event]]` has `filter_required = true` (`modapi/generate.py`), so
`on(listener, filter)` without the filter or with no field of it given is an `ArgumentError`, in the host
(`host/modapi/bindings.c` `api_on`) and in the fake game (`lib/prelude.js`). Then the service's own check
(`modrt_watch_refused`): a name 1 to 256 bytes, one the game's flags have once they exist (`UnknownNameError`, list
`flags`), and at most 256 distinct flags watched, all mods together (`LimitError`). Each frame the names of the live
filters are hashed (the game's MurmurHash3, `game_flag_hash`) into the service's set; a hash that stays keeps its last
read, a new one starts from its next read. A change is fired once for each name of that hash, and the event's filter
(the text compared) gives it to the listeners that named it.

## textShown

**Not built**: the schema, the reference, the types and the fake game have it (`game.textShown`, a filter of draft
`TextShown`, claim `text`, permission `state.write`); in the game the feature is absent (`modrt_game_has` answers
false), so `has()` is false and subscribing is `NotAvailableError`. What was found, and what is missing:

- **Found:** the site `text.letterStep` (`f_80b1e140`, a `LetterAnimControl`'s step; the Insert menu's Text speed and
  Text size) runs for the panes whose letters animate in: dialogue, signs, Navi. Its control's `+0x28` is the pane
  wrapper, whose `+8` is the Layout2 text box pane (`host/oot_text_size.c`). A text box pane keeps its text as UTF-8 at
  `+0xf0` (a pointer) with its length in bytes at `+0x124`, and is laid out again when bit `0x20000` of its status (at
  `+8`) is set (`host/prompts.c`, which rewrites the button icons' codes there in place, at `text.boxLayout` and
  `text.boxDraw`).
- **Missing:**
  1. *The point where a message box takes a new text.* `text.letterStep` runs every frame of the animation, on the
     game's job threads (worker): a filter needs the text before its first letter shows, so either that point (the
     message manager's "show this label" call, which was not found), or a hold of the letter animation at its first
     step until the filters ran at the next acquire phase (a frame of delay, as `pad.intercept` adds).
  2. *Who owns the text's buffer and its room.* The pointer at `+0xf0` is often the layout's own string; its capacity
     is not known. `host/prompts.c` only ever writes codes of the same length. A longer text needs the game's own
     setter of a text box's string (not found), or a buffer of the host's that the pane is pointed at for the text's
     life (its lifetime is not known).
  3. *Telling a message box from the other animated panes*, so that only message texts are filtered.
- **The plan** when they are found: the worker-thread site records each new text (its hash and pane) and holds its
  animation; at the acquire phase `lsapi_filter_game_text_shown` runs the filters (an outcome-changing site on a worker
  thread changes the outcome only through what a serial point set: spec 8.2's rule); the result is published as an
  inline table by the text's hash, which the site reads on the next step to swap the text in and mark the pane to be
  laid out again. Each step needs a game run.

## What a game run must confirm

1. A door, a warp song, a save loaded from the file select, a void-out respawn and a game over each give one
   `mapLoading` and one `mapLoaded`, with the right `map` and `from` (and `from` `null` from the file select).
2. `saveWriting` once per save the player makes, once per autosave, and none for a Transition autosave the Insert menu
   turns off; and that it comes before the slot's `progress.sav` is closed (the storage's commit).
3. `flagChanged` on `PlayerStatus.Life` when Link is hit, and on a switch the game sets (a chest's), with the right
   `previous`; and that a mod with no listener leaves the frame time as without mods (gate 5).
