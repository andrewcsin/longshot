# UI cases

**A test mod, never to be published.** It holds one small UI tree per rule of `longshot/ui`'s reconciler
([Mods' UI](../../../docs/modding/ui.md)), picked by its setting `case`, which each test sets before the mod starts
(`game.setSetting("case", "keys")`).

Its tests ([test/reconciler.test.ts](test/reconciler.test.ts)) check, through the fake game's UI host (which applies
each batch with the game's host's rules): the first batch's ops; an idle tree sends nothing; keyed children keep their
state and move with `insert` only, and one removed is one `remove`; effects run after the commit and are cleaned up
when their component goes; a component that throws is a fault naming it, and its mount is taken down; hooks out of
order are a fault saying which; `useFrame` runs each frame; `useGame` renders again only when its value changes;
`useSetting` reads, sets and hears a declared setting; a `Slot` filled by a mount shows after its own children; text
typed and submitted into a `TextInput`, and a `List`'s item chosen; a batch the host refuses is a fault and nothing of
it is kept; a `Canvas` draws when it renders and sends its list only when it changed, an `onDraw` that throws is a fault
of the component around it, and past 10,000 commands the draw call throws; an `Image` whose file is not there fails and
keeps its place, and an `Icon` name that is no icon is refused.

Run them from the root of a Longshot checkout (Node 22 or later, after `npm install` in this folder: TSX needs its
`typescript`):

```sh
node modapi/packages/mod-tools/bin/longshot-mod.js test modapi/examples/ui-cases
```

It is TSX, laid out as [the guide](../../../docs/modding/scripting.md#getting-started) says:
[src/main.tsx](src/main.tsx), its tests in `test/*.test.ts`, and `dist/`, built from `src/` and committed (each file's
first line says so): what the game loads from this folder. After changing `src/`, run `npm run build` here and commit
`dist/` with it.
