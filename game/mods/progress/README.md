# Progress (`system/progress`)

A window over the game with what the save being played has done and what is left, as an atlas: the story and the
areas on the left (Link's first), each with its bar and one mark (✓ when done, "here" for Link's); the area chosen on
the right, kind by kind, what is feasible first (◆), then what is not yet (a padlock), then what is done (✓), each line
with the one thing to know about it; the line chosen in full below. The header has the totals (Gold Skulltulas and
Pieces of Heart among them), Show (feasible now, what is left so far, or all) and the kinds of reward shown, both kept
between openings. Its key (F2, or Plus and B on a controller; the player's own: the key on the Gameplay tab, the chord in the Mods tab) opens and closes it;
Esc, B or its close box closes it. Show and the rewards row are controls of the header (the mouse, or the controller's
focus): a focused window gets no other action than the one that closes it, so they have no key of their own.

- `data/catalogue.tsv`: the catalogue, the one copy (the crate `progress`, game/crates/progress, reads it too, for the
  modtool ops the launcher calls). Words written by hand in French and English, the game's own flag and enum value
  names, and placement ids; no game file.
- `src/view.ts`: the rules (pure): the catalogue read (a part at a time), the lines' state from the game's values, the
  atlas's areas and groups, each line's value cell. `src/main.tsx`: the window. The catalogue is read at most 2 ms a
  frame as the mod starts. The game's values are read whole (`flags.getMany`, `flags.placements`) at a save's load, a
  map's and a place checked (`items.checked`), and kept up to date by `flagsChanged` on the catalogue's flags between;
  open, the window looks at them every 0.25 s; closed, nothing runs. Inside Hyrule Field, Link's area (the lake, the
  ranch or the field) is the one of the catalogue's line placed nearest him (`content.read.placements`): the game keeps
  no place of his to read there, its own place volumes only showing a banner.
- `test/`: its tests, `Longshot.exe mod test game/mods/progress` (also run by `cargo test -p modtool`,
  `progress_passes_its_tests`).
- `strings/`: its own words in the menu's language; the catalogue's lines are in French or English.
