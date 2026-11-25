# Menu (`system/menu`)

Longshot's Insert menu as a system mod: its tabs, pages and rows, as the renderer declares them
(`longshot/settings-host`), drawn with the mods' UI. The renderer hosts its settings page as the menu's body while the
Debug tab's **Menu drawn by mods** row is on (docs/dev/reference/settings-declarations.md).

- `src/main.tsx`: the drawing; `src/view.ts`: the rules it draws by (pure).
- `test/`: its tests, `Longshot.exe mod test game/mods/menu` (also run by `cargo test -p modtool`); `test/menu_rows.json`
  is the menu's every row, written by `tests/test_settings_decls.py --write`.
- `types/`: the API's types, written by `Longshot.exe mod types` (not committed).
