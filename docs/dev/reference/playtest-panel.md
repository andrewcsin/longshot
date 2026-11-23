# The playtest panel (Mod UI)

The page's title is **Mod UI**: a browser page for testing mods, not an in-game UI that a mod draws.
A page in the browser beside the game for a person at the controls during a hands-on test of a mod or a change. It
walks through a list of steps (what to do, what to expect, pass or fail), goes to places, hands out items, saves notes
with Link's position and a screenshot, records short clips, and shows the game's saved flags live and lets you flip
them. Every button calls the [control bridge](control-bridge.md) at once: no script or agent sits between the click
and the game. It is test tooling, like the bridge: nothing in it ships to players.

`scripts/playtest_panel/server.py` is the server (standard library Python, listening on 127.0.0.1 only) and
`index.html` its page; `static/` holds the files that make it installable as an app and the cards' drag layout;
`examples/` holds a sample of each file it reads. Everything the server sends the game goes through its `Game` class:
`Game.request(cmd, **args)` for bridge requests (and `Game.ctl` for a step's command-line actions), so the transport can
change (to a mod's exports, for instance) without touching the cards.

## Running it

Start the game with the bridge on, then the panel against its run folder:

```
python -I scripts/longshot_ctl.py launch <game folder> --root <runs folder>
python -I scripts/playtest_panel/server.py --runs <runs folder> --session <session folder>
```

and open <http://127.0.0.1:8765>. `--runs` takes the newest run under the folder each time the panel connects, so a game
started again (or relaunched from the menu) is found without restarting the panel; `--run <run folder>` sticks to one
run and `--sock <socket>` uses a bridge socket directly.

| Option | Default | What it is |
|---|---|---|
| `--session DIR` | `./playtest-session` | Where the notes (`notes/notes.jsonl`), screenshots (`notes/shots/`), clips and learned flag names go |
| `--steps FILE` | `examples/steps.json` | The steps to walk through |
| `--places FILE` | `examples/places.json` | The places under Go to |
| `--buttons FILE` | `examples/buttons.json` | The Give me buttons |
| `--extras DIR` | none | A folder of extra panels |
| `--flag-names FILE` | none | A flag names file; give it more than once for several |
| `--messages FILE` | `notes/messages.jsonl` | Messages shown at the top of the page (see the session folder) |
| `--title TEXT` | `Mod UI` | The page's title and header |
| `--port N` | 8765 | The port |
| `--lan` | off | Also listen on the local network, so a phone or tablet on the same Wi-Fi can open the panel |
| `--key KEY` | a new random key each start | With `--lan`: the access key |
| `--no-key` | off | With `--lan`: no access key (anyone on the local network can use it) |
| `--https` | off | Serve https, which a phone's browser needs to install the page as an app: a self-signed certificate is made with `openssl` in the session folder, or give `--cert` and `--cert-key` |

### From a phone

With `--lan` the panel also prints an address on the local network, such as `http://192.168.1.20:8765/?key=...`. Open
it on a phone or tablet on the same network (the page fits a narrow screen). Every request must carry the key, and
only this PC and private addresses (192.168.x.x, 10.x.x.x, ...) are answered, so someone who does not have the address
cannot use the panel; the page keeps the key after the
first visit. Windows may ask once whether Python may accept connections on private networks. Without `--lan` the panel
answers this PC only.

The steps, places and buttons files are read again each time the page loads, so an edit shows after a reload. To
switch to another steps file without a restart, write its path into the session's `notes/steps-file.txt`; the Playtest
Guide card shows which file is in use.

### As an app, and moving the cards

The page has a web app manifest, icons and a service worker (`static/`), so a phone's browser can add it to the home
screen and open it as an app (installing needs https: `--https`). The service worker keeps only the page's own shell
(the page, `layout.js`, the manifest and icons); it never caches `/state`, the flags, the extras or a POST. Each card
can be dragged by the grip at the right of its header; the order is kept in the browser (`localStorage`, `modui.order`)
and Reset layout puts the cards back.

## Steps

A JSON list. Each step has an `id` (it is written into every note made on it), a `title`, what to `do` and what to
`expect`, and optionally:

- `goto`: places as below, shown as buttons under Go to while the step is shown;
- `actions`: buttons in the step card that set the step up, each a `label` and either `do` (bridge requests, as a Give
  me button's) or `cmds` (`longshot_ctl.py` command lines as argument lists, such as `["setcount", "Deku Nuts", "0"]`,
  for the commands the command line adds on top of the bridge), and optionally `confirm`;
- `quick`: one-click notes, a list of texts (each saved as a note with its screenshot and position);
- `warn_buttons`: Give me buttons that ask first on this step, for a step that must be played without them.

```json
[{"id": 1, "title": "The gate opens", "do": "Kill the three guards.", "expect": "The gate opens after the last one.",
  "goto": [{"label": "The gate", "map": "HyruleField_Child", "warps": [[-60.4, 151.0, 164.0]]}],
  "warn_buttons": ["Kokiri Sword"]}]
```

The page remembers which step you are on. Worked, Didn't and Skip write a verdict (with the note text, if any, a
screenshot and Link's position) and move on; Next moves on with a plain note.

## Places

A JSON list of places, or an object with `places` and `groups` (the order the groups are shown in; groups not named
come after, in the order they first appear). A place has a `label`, a `group`, the `map` (a map name as `status`
reports it, or a teleport index) and `warps`, positions in that map (metres, as `status`'s `pos`), and optionally a
`note` (shown on hover).

Go to teleports when Link is not in the map already and waits until it has loaded, then warps to each position in turn.
A warp sent while the map's own arrival scene plays is accepted and then ignored by the game, so each warp is checked
(Link within 4 m of it) and sent again for about 10 s. Teleport to area and Warp to x y z do the same one step at a time;
Use my position fills in where Link stands, which is how a new place is measured.

## Give me buttons

A JSON list. Each button has a `label` and `do`, a list of bridge requests sent in order (`cmd` and its arguments, as in
[the commands](control-bridge.md#commands)); `confirm` asks first, `note` shows on hover. A request the game refuses
because another edit is waiting is sent again for up to 20 s. `"action": "all_items"` instead gives every item of the
Inventory page and presses A through the item boxes. For example:

```json
[{"label": "Refill magic", "do": [{"cmd": "spawn", "name": "Obj_MagicJar_Large", "dist": 1.5}]},
 {"label": "Fairy", "do": [{"cmd": "spawn", "name": "Obj_Fairy", "dist": 2}]},
 {"label": "Full health", "do": [{"cmd": "health", "n": 20}]}]
```

Magic is refilled by a magic jar in front of Link and a fairy is spawned beside him, as the game's own pickups, rather
than by writing the values: the game then does what it does when you pick them up.

## Notes, clips and Recent

Add note saves the text, the step, Link's map, position, life and the event playing, and a screenshot (the bridge's
`shot`). Record 15 s and Record 30 s start ffmpeg's `gdigrab` on the window called Longshot (Windows; ffmpeg must be on
the `PATH`); the clip goes to the session's `notes/` folder. Recent shows the last entries of `notes.jsonl`.

## The session folder

Everything the panel records goes to the session folder at once, so a person or another program (a script, a coding
agent, a file watcher) can follow a session while it is played and react to it:

| File | What it holds |
|---|---|
| `notes/notes.jsonl` | One JSON object a line, appended as things happen: `kind` (`note`, `verdict`, `next`, `command`, `record`, `clip`, `clip_failed`), `time` and `t` (Unix seconds), `step`, and per kind `text`, `verdict`, `map`, `pos`, `life`, `event`, `shot`, `name`, `reply`, `clip`. A line is written whole; a screenshot or clip it names is complete when the line appears |
| `notes/shots/HHMMSS-mmm.png` | The screenshot of each note and verdict |
| `notes/clips/clip-HHMMSS-mmm.mp4` | Each clip. While ffmpeg records it is `.mp4.part`; it is renamed when done and a `clip` line follows (`record` marks the start) |
| `notes/flags.jsonl` | Each flag change the panel saw while the Story flags card was open: `hash`, `name` (or null), `old`, `new`, `t` |
| `notes/state.json` | Replaced whole (written aside, then renamed) each time the page reads the status: `t`, the `step` shown last, and the game's `status` |
| `notes/messages.jsonl` | Read, not written, by the panel: whoever follows the session appends `{"time", "text"}` lines and the last three show at the top of the page, so a person or program watching can answer the tester |
| `notes/access.log` | One line a request: time, the client's address, the request |
| `learned-flag-names.txt` | The flag names taught in the page |

The panel does not watch these files itself and does not assume anyone does.

## Story flags

The card lists the saved bools and ints the game holds (the bridge's `flags` command), a checkbox for each bool and a
number field for each int. While the card is open it reads them once a second, so a checkbox flips by itself when the
game changes the flag, and everything the game changed while you watched is listed at the top (newest first, with the
old and new value) and highlighted in the list (bright for 10 s, pale for 2 minutes). Ticking a checkbox, or Enter in a
number field, writes the flag (the bridge's `edit flagset`) and the next read shows the result.

The search box matches names and `0x` hashes; the prefix list holds the part of each name before its first `.`
(`HavePlayedEvent`, `IsGet`, `PlayerStatus` ...); "changed while watching" keeps only flags that changed; "unnamed too"
shows the flags no names file names; "live" pauses the reading.

The game keeps only each name's MurMur3 hash, not the name, so names come from files you give with `--flag-names`: one
name a line (`#` starts a comment), a JSON list of names, or a JSON object whose `flags` is a list of `{name, hash}`. Make
such a list from your own sources (your mod's code, your notes, or a tool that reads your own copy of the game's
files): game files and lists made from them stay on your PC. Typing an exact name in the search box and pressing Enter
teaches it: when its hash is one of the game's flags, it is named from then on and written to the session's
`learned-flag-names.txt`. The 64-bit-keyed flags are not listed.

## Extra panels

A folder given with `--extras`: each `NAME.html` in it is shown as a card below the built-in ones, and `NAME.js`, if
there is one, is loaded after it. A card is HTML without the page around it; its inline scripts run. Its first line may
be `<!--{"title": "Card name", "order": 30, "open": false}-->`: the name in its header, where it sits among the extras
(lower first, default 50) and whether it starts open. A card that fails to load shows a line saying so, and the others
still load. This is the place
for what belongs to one project, such as a key reference for a mod's own editor, a project's own buttons, or a view of
its own flags. Extra panels are the user's files: keep them with your project, not in this repository.

A card's script can use `panel`:

| | |
|---|---|
| `panel.bridge(cmd, args)` | Any bridge request; resolves to the reply (`{ok, ...}` or `{ok: false, error, message}`) |
| `panel.post(path, body)` | One of the panel's own actions (`/goto`, `/button`, `/note`, `/flag` ...) |
| `panel.status()` | The last status the page read (map, pos, life ...) |
| `panel.onStatus(fn)` | `fn(status)` each time the page reads it (every 4 s) |
| `panel.step()` | The step shown |
| `panel.toast(text)` | A line under Give me |

`examples/extras/` holds two: `hello.html`, a small example, and `actors.html`, the Actor Viewer, the game's actor
list nearest Link first with each placed actor's hash (the bridge's `actors`) and labels over them in the game
(`labels`). Run with `--extras scripts/playtest_panel/examples/extras`.

## Safety

The server listens on 127.0.0.1 and answers a POST only when it carries the `X-Panel: 1` header the page sends: another
site's page open in the same browser cannot send that header without asking first, which the panel never allows, so it
cannot use the panel to drive the game. Anyone on this PC who can reach the port can; the bridge itself is reachable by
this user's processes the same way ([security](control-bridge.md#security)).
