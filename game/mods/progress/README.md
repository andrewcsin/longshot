# Progress (`system/progress`)

A window over the game with what the save being played has done and what is left: the story's next steps, then area
by area (the area Link is in first, then those with something feasible, then the story's order), each line marked done
(✓), feasible now (◆) or not yet (○), and one thing to know about it at its right (what it needs, gives or takes). Its
key (F2, or Plus and B on a controller; the player's own in the Controls) opens and closes it; Esc, B or its close box
closes it. Show: what is feasible now (the default), everything left, or all of the game with what is done.

- `data/catalogue.tsv`: the catalogue, the one copy (the crate `progress`, game/crates/progress, reads it too, for the
  modtool ops the launcher calls). Words written by hand in French and English, the game's own flag and enum value
  names, and placement ids; no game file.
- `src/view.ts`: the rules (pure): the catalogue read, the lines' state from the game's values, the list and each
  line's value cell. `src/main.tsx`: the window, read from the game every 0.25 s while it is open (two calls,
  `flags.getMany` and `flags.placements`); nothing runs while it is closed.
- `test/`: its tests, `Longshot.exe mod test game/mods/progress` (also run by `cargo test -p modtool`,
  `progress_passes_its_tests`).
- `strings/`: its own words in the menu's language; the catalogue's lines are in French or English.
