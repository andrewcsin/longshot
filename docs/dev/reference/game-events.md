# The game's moments: where they come from

`longshot/game`'s `mapLoading`, `mapLoaded`, `saveWriting`, `flagChanged` and `songPlayed`
([for authors](../../../assets/modding/docs/game-events.md)), and the `textShown` filter that is not built yet. The game's side is one service, `host/game/watch.c` (`watch.h`); the
script runtime's, `host/modapi/game_events.c`. The `paused` event is fired there too, from the game's pause manager:
[camera.md](camera.md) has it. Checked without a game by `tests/test_game_watch.py` (the service over
made-up guest memory, `tests/game_watch_test.c`) and `tests/test_modrt.py` (`check_moments`: the runtime over a
scripted service).

## How they are seen

None of the four is a hook on the moment itself. Each is **polled at the acquire phase** (the main thread, once a game
frame, `host/game/phases.h`), after `dev.reloading` and `lifecycle.stopping`: `modrt_game_events_frame` in
`host/modapi/loader.c`'s `on_update`.

| Event | What is read | Where it comes from | Confidence |
|---|---|---|---|
| `mapLoading`, `mapLoaded` | The Bool flag `Sequence_IsLoadingBanc` and the String64 flag `Sequence_CurrentBanc` (`host/game/state.h`), through the flags service | The flags the bridge's samples and `game.state()` already read (and the Discord status's mod through it) for "loading" and "the map" | Medium: the flags are known and used; that every load (a door, a warp, a song, a save loaded, a respawn, a game over) sets the load flag for at least one frame is not confirmed in a game run |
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

## songPlayed and the flags bound to the ocarina

Not polled like the four above: the song is told by a hook on the moment itself, because a flag a mod binds to it
(`content.flag`'s `bind: "ocarina.sung"`) must be set before the game's event flow goes on with the song. The game's side
is `host/game/ocarina.c` (`ocarina.h`); the script runtime's, `host/modapi/game_events.c` (the event) and
`host/modapi/content.c` (`publish_binds`: the flags the mods' content declares, published after each content stage as the
table `ocarina.sung`, a `HOS_TABLE` line of `host/game/sites.def`).

| Part | Where it comes from | Confidence |
|---|---|---|
| The song | The site `ocarina.melody` (an engine site, `host/oot_sites.c` `hos_site_oc_melody`): the query node `QueryMelodyTypeForNormal`'s query `f_82a7c980`, after its `csinv`, `w1` the answer. It reads the ocarina component (component `0x20` of the actor its global holds, through `f_806aac40`) at `+0x220`: 0 to 12 a song in `Song`'s order (`Dm_SY_Ocarina`'s song switches route them so: 1 Epona's, 3 the Sun's, 6 to 11 the warps by their destinations, 12 Pierre's), 13 none, answered as -1 | High that this is the song the flows branch on (it is their query); that every way a song is recognised asks it (the field, a sequence, an NPC's request) is read from the flows, not yet seen in a run |
| One a try | `hos_oc_starts`, counted at the site `ocarina.waitStart` (the note-wait action's start): the first song answered in a try is told, the flows' later asks in the same try (the result's switches) are not | High: the flows ask the query several times after one recognition |
| Heard or the buttons | `hos_oc_buttons_used` (`host/nn_hid.c` `oc_track`): a note button (L, R, A, Y, X) going down in the word the game reads, during a button wait, since the try started (one held as it starts is not a note until pressed again); `hos_oc_mic_seen` (`oc_track` too): `hos_mic_listening` (`host/nn_audio_in.c`: a started input stream and the Insert menu's Microphone not Off) at any read of the wait, as the game stops its streams just before it recognises the song. Heard is no note button and listened | Medium: the game takes notes from both at once in its microphone mode, so a button press marks the try the buttons' whatever was sung; whether the game's microphone mode starts its streams only while the ocarina waits is not confirmed |
| The bound flags | `game_flag_set_bool` on each bound flag's hash, the live byte, on the game's thread, before the query returns | High for the write (the flags service's own); that the flow's next `EventQueryIsGameDataBool` reads the live byte is the game's (it reads GameDataMgr) |

The songs are kept for the poll only while a running mod granted `state.read` listens to `songPlayed` (gate 5); the bound
flags are written whenever a mod declared one, listening or not. `tests/test_game_ocarina.py` checks the sources and
runs `host/game/ocarina.c` over stand-ins (`tests/game_ocarina_test.c`).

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
- **Found since (2026-11-20, a read of the code, nothing run):**
  - *The pane's setter*, `f_80459680` (x0 the pane, x1 the text, w2 its length, w3 the page or -1): it stores the
    pointer at `+0xf0` and the length at `+0x124` (with a page, that page's start and length, cut from the whole text by
    `f_8156b360`), then sets `0x20000` in the status at `+8` and bit `0x200` at `+0x180`. It **never copies the text**:
    the pane keeps the caller's pointer, so there is no room to respect; a longer text works by pointing at a buffer of
    the host's that lives until the pane's next text (a bounded pool from `hos_sys_alloc`). Its other callers
    (`f_8152aca0` through `f_81514300`, `f_8152e1d0`) re-apply a layout's texts, not one message.
  - *The animated panes' set-text*, `f_8078a390`: slot `+0x38` of the `LetterAnimControl` vtable `0x84c41470` (whose
    `+0x28` is `text.letterStep`'s function and `+0x30` the animation's reset): it sets the pane's string through
    `f_8078a460` (which calls the setter), keeps the pointer at `+0x30` and the length at `+0x68` of the control, and
    restarts the animation. Only "LetterAnimOn" panes have such a control. Its callers are virtual: the message
    window that calls it was not found. A site at its entry is unique (`f9401400 aa0403e6 2a0303e4 d10013a3 52800025
    2a0203f3` at `+0x18`), args `x0` control, `x1` text, `w2` length, `w3` page.
  - The text: UTF-8 with control codes (`0x0E`, a group, a tag and a size, then the data: a page break is group 0,
    tag 4; `0x0F` 5 bytes). A replacement has to keep them, and be keyed by the whole text, since pages are cut from it.
- **Still missing**, so `has("game.textShown")` stays false: (1) a run showing dialogue, signs and Navi go through
  `f_8078a390`; (2) telling a message box from other animated panes (the pane's layout was not read); (3) the thread:
  no evidence it is the main thread, so it is taken as a worker and a filter can only work through the hold below;
  (4) a run showing a step time of 0 at `text.letterStep` keeps the letters hidden while the text is replaced; (5) an
  API decision on how the control codes (colour, the player's name, the button icons `host/prompts.c` rewrites) appear in
  a draft: raw, stripped, or as placeholders.
- **The plan** when they are found: the worker-thread site records each new text (its hash and pane) and holds its
  animation; at the acquire phase `lsapi_filter_game_text_shown` runs the filters (an outcome-changing site on a worker
  thread changes the outcome only through what a serial point set: spec 8.2's rule); the result is published as an
  inline table by the text's hash, which the site reads on the next step to swap the text in and mark the pane to be
  laid out again. Each step needs a game run.

## The time of day, the wallet and Link's velocity

Three fields of `game.state()` and `player.state()` that read `null` before (their features absent) are read since
2026-11-20, each from the game's own code (nothing run):

| Field | Read | From | Confidence |
|---|---|---|---|
| `timeOfDay` | the world manager (the pointer the holder `0x84c9e898` points at, as `oot_set_time` finds it), its clock at `+0x578`, while the clock's class has `f_802c8de0` at vtable `+0x30`; that method's read: the record at `+0xd48`, the s32 at `+8` of it plus 0x20 (0x50 when its byte `+9` has bit 1), seconds since midnight, modulo a day | the AI query `QueryWorldGetCurrentTime` (`f_82b22d10`), which calls exactly that method and divides by 86,400 and 3,600; the clock's setter (`f_834722d0`, `ExecuteWmSetTime`'s) writes a request applied later, so the read is the clock's, not the request's | High for the chain (read plainly); medium that it is the clock on screen |
| `maxRupees` | the Int flag `0xe0010a50`, when above 0 | `QueryIsRupeeMax` (`f_82a5a550`) compares the rupees with `f_80a876a0`, which resolves the Struct flag `0xf80f8077`'s member `Rupee` (the pouch's caps: Bomb, Arrow, DekuStick and DekuNut beside it) to that Int flag; the pouch's add uses the same struct | Medium-high: the game's own cap; the Int container's override layer (vtable `+0x20`) is not read, as for every flag the host reads |
| `velocity` | Link's character controller (as `actors.setPosition` finds it: the class with `ChangePosition` at `+0xe8`), its body at `+0x20`, three floats at `+0xe0`, finite and within 1e4 m/s | the controller's `+0x120`, `f_838b3f40`, `QueryPhysicsCctGetLinearVelocity`'s getter | Medium-high |

A field the read cannot make in a frame reads `null` (`timeOfDay`) or 0 (`velocity`, `maxRupees`: their records'
fields are not nullable). `game.flags`' rupee range stays 999: the wallet is read, not made the bound.

## What a game run must confirm

1. A door, a warp song, a save loaded from the file select, a void-out respawn and a game over each give one
   `mapLoading` and one `mapLoaded`, with the right `map` and `from` (and `from` `null` from the file select).
2. `saveWriting` once per save the player makes, once per autosave, and none for a Transition autosave the Insert menu
   turns off; and that it comes before the slot's `progress.sav` is closed (the storage's commit).
3. `flagChanged` on `PlayerStatus.Life` when Link is hit, and on a switch the game sets (a chest's), with the right
   `previous`; and that a mod with no listener leaves the frame time as without mods (gate 5).
4. The time of day: `game.state().timeOfDay` against the clock the game shows, and after the Debug tab sets an hour.
5. The wallet: `player.state().maxRupees` 99, 200 and 500 with each wallet.
6. Link's velocity: about 0 standing, several m/s running, negative `y` falling.
7. `songPlayed`: each of the thirteen songs in the field with the right `song`; one played on the buttons is
   `"buttons"`, one sung with the game's microphone option on is `"microphone"`; one at a door or Triforce mark and one
   an NPC asked for are told once each; a bound flag reads the same as the event's `source` in the flow that follows.

