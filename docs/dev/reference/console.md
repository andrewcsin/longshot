# The developer console's commands

One table of commands (the **registry**: `gpu/vk/console_schema.h`) sits behind every door that sends the game a line of text. Each
command has a name, arguments, what it may touch, and who may run it; every door gets the same parser, the same checks, the same answer
and the same log line. This page is the reference. There are two doors today, the live input file (`HOS_INPUT_LIVE`, `!pos 1 2 3`) and
the console in the game (below); the control bridge will use the same registry.

## A line

```
line := [ "!" ] name { blank argument } [ "#" comment ]       name := a letter, then letters, digits, "-" and "_" (case does not matter)
```

- At most 255 bytes and 16 arguments. A tab or a line end is a blank; other control characters and every byte past `~` are dropped.
  An argument with blanks is quoted (`"two words"`); `#` starts a comment outside quotes.
- The leading `!` is the live file's marker and means nothing else: `!pos 1 2 3` in the file and `pos 1 2 3` anywhere else are one line.
- A name is the whole word: `!dumpfoo` is no command (the old reader took anything that started with `!dump`).
- A number is decimal with an optional sign and exponent (`1`, `-2.5`, `.5`, `1e3`). `nan`, `inf`, hexadecimal numbers and numbers that
  overflow are refused. A name of a map, an item or a flag ignores case and counts `-` as `_`.
- A line with more arguments than the command takes is refused; the old reader ignored the rest of the line.

## What a command answers

A command answers with a status, a text and, for tools, an object:

| Status | Means |
|---|---|
| `ok` | done, or answered |
| `pending` | waiting for Link's next update; a second answer follows when the game has done it |
| `usage` | the words do not fit the command: the text says which and gives the usage line |
| `unknown` | no command has that name |
| `refused` | the policy or the game said no, with the reason (a co-op room, a journey, an event playing, Debug tools off at the console) |
| `unavailable` | nothing to act on yet (no save loaded, the game's routine is not there) |
| `failed` | tried, did not work |
| `timeout` | Link was not updated within 10 s (the title, a load, a pause): the request was withdrawn |
| `cancelled` | no such ticket (an answer is kept for 30 s) |

Every line a door sends is written to the log, when its answer is known:

```
console: live: !pos 1.5 2 -3.25 -> ok: returned to 1.50 2.00 -3.25
console: live: !cheat 122 -> refused: this sets the clock of the whole room: shared day and night would hand it to every player in the same map. Leave the room (Co-op tab) first.
console: live: !pos 1 2 -> usage: missing argument Z
```

The live file has no other answer, so the lines of a longer answer follow as `console: live: | <line>`. The lines the old reader and the
game already wrote stay as they were: `hid: live command at 12.0 s: <line>`, `hid: !pos takes exactly X Y Z (three finite numbers,
metres): line ignored`, `cheats: returned to X Y Z`, `cheats: marked position ...`, `cheats: teleport ...`.

A command that has to happen in the game (move Link, switch his age, set the clock) becomes a **request**. Link's update takes the
oldest one at each update and answers it by its ticket; a request he does not take within 10 s is withdrawn (`timeout`). Up to 32 wait;
a 33rd is refused (`busy`). Lines written in one poll all run, in the order they were written.

## Who may run what

| Class | Means | In a co-op room |
|---|---|---|
| `read` | changes nothing | allowed |
| `local` | changes this PC's game only: Link's position and age, the view, the log | allowed; a position writer (`pos X Y Z`, `return`, `teleport`) not while a Go to friend journey runs |
| `world` | what a room's sync would carry to the other players: the shared clock, the save | **refused**, with the reason of the sync layer that would carry it |

- The console in the game (not built yet) needs Debug tools. The live input file and the control bridge exist only when the launcher
  set `HOS_INPUT_LIVE` or `HOS_CONTROL`, and do not.
- The room test is one function, `hos_console_room()` in `host/oot_console.c`. This build has no co-op code, so it answers "no room";
  the co-op hook fills it in (a room joined or reconnecting; a Go to friend journey running).
- `HOS_CONSOLE_ROOM=allow` in the environment (never `longshot_env.txt`) lets the live file and the bridge run world commands in a room,
  as the co-op runner's proof drivers do. The console never may, and a journey stays refused.

## The commands

<!-- commands: begin (made by tests/test_console_docs.py --write from gpu/vk/console_schema.h: do not edit by hand) -->
| Command | Does | Class | Needs | Refused | The live file's line |
|---|---|---|---|---|---|
| `help [TOPIC]` | list the commands, or describe one (help --all: the legacy forms too, help --json: the table) | read |  |  |  |
| `status` | the map, Link's age and whether he is in play, where he is, the clock, and whether this game is in a co-op room | read |  |  |  |
| `pos` | where Link is: a pos line you can paste back (metres, the control bridge's frame), then # the map and his age | read |  |  |  |
| `pos X Y Z` | put Link at X Y Z (metres, the control bridge's frame) in the map he is in | local | Link in control | during a Go to friend journey | `!pos X Y Z` |
| `mark` | remember where Link stands (the Debug tab's Mark position) | local | Link in control |  | `!cheat 2` |
| `return` | put Link back at the mark (the Debug tab's Return to mark) | local | Link in control | during a Go to friend journey | `!cheat 3` |
| `teleport` (`tp`) | the destinations of the Debug tab's Teleport: index, the child's map, the adult's | read |  |  |  |
| `teleport INDEX\|MAP` (`tp`) | go to a destination of the Debug tab's Teleport, by index or map name (the map of Link's age) | local | Link in control | during a Go to friend journey | `!cheat 1000+INDEX` |
| `age` | Link's age | read |  |  |  |
| `age child\|adult\|toggle` | switch Link's age (the Debug tab's Switch age: the map reloads as the other age) | local | Link in control |  | `!cheat 999` |
| `time` | the game's clock, HH:MM (it runs 120 game seconds to a real second) | read |  |  |  |
| `time H[:MM]\|noon\|midnight` | set the game's clock to an hour and minute (19:30), an hour (19), noon or midnight; a world command | world | Link in control | in a co-op room | `!cheat 100+HOUR` |
| `give ITEM [N]` | add N (1 to 63, 1 if left out) of an Inventory page item by its pouch name or label; equipment and songs are unlocked; a world command | world | Link in control, a save loaded | in a co-op room | `!cheat 3000+ITEM*256+64+N` |
| `take ITEM [N]` | remove N (1 to 64, 1 if left out) of an Inventory page item; equipment and songs are relocked; a world command | world | Link in control, a save loaded | in a co-op room | `!cheat 3000+ITEM*256+64-N` |
| `items [FILTER]` | the items give and take know, by pouch name and label (items FILTER narrows them) | read |  |  |  |
| `cheat N` *(legacy)* | a Debug tab action by its number (mark, return, time, pouch, inventory, age, teleport) | local | Link in control |  | `!cheat N` |
| `bind BUTTON PAD` *(legacy)* | bind a Switch button (0 to 15) to a pad input, as the Controls page does | local |  |  | `!bind BUTTON PAD` |
| `prompts ROW` *(legacy)* | the Button prompts row (0 Auto, else a face + 1) | local |  |  | `!prompts ROW` |
| `shots MS` *(legacy)* | take a picture every MS milliseconds | local |  |  | `!shots MS` |
| `rdoc [FRAMES]` *(legacy)* | a RenderDoc capture (the build has none: it only logs) | local |  |  | `!rdoc [FRAMES]` |
| `dump [TEXT...]` *(legacy)* | a frame dump (the WebGPU renderer's: the build has none, it only logs) | local |  |  | `!dump` |
| `synclog [TEXT...]` *(legacy)* | log the NVN syncs | local |  |  | `!synclog` |
| `flasharm [TEXT...]` *(legacy)* | arm the flash dump (the WebGPU renderer's: the build has none, it only logs) | local |  |  | `!flasharm` |
<!-- commands: end -->

## The console in the game

With **Debug tools** on (the Debug tab, or `HOS_OOT_CHEATS=1`), the key above Tab (`` ` `` and `~`, the physical key on Linux, the
layout's on Windows) opens a console that drops from the top of the picture in 200 ms, half the picture high (the Debug tab's
**Console height**: Third, Half, Full) and 80 % opaque (90 % at Full), with a 2 px gold line at its bottom edge. The game keeps running
under it but gets no input while it is open (the pad too, as with the Insert menu); the mouse is free. The Debug tab's **Console** row
opens it for a controller, which has no such key. It never opens while the Insert menu is open, and turning Debug tools off closes it.

What is typed after the `]` is the line above, run as the **console door**: the same parser, checks and answers as the live file's,
and it needs Debug tools. Every line the console runs is in the log as `console: ui: <line> -> <status>: <headline>`; the lines the
live file and the bridge run are shown in the output as well (`live: ...`, at most 8 a second; the rest are only logged). The one
command of the console's own is `clear` (also Ctrl+L).

| Key | Does |
|---|---|
| Enter | runs the line (a line that needs Link's update shows a dim line now and its result as a new line later) |
| Left, Right, Home, End, Backspace, Delete | edit the line; Ctrl+V and Shift+Insert paste its first line; the key's own `` ` `` and `~` never go in |
| Up, Down | the last 100 lines (a held key repeats); the unsent line comes back |
| Tab, Shift+Tab | completes the word under the caret: one candidate goes in with a space; several are printed (the usage first, then the candidates, with the commands' summaries) and their common prefix goes in; a further Tab cycles |
| PgUp, PgDn, the wheel, Ctrl+Home, Ctrl+End | scroll the output (half a page, 3 rows a notch, the ends); a row of `^` shows while scrolled back, and the view stays on its line while output arrives |
| a click on an output line | copies that line into the input line |
| Esc | clears a line, then closes; Insert, F1 and F10 close it too |

With the console closed, the last 4 lines of the output stay in the free strip of the top edge (27 to 78 % of the width, clear of the
FPS counter) for the Debug tab's **Notify time** (Off, 3, 5 or 8 s), each fading over its last half second.

With a controller as the last input the console is at least Half high and shows two lists above the line: **Recent** (the history,
newest first) and **Suggested** (what the line so far can take, then the commands). The D-pad chooses, the button bound to the Switch's A
runs the line, X copies it into the input line and edits it there (up and down cycle the character, left and right move the caret, the
shoulders remove and add one), Y clears the line, B closes, LB and RB switch lists.

Each choice is one line: a description longer than its box is cut with `...`. The chosen choice, when something of it was cut, has its
whole text under the lists, on up to two lines (a text longer than two lines ends with `...`); at the Large Menu size a Half plate has no
room for those lines and the chosen one stays cut.

The history is `longshot_console_history.txt` beside `longshot_options.ini`: plain text, one line each, read and trimmed to 100 the first
time the console opens in a run and appended as each line runs, only while Debug tools is on. It holds only what was typed.

The settings are `con_height` and `con_notifytime` in the options file (the Debug tab's rows).

## The old live lines

`!cheat <n>` sends a Debug tab action by its number and still does: the numbers are kept for good, and each stands for a row above
(`2` mark, `3` return, `100` to `123` the clock at that hour (world), `200 + item * 32 + change + 10` a pouch item (world), `999` age
toggle, `1000 + index` teleport, `3000 + item * 256 + op` the Inventory page's item (world)). A number no row takes is refused
(`usage`), and does nothing, as before.

`!shots MS` answers `unavailable` on a Vulkan build: the timed pictures were the WebGPU renderer's, so the line has no effect there (the log says
so too), and `RX_VK_SHOTS` with `RX_VK_SHOT_EVERY` set pictures when the game starts. A renderer that does take them answers `ok`.

What changed, on purpose (`tests/test_console_legacy_lines.py` lists every line):

1. Lines in one poll all run, in order (the last `!cheat` used to win, and a `!pos` before a `!cheat` waited).
2. A request Link does not take within 10 s is withdrawn (a `!cheat` sent at the title used to fire when play started, minutes later).
3. Exact command words and numbers: `!dumpfoo`, `!rdoc3`, `!synclogging` and `!cheat 3x` are refused (they were read as far as they went),
   `!shots abc` no longer takes a picture every 0 ms, and a line with more arguments than the command takes is refused.
4. Case does not matter in a command's name, and a tab separates words as a blank does.
5. Hexadecimal numbers are no longer numbers (`!pos 0x10 0 0`).
6. A bare `!pos` answers where Link is (`pos X Y Z   # MAP AGE`, a line that can be pasted back); the old reader refused it with
   `hid: !pos takes exactly X Y Z ...`. `!age` and a bare `!teleport` read too (his age; the destinations).
