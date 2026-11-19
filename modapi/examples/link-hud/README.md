# Link HUD

Link's hearts and rupees on the HUD, and a window that lists each change of rupees with a button that clears it: the
example of [Mods' UI](../../../docs/modding/ui.md), written in TSX.

What it shows:

- TSX with `"jsx": "react-jsx"` and `"jsxImportSource": "longshot/ui"` ([tsconfig.json](tsconfig.json)); `tsc`
  compiles [src/main.tsx](src/main.tsx) to [main.js](main.js), the file the game runs (both are committed: run
  `npm run build`, or the TypeScript compiler on this folder, after changing the source);
- a custom hook over `useGame`, which reads `player.state()` at each `update` and renders again only when the hearts or
  the rupees change, so an idle HUD sends nothing;
- `mount()` of a `Hud` and of a `Window` (open from the start), `useState`, `useRef`, `useEffect`, a `List` with
  `keyOf`, `render` and `onPress`, a `Button`, style tokens (`color="danger"`, `weight="bold"`);
- `requires` for the three fields it reads, and `longshot-env.d.ts` (`longshot-mod types`) so their types drop `null`.

Its tests ([test/hud.test.js](test/hud.test.js)) read the HUD and the window from the fake game's tree, check that an
idle frame sends no batch and a change sends one op, press the window's buttons and the list's items, and close the
window as the player.

Run them from the root of a Longshot checkout (Node 22 or later):

```sh
node modapi/packages/mod-tools/bin/longshot-mod.js test modapi/examples/link-hud
```

or, in this folder after `npm install`, `npm test` (which compiles first).
