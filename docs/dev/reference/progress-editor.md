# The Progress editor (Debug tools)

The Debug tab's **Progress** row, after **Inventory**, opens a page that shows what the loaded save has, by area, and
changes it: a chest opened, a Gold Skulltula taken, a piece of heart picked up, a dungeon's map, compass, boss key and
small keys, a boss beaten. It turns the changes into the game's own flag writes while the game runs, so the pause screens,
the game's autosave and its System menu's Save all see them as they would see the real thing. It is a tool for testing and
for putting a save where you want to play; **Debug tools** has to be on, as for every row of the tab. Nothing is written to
a save file by the editor itself.

## Using it

- Debug tab, **Progress**, Enter. Load a save first: without one the page says `Load a save to edit the progress.`
- The first time the page opens it reads your own game files (the same `romfs` folder the menu's game font comes from) on a
  thread of its own, a few seconds, and says `Reading the game's files...` meanwhile. If they cannot be read it says why and
  changes nothing. Longshot carries no list of the game's chests, areas or flags: the lists are made from your files each
  start.
- Arrow keys (or the controller's d-pad) move, Enter opens a list or changes the chosen row, Left and Right change a
  number, **Back** (Esc, the controller's back button, a right click) goes up one list and leaves the page from the top. The mouse chooses a row with
  a click and does what Enter does on a second click; the wheel scrolls.
- **Set all** and **Clear all** (E and Q, or Tab and Shift+Tab; the controller's shoulder buttons; or the two buttons under the list) act on the
  chosen row when it is an area or a category, else on the list you are in. The first press arms it (`Press again: set all`),
  the same key again does it: a mass change is never one press.
- The help box at the right says what Enter does on the chosen row and why a greyed row is greyed; under it the page says
  what the last change did, or why it was refused.

## The sections

| Section | What it holds |
|---|---|
| **Areas** | One card per area (a scene, both ages together), `have of total` over its categories. An area opens to its categories: Chests, Gold Skulltulas, Pieces of Heart, and where the area is a dungeon its Map, Compass, Boss key, Small keys and Boss. A category opens to its entries, each Had or Missing. Set all and Clear all work on an area (everything but its boss), a category and an entry list. |
| **Hearts and rupees** | Hearts (Left and Right add or take one, Set all fills to the game's maximum), Pieces of Heart (add or take one; a fourth makes a heart), Rupees (50 a step, up to the largest wallet Link owns; none: refused). |
| **Bosses** | The bosses as groups: Enter marks one beaten (its whole end set: the death proof, the events its fight plays, the dungeon's quest step, its kill counter, the heart container and the boss key) or not beaten. Set all and Clear all do every boss the game's flag list allows. |
| **Quests** | The quest steps, for looking only: the game's quest manager undoes a step written under it. Marking a boss beaten moves its quest, as the game's own death flow does. |
| **Start place** | The named starting places of the game's maps, by area. Enter takes Link there by the event the Teleport tool sends and lets the game save it (one travel every 8 seconds, never while an event plays or a map loads). A place on the other age's map is greyed, with the reason in the help line: use Switch age first. |

## What a change does, and how it keeps the save whole

- **A chest, Gold Skulltula or piece of heart** sets the flag the game itself writes when the object is opened or taken
  (a chest's `IsTreasureBoxOpen.<placement id>` Bool, a placement's own 64-bit key), and the counters that depend on them
  (the token count, the pieces in hand) are set to agree with the flags, in all the areas, in the same batch.
  The Inventory page's Gold Skulltula Tokens row changes the count alone, not the placed Skulltulas' keys: a save given 100
  tokens there has none of them taken in the world. Use this page for the ones that stay taken; it sets the count to the
  number of keys set, so a count given on the Inventory page is replaced by it at the next edit here.
- **Hearts and pieces** are given through the pouch, as a pickup, never by writing life: the game rewrites life and maximum
  life every frame. The pieces counter is the number of pieces set, modulo four.
- **A boss** group is applied as one batch, so a boss is never half beaten. Clearing it puts its quest at the step before
  the end step, and clears its heart container and boss key. Ganondorf and Ganon only get a kill counter: they are not
  given an ending, which the game writes in a different way.
- **Rupees** are the game's own `CurrentRupee`, capped at the largest wallet Link holds.
- **Refused**, with the reason in the help line: a flag the game's list does not have (a placement the game does not
  declare is left out of the counts, not guessed), a boss whose end set is not in the game's list, a change while the
  last one is still being applied, and anything with no save loaded.

All writes go through the game's own setters, queued on their rings and applied at Link's update, 32 changes at most
each update, in order (`host/oot_progress.c`). A batch is never carried over a stretch of 5 seconds without a Link update
(a map change or the title screen would put it into another save); it stops, and the page says so.

## Switches and the interface

`HOS_OOT_TRACE_PROGRESS=1` logs one line for each change the host applies (the flag's hash, not a name, since the game's
names are not in the host) and a line for each batch that stops. Off by default.

The page uses three `MkwVkHost` calls added in `MKWVK_API_VERSION` 38: `progress_read` (live values of a list of flags, from
any thread), `progress_apply` (queue a batch of changes) and `progress_state` (a batch's answer). The types are in
`gpu/vk/progress_api.h`, the game side in `host/oot_progress.c`, the catalogue and the edits in
`gpu/vk/progress_catalog.h` and `gpu/vk/progress_editor.h`, the page's keys in `gpu/vk/progress_page.h`, its drawing in
`gpu/vk/vk_menu.cpp`.

## Tests

All game-free; each compiles the real source with `-Wall -Wextra -Werror`:

| Test | What it covers |
|---|---|
| `tests/test_progress_catalog.py` | The catalogue and every edit on a small test game written as a `romfs` folder (g++ or clang++) |
| `tests/test_progress_page.py` | The page's keys and navigation on a fake source |
| `tests/test_progress_menu.py` | The row's wiring in `gpu/vk/vk_menu.cpp` |
| `tests/test_oot_progress_host.py` | The host's reads and writes on a flat fake guest memory |
