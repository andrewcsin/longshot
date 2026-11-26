# Skip title screen (`system/skip-title`)

A system mod.

Skip title screen starts a launch with the most recent saved game: it presses A on the title screen, its file list
and its Yes as soon as the game waits on each. It does nothing until the game has a save. Skip opening skips the
new-game opening (the story movie and Navi waking Link) and leaves later cutscenes alone.

## Settings and keys

- `skip_title_screen` (toggle, off; Gameplay tab; applies after a restart; legacy id 44).
- `skip_opening` (toggle, off; Gameplay tab; legacy id 52).

Both are kept in `longshot_options.ini`. No keys.

## API and permissions

- `longshot/hooks`, a capture rule at its own sites, under **`hooks.unsafe`**: each button wait's screen name, taken
  natively and read at the next frame (`hooks.captures`). A mod's own sites need the unsafe tier.
- `longshot/input`'s `press`, under **`input.write`**: the presses of A (and moves on the file list).
- `longshot/game`'s `state()`, under **`state.read`**: the mode and the loading flag.
- `longshot/rules`'s `skips`, under **`state.write`**: the opening's two events skipped.
- `longshot/storage`'s `saves.start()` (the newest save and the launcher's slot), `longshot/gfx`'s `renderer().menuOpen`
  (no presses while the Insert menu is open), `longshot/settings`, `longshot/log`.

## Sites and hooks

Its own sites (`sites.toml`): `menu.buttonWait` and `menu.buttonWaitNoDecideAnim`. The machine is `src/machine.ts`.

## Testing

```sh
Longshot.exe mod test game/mods/skip-title
Longshot.exe mod check game/mods/skip-title
```

## Known gaps

- **Choosing a start slot (`HOS_START_SLOT`, the launcher's slot) is not reliable yet.** The file list's open is not
  heard before the list takes a button, so the moves to the chosen slot can come too late and the newest save starts
  instead. Starting the newest save is unaffected.

## Why it is built in

It replaces a native Rust mod, keeping its settings' keys and rows; the launcher's start slot goes through it.
