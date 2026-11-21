// Enemy Names' tests, against the fake game: actors a test places (game.setActor) are spawned at the next frame's poll,
// so a label is mounted a frame after; game.ui.worlds() is each World root as the game's host places it this frame,
// through the fake camera (game.camera: from (0, 1.6, 3) toward (0, 1, 0), 50 degrees, 16:9 unless a test sets it).

import type { FakeGame, Tests, UiWorld } from "@longshot/mod-tools";

const labels = (game: FakeGame) => game.ui.worlds().map((w) => game.ui.text(w.root));
// (the actor a World root follows, its handle's id and generation; null for a point)
const followed = (w: UiWorld) => (w.at !== null && "actor" in w.at ? w.at.actor : null);

export default {
  "a name over each enemy near Link, from its type, with its health": async (game, assert) => {
    game.enterMap("test-field");
    game.setActor("a", { type: "Enemy_Peahat_Larva", life: 4, maxLife: 8, position: { x: 1, y: 0, z: -4 } });
    game.setActor("b", { type: "Enemy_DekuBaba", life: null, maxLife: null, position: { x: -2, y: 0, z: -6 } });
    game.setActor("c", { type: "Enemy_ReDead", life: 40, maxLife: 40, position: { x: 0, y: 0, z: -8 } });
    game.setActor("npc", { type: "Npc_Mido", life: 4, maxLife: 4, position: { x: 0, y: 0, z: -3 } });
    await game.frames(3);
    assert.deepEqual(labels(game).sort(), ["Deku Baba", "Peahat Larva", "ReDead"]);
    const larva = game.ui.worlds().find((w) => game.ui.text(w.root) === "Peahat Larva");
    if (!larva)
      throw new Error("no label for the Peahat Larva");
    const bar = game.ui.find({ type: "Progress" }, { within: larva.root });
    assert.equal(bar.props.value, 4);
    assert.equal(bar.props.max, 8);
    assert.equal(game.ui.findAll({ type: "Progress" }).length, 2, "no bar for an enemy whose health is unknown");
    assert.ok((followed(larva)?.id ?? 0) >= 1, "it follows the actor (its handle), not a point");
    assert.deepEqual(larva.offset, { x: 0, y: 1.5, z: 0 });
  },

  "the host places each label over its enemy, and follows it with no new batch": async (game, assert) => {
    game.enterMap("test-field");
    game.setActor("a", { type: "Enemy_Octorok", life: 8, maxLife: 8, position: { x: 0, y: -0.5, z: -5 } });
    await game.frames(3);
    let [w] = game.ui.worlds();
    assert.ok(w.visible);
    assert.ok(Math.abs(w.x - 960) < 0.5, `centred across the picture (x ${w.x})`);
    assert.ok(w.y > 0 && w.y < 1080);
    const commits = game.ui.commits;
    game.setActor("a", { position: { x: 2, y: -0.5, z: -5 } });
    await game.frames(2);
    [w] = game.ui.worlds();
    assert.ok(w.visible && w.x > 1100, `moved right with the enemy (x ${w.x})`);
    assert.equal(game.ui.commits, commits, "the mod sent nothing: the host followed the actor");
    assert.equal(w.occlude, "depth", "drawn in the scene, cut by what is in front of it");
    assert.deepEqual(w.point, { x: 2, y: 1, z: -5 }, "standing 1.5 m over the enemy's feet, where it is now");
  },

  "a label goes when its enemy leaves the range, is defeated or is removed": async (game, assert) => {
    game.enterMap("test-field");
    game.setActor("a", { type: "Enemy_Octorok", life: 8, maxLife: 8, position: { x: 0, y: 0, z: -5 } });
    game.setActor("b", { type: "Enemy_Keese", life: 2, maxLife: 2, position: { x: 1, y: 0, z: -5 } });
    game.setActor("c", { type: "Enemy_Tektite", life: 4, maxLife: 4, position: { x: -1, y: 0, z: -5 } });
    await game.frames(3);
    assert.equal(game.ui.worlds().length, 3);
    game.setActor("a", { position: { x: 0, y: 0, z: -30 } });   // (past 25 m of Link)
    game.damage({ target: "b", hit: 2 });
    game.removeActor("c");
    await game.frames(3);
    assert.deepEqual(labels(game), []);
  },

  "a label behind the camera is hidden by the host": async (game, assert) => {
    game.enterMap("test-field");
    game.setActor("a", { type: "Enemy_Octorok", life: 8, maxLife: 8, position: { x: 0, y: 0, z: 10 } });
    await game.frames(3);
    const [w] = game.ui.worlds();
    assert.ok(w && !w.visible, "mounted (within 25 m of Link) but not shown: it is behind the camera");
  },

  "health changes send the label again; nothing else does": async (game, assert) => {
    game.enterMap("test-field");
    game.setActor("a", { type: "Enemy_Octorok", life: 8, maxLife: 8, position: { x: 0, y: 0, z: -5 } });
    await game.frames(3);
    const idle = game.ui.commits;
    await game.frames(5);
    assert.equal(game.ui.commits, idle, "an idle frame sends no batch");
    game.damage({ target: "a", hit: 6 });
    await game.frames(2);
    const bar = game.ui.find({ type: "Progress" });
    assert.equal(bar.props.value, 2);
    assert.equal(bar.props.color, "danger");
  },

  "at most 32 labels, the nearest, among hundreds of actors": async (game, assert) => {
    game.enterMap("test-field");
    // (Link stands at the origin in the fake game: 40 enemies 1 m apart in a line ahead of him, and 300 others)
    for (let i = 0; i < 40; i++)
      game.setActor("e" + i, { type: "Enemy_Keese", life: 2, maxLife: 2, position: { x: 0, y: 0, z: -1 - i * 0.5 } });
    for (let i = 0; i < 300; i++)
      game.setActor("o" + i, { type: i % 2 ? "Npc_Mido" : "Obj_Pot", life: null, maxLife: null,
        position: { x: (i % 20) - 10, y: 0, z: -(i / 20) } });
    await game.frames(3);
    const worlds = game.ui.worlds();
    assert.equal(worlds.length, 32);
    assert.ok(worlds.every((w) => game.ui.text(w.root) === "Keese"), "enemies only");
    assert.equal(new Set(worlds.map((w) => followed(w)?.id)).size, 32, "one label an enemy");
  },

  "no Link, no labels": async (game, assert) => {
    game.setActor("a", { type: "Enemy_Octorok", life: 8, maxLife: 8, position: { x: 0, y: 0, z: -5 } });
    await game.frames(3);
    assert.deepEqual(game.ui.worlds(), []);
  },

  "without ui.hud the mod cannot mount its labels": async (game, assert) => {
    game.revoke("ui.hud");
    game.enterMap("test-field");
    game.setActor("a", { type: "Enemy_Octorok", life: 8, maxLife: 8, position: { x: 0, y: 0, z: -5 } });
    await assert.rejects(game.frames(3), /PermissionError/);
  },

  "once a second the log says the enemies listed, near Link and labelled": async (game, assert) => {
    game.enterMap("test-field");
    game.setActor("a", { type: "Enemy_Octorok", life: 8, maxLife: 8, position: { x: 0, y: 0, z: -5 } });
    game.setActor("b", { type: "Enemy_Keese", life: 2, maxLife: 2, position: { x: 0, y: 0, z: -60 } });
    game.setActor("npc", { type: "Npc_Mido", life: 4, maxLife: 4, position: { x: 0, y: 0, z: -3 } });
    await game.frames(70);
    const said = game.logs.map((l) => l.text).filter((t) => t.startsWith("enemies: "));
    assert.equal(said.length, 2, `the first frame's, then one a second later (${said.join(" | ")})`);
    assert.equal(said[1], "enemies: listed 2, near 1, labels 1");
  },
} satisfies Tests;
