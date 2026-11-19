# UI cases

**A test mod, never to be published.** It holds one small UI tree per rule of `longshot/ui`'s reconciler
([Mods' UI](../../../docs/modding/ui.md)), picked by its setting `case`, which each test sets before the mod starts
(`game.setSetting("case", "keys")`). Plain JavaScript with `h()`, no build step.

Its tests ([test/reconciler.test.js](test/reconciler.test.js)) check, through the fake game's UI host (which applies
each batch with the game's host's rules): the first batch's ops; an idle tree sends nothing; keyed children keep their
state and move with `insert` only, and one removed is one `remove`; effects run after the commit and are cleaned up
when their component goes; a component that throws is a fault naming it, and its mount is taken down; hooks out of
order are a fault saying which; `useFrame` runs each frame; `useGame` renders again only when its value changes;
`useSetting` reads, sets and hears a declared setting; a `Slot` filled by a mount shows after its own children; text
typed and submitted into a `TextInput`, and a `List`'s item chosen; a batch the host refuses is a fault and nothing of
it is kept.

Run them from the root of a Longshot checkout (Node 22 or later):

```sh
node modapi/packages/mod-tools/bin/longshot-mod.js test modapi/examples/ui-cases
```
