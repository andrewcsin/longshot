# Chest Swap

Two places give other items than the game's: the smallest randomizer. The mod sets a reward table once, at its start,
and the game applies it itself where it sets up each placement's drop; no code of the mod runs when a chest is opened.

What it shows:

- **rewards** of `longshot/rules` ([Rules](../../../docs/modding/rules.md#rewards)): `rewards.add({ where: { location },
  give: { item } })`, a place by its `location` as `items.checked` names it;
- the **claim** `items.rewards`: the first reward takes it, the manifest's `claims` names it so two randomizers are kept
  from loading together, and another mod's call is refused with `ClaimError`;
- rewards reaching the game at the end of the frame they are set in, and going when the mod stops;
- `"multiplayer": "all"`: a mod with `state.write` changes the game for everyone in a room.

The two ids in [src/main.ts](src/main.ts) are made up for the example: a randomizer takes its places from the checks it
hears (`items.checked`), never from the game's files. Its tests ([test/swap.test.ts](test/swap.test.ts)) ask the fake
game's `dropFor()` what a place gives. Run them from the root of a Longshot checkout (Node 22.13 or later, which compiles
TypeScript itself; or `npm test` here after `npm install`):

```sh
node modapi/packages/mod-tools/bin/longshot-mod.js test modapi/examples/chest-swap
```

It is TypeScript, laid out as [the guide](../../../docs/modding/scripting.md#getting-started) says:
[src/main.ts](src/main.ts), its tests in `test/*.test.ts`, and `dist/`, built from `src/` and committed (each file's
first line says so): what the game loads from this folder. After changing `src/`, run `npm run build` here and commit
`dist/` with it.

In the game, the reward replaces the drop's actor name where the game reads it from the placement, as the chest's actor
is created; that is read from the game's code and not yet run ([docs/dev/reference/items.md](../../../docs/dev/reference/items.md#what-a-placement-gives)).
