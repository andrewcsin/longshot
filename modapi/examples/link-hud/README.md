# Link HUD

Link's hearts and rupees on the HUD, and a window that lists each change of rupees with a button that clears it: the
example of [Mods' UI](../../../docs/modding/ui.md), written in TSX.

**F7** shows the rupee log and hides it (the key is the mod's setting "Show the rupee log", in its page of the Mods tab).
The window opens without taking the game's input: click it to use it, click outside it to play on with it open, and close
it with its close box or Esc (or F7 while the game has the input).

What it shows:

- TSX with `"jsx": "react-jsx"` and `"jsxImportSource": "longshot/ui"` ([tsconfig.json](tsconfig.json));
  `longshot-mod build` compiles [src/main.tsx](src/main.tsx) to `dist/main.js`, the file the game runs (both are
  committed: run `npm run build` after changing the source, and commit `dist/` with it);
- a custom hook over `useGame`, which reads `player.state()` at each `update` and renders again only when the hearts or
  the rupees change, so an idle HUD sends nothing;
- `mount()` of a `Hud` and of a `Window` (closed at the start: its tree renders and keeps its state, so changes made
  while it is closed are listed), `useState`, `useRef`, `useEffect`, a `List` with `keyOf`, `render` and `onPress`, a
  `Button`, style tokens (`color="danger"`, `weight="bold"`);
- a keybind setting (`"rupee_log"`, F7) and `longshot/input`'s `action()` (permission `input.read`) that opens and
  closes the window by its handle (`isOpen`, `open()`, `close()`); the window has no `focus: true`, so opening it never
  takes the input from the game, the title screen or the game's menus;
- `onClose` as a notice: the player's close has hidden the window already, and the handle says closed;
- `requires` for the three fields it reads and the action, and `longshot-env.d.ts` (`longshot-mod types`) so their types
  drop `null`.

Its tests ([test/hud.test.ts](test/hud.test.ts)) read the HUD and the window from the fake game's tree, check that an
idle frame sends no batch and a change sends one op, open and close the window by its key (`game.input.holdKey("F7")`),
check that the game keeps its input while the window is open until the player clicks it (`game.ui.click`) and gets it
back by a click outside (`game.ui.clickOutside`), press the window's buttons and the list's items, and close the window
as the player (then the key opens it again).

Run them from the root of a Longshot checkout (Node 22 or later, after `npm install` in this folder: TSX needs its
`typescript`):

```sh
node modapi/packages/mod-tools/bin/longshot-mod.js test modapi/examples/link-hud
```

or, in this folder after `npm install`, `npm test` (which compiles `src/` and `test/` on the fly).
