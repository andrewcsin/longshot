# Custom Enemy

An example of the actor kit ([docs/modding/content.md](../../../docs/modding/content.md#components) and
[docs/modding/behaviour.md](../../../docs/modding/behaviour.md)): a new enemy made of the game's Octorok, with its own
life, drop, behaviour tree and a behaviour written in TypeScript.

- [src/content.ts](src/content.ts) (mod.json's `content`) declares the **Brave Octorok**, `Enemy_M08263cb7_Brave`:
  - its life three times the Octorok's (`components.Life`, a path through the file the life component names, and a
    relative value, `{ $mul: 3 }`);
  - its drop: three blue rupees in place of a green one (`components.Drop`, three files down);
  - its behaviour tree, a copy of the Octorok's (`tree()`), in its main slot (`components.BSA`), with two new nodes
    (`add`): a sequence its first command now starts at, of a hop (one of the game's OneShot classes, an upward push)
    and then what the command ran before. The tree's own nodes and parameters are the game's data, which this
    repository does not hold; put your changes of them in `TWEAKS`;
  - its name, "Brave Octorok" (`text()`);
  - the mod's scripted component `custom-enemy.Flee` on every one (`scripts`).
- [src/flee.ts](src/flee.ts) is that component: below half its life, an enemy runs from Link for three seconds
  (`actors.write`'s `setVelocity`, every frame), with a state of its own each.
- [src/main.ts](src/main.ts) imports it, which declares it, and since the game places no Brave Octorok of its own, asks
  for one 3 s after Link enters a map, 8 m from him ([spawning](../../../docs/modding/actors.md#spawning): `spawn({ type:
  ":Brave", ... })`, the mod's own actor by its id, under `actors.spawn`); the game takes it with its map.

`longshot-mod types --game <your dump>` writes `longshot-components.d.ts` and `longshot-ainb-schema.txt` from your own
game, and the `components` above are then checked by TypeScript and the fake game, and the tree's new nodes by the fake
game as the game checks them: they are made of your game files, so they stay out of git and out of the package.

`longshot-mod test` runs [test/custom-enemy.test.ts](test/custom-enemy.test.ts) in the fake game: the content stage's
files, then the component's dispatch. None of it has been run in the game yet: what a game run must confirm is in
[docs/dev/reference/actor-components.md](../../../docs/dev/reference/actor-components.md#what-a-game-run-has-to-confirm),
and for the tree's new nodes in
[docs/dev/reference/behaviour-trees.md](../../../docs/dev/reference/behaviour-trees.md#what-a-game-run-has-to-confirm).

There is nothing to build: the game compiles `src/` as it loads it, as the fake game does in the tests.
