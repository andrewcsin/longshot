# progress

The Progress catalogue, read once for the two places that show it: the `system/progress` mod's window in the game
(which reads the live flags itself, from the same file) and the modtool ops `save_progress` and `save_progress_mark`,
which the launcher calls to show a save slot's progress and to mark a line done while the game is closed.

- `catalogue.tsv` (in `game/mods/progress/data/`, one copy): words written by hand in French and English, the game's
  own flag names and enum value names, and the 64-bit ids of placements; no game file.
- A test (column 5), the needs (column 6) and the effects (column 11) name a flag or an enum value by its name, read as
  its MurmurHash3 (x86, 32 bits, seed 0, as the game hashes its names); a token made only of digits is a number.
- Used by modtool (its ops `save_progress` and `save_progress_mark`); the `system/progress` mod reads the same file in
  TypeScript (`game/mods/progress/src/view.ts`), with the same rules. Tests: `cargo test -p progress` (synthetic
  saves, no game data).
- `Save::read` reads a `progress.sav` (header, the table of (hash, value) pairs in 33 sections, the data, then the list
  of 64-bit keys ended by 0; the game keeps no checksum); `complete` writes a line done as the game would have it.
