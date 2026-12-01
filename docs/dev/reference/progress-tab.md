# The Progress tab

The player page is [the Progress tab](../../user/graphics-and-controls.md#progress-tab). This page is how it works.

## The catalogue

`assets/progress/catalogue.tsv` is the launcher's (LongshotLauncher `assets/progress/catalogue.tsv`, the same bytes):
words written by hand, in French and English, the MurmurHash3 of the game's flag names and the 64-bit keys of
placements. No game file. The build puts it in the renderer as `progress_catalogue.h`
(`builder/crates/build-compile/src/generated`, as the logo), and `assets/progress` is in the sources a player's build
reads (`build-driver/src/sources.rs` `TREE`).

Its lines (`gpu/vk/progress_track.h` reads them):

- `#chapter N fr en`, `#place key fr en`; `#stat` lines are the launcher's.
- One per thing to do: chapter, place, name, note `reward║needs║detail`, test, needs, English name, English note, area,
  kind (`story`, `quest`, `minigame`, `trade`, `chest`, `heart`, `fairy`, `bean`, `poe`, `skulltula`).
- A test: `bool H D` (done when true), `enum H D END` (at its last step), `min H D N`, `oneof H D V…`, `gs K` (key K or
  K + 2), `key K`, `not TEST`, `TEST/TEST` (either); anything else is never done. D is the value the game starts with.
- Needs: paths `a|b` (one is enough), each requirements `a;b` (all needed), each a choice of tests `a/b`.

`Track::flags()` lists each distinct flag once (593 for the catalogue as it is); the tests are compiled into a flat table
of indices into it, and `Track::update` works the lines out again only when a value changed.

## The live read

`game/oot_tracker.c`, through `MkwVkHost` (version 57):

- `track_read` (`game_track_read`): the values of the catalogue's flags, read through `game/flags.h` on the menu's
  thread, with no guest context, no call into the game and nothing written. A key's place is kept by the caller
  (`at[]`), so a read after the first is one record. -1 while no save is loaded (the pouch manager is not there, as at
  the title), -2 when the Bool container does not read as one; the tab keeps its last list then.
- `track_area` (`game_track_area`): the area Link is in, as the catalogue names areas: the map's name to its first `_`;
  on Hyrule Field's map, which holds Lake Hylia and Lon Lon Ranch, `CaptionData.LocationName` when it names one of them.
  The game writes that field when it saves, so a walk from the lake into the field keeps the lake until the next save.

## The tab

`gpu/vk/progress_tab.h` (plain C++) makes the list; `vk_menu.cpp` `draw_progress` draws it, next to the Mods tab's own
drawing, and `progress_tick` takes its keys.

- **Reads**: only while the tab is drawn, at most every 250 ms (`Tab::kEvery`). Nothing runs while the menu is closed or
  on another tab.
- **The list**: the story's next two steps not done (feasible first), then area by area: Link's first, then those with
  something feasible, then the story's order (`kAreaOrder`, the launcher's `AREA_ORDER`); in an area, by kind, done or
  feasible first, then chapter. What is shown: feasible now, left so far (both up to the current chapter: the first whose
  story is not done), or all of the game with what is done.
- **The value cell** (`Tab::key`): Done; not feasible yet, its needs' first way (or "Later in the story"); a chest's, a
  side quest's, a minigame's or the story's reward; for the rest, what it takes (its needs, night, a price), else the
  start of its detail. A reward the name already says (a Piece of Heart, a Gold Skulltula, a Great Fairy's gift, a bean,
  a Big Poe) is never shown.
- **Language**: the catalogue's French with a menu in French, its English otherwise; the tab's own words are the menu's
  (`menu_i18n.h`).

## Tests

`tests/test_progress_track.py` (the catalogue, each kind of test, the shipped catalogue reads),
`tests/test_progress_tab.py` (the list's order, the three choices, the selection, the value cells),
`tests/test_oot_tracker.py` (the live read and the area on a made-up GameDataMgr).
