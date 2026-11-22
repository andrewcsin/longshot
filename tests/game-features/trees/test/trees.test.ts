// content.tree's new nodes (assets/modding/docs/behaviour.md#new-nodes): the tree's files the content stage makes, and in the
// game the copy of the Octorok whose tree has them spawned, watched and left.

import type { FakeGame, Tests } from "@longshot/mod-tools";

const ASK = "Ma4f642d0.Ask", TREE = "Ma4f642d0_Hop.action.root";
const said = (game: FakeGame, prefix: string) => game.logs.filter((l) => l.text.startsWith(prefix)).map((l) => l.text);

export default {
  "the tree's new nodes go into its changes, the actor's tree slot names it": { fake: true, run: async (game, assert) => {
    await game.start();
    const c = game.content!;
    assert.equal(c.error, null);
    const t = c.outputs[`trees/${TREE}.json`] as unknown as { add: { id: string }[]; patch: { op: string }[] };
    assert.deepEqual(t.add.map((n) => n.id), ["Start", "Push"]);
    assert.deepEqual(t.patch.map((o) => o.op), ["root"]);
    assert.ok(Object.keys(c.outputs).some((f) => f.startsWith("packs/Enemy_Ma4f642d0_Hopper")), Object.keys(c.outputs).join(", "));
    // (with longshot-mod types --game's tree schema beside mod.json, the fake game checks the nodes as the game does)
    assert.deepEqual(c.problems.filter((p) => p.startsWith("tree ")), []);
  } },

  // (UNCONFIRMED in the game: no game run has loaded a tree with new nodes yet. What it confirms:
  //  - the content stage made the schema and the pack (the log: "the game's tree schema made", no "is not added");
  //  - the Hopper is made and stays (its tree loads: no crash, and no NULL node: the class was found);
  //  - its new sequence runs the hop, then the Octorok's own behaviour (it rose; it is still there);
  //  - a map change and back with it in the map (no crash: the tree's node arrays sized right))
  "a Hopper spawned in Kokiri Forest: made, hops, stays; the map changed and back": { game: true, timeout: 3600,
    run: async (game, assert) => {
      await game.loadSave("kokiri-start");
      const made = game.waitFor(() => said(game, "hopper: ").length > 0, 1200);
      game.setFlag(ASK, 1);
      await made;
      assert.deepEqual(said(game, "hopper: "), ["hopper: made"]);
      await game.waitFor(() => said(game, "hopper there").length > 0, 600);
      assert.deepEqual(said(game, "hopper there"), ["hopper there: true"]);
      const rose = Number(said(game, "hopper rose ")[0].slice("hopper rose ".length));
      assert.ok(rose > 0.2, `it rose ${rose} m: the hop's node ran (or the class's push does not move an Octorok)`);
      await game.teleport("LostWood_Child");
      await game.teleport("KokiriForest_Child");
      assert.ok(game.player() !== null, "the game runs after the map changed twice");
    } },
} satisfies Tests;
