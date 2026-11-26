# Menu (`system/menu`)

Longshot's Insert menu as a system mod: its tabs, pages and rows, as the renderer declares them
(`longshot/settings-host`), drawn with the mods' UI (`longshot/ui` and its kit). The Insert menu hosts its settings page
as its body; the renderer draws no row of its own (docs/dev/reference/settings-declarations.md, Hosting: the menu's frame).

- `src/main.tsx`: the drawing; `src/view.ts`: the rules it draws by (pure); `src/host.ts`: `longshot/settings-host` with
  its texts in the menu's language; `src/tr.ts` and `src/formats.ts`: the translations (`strings/<lang>.json`), printf
  formats included; `src/credits.ts`: the About page's credits.
- `test/`: its tests, `Longshot.exe mod test game/mods/menu` (also run by `cargo test -p modtool`); `test/menu_rows.json`
  is the menu's every row, written by `tests/test_settings_decls.py --write`.
- `types/`: the API's types, written by `Longshot.exe mod types` (not committed).
