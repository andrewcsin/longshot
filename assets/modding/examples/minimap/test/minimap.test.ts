// Minimap's tests, against the fake game: actors a test places (game.setActor) are listed from the next frame's serial point,
// so the map shows them a frame later. game.ui.canvas() reads the draw list as the game would draw it, game.ui.image() the
// image as the game's host reads it (with its caps).

import type { FakeGame, Tests } from "@longshot/mod-tools";

const dotsOf = (game: FakeGame) => game.ui.canvas().filter((c) => c.op === "circle").slice(1);   // (the first circle is the map)

export default {
  "the enemies are red dots around Link, the others grey, north up": async (game, assert) => {
    game.enterMap("test-field").setPlayer({ position: { x: 100, y: 0, z: 100 } });
    game.setActor("o", { type: "Enemy_Octorok", life: 8, maxLife: 8, position: { x: 115, y: 0, z: 100 } });   // (east)
    game.setActor("m", { type: "Npc_Mido", life: 4, maxLife: 4, position: { x: 100, y: 0, z: 85 } });         // (north)
    game.setActor("far", { type: "Enemy_Keese", life: 2, maxLife: 2, position: { x: 200, y: 0, z: 100 } });  // (out of range)
    await game.frames(2);
    const dots = dotsOf(game);
    // (the game lists actors first seen in one frame in no defined order: the dots compared sorted, by place then
    // colour, so each one's place and colour is still checked)
    const byPlace = (a: (string | number)[], b: (string | number)[]) =>
      String(a).localeCompare(String(b));
    assert.deepEqual(dots.map((c) => [c.x, c.y, c.fill]).sort(byPlace),
      [[146, 100, "danger"], [100, 54, "#c0c0c0"]].sort(byPlace));
    const link = game.ui.canvas().find((c) => c.op === "path");
    assert.deepEqual(link?.points, [[100, 92], [106, 106], [94, 106]]);
    assert.equal(link?.closed, true);
    assert.equal(game.ui.text(), "1 near");   // (the canvas's "N" is drawn, not a Text node)
    assert.ok(game.ui.canvas().some((c) => c.op === "text" && c.text === "N" && c.align === "center"));
  },

  "a still scene sends nothing; a dot that moves draws the map again": async (game, assert) => {
    game.enterMap("test-field").setPlayer({ position: { x: 0, y: 0, z: 0 } });
    game.setActor("o", { type: "Enemy_Octorok", life: 8, maxLife: 8, position: { x: 3, y: 0, z: 0 } });
    await game.frames(3);
    const commits = game.ui.commits;
    await game.frames(5);
    assert.equal(game.ui.commits, commits, "nothing changed: no batch");
    game.setActor("o", { position: { x: 6, y: 0, z: 0 } });
    await game.frames(2);
    assert.equal(game.ui.commits, commits + 1);
    assert.deepEqual(game.ui.lastBatch?.map((op) => op[0]), ["draw"], "only the draw list is sent again");
    assert.equal(dotsOf(game)[0].x, 100 + Math.round(6 * (92 / 30)));
  },

  "the badge is the mod's own PNG, read with the game's caps": async (game, assert) => {
    game.enterMap("test-field").setPlayer({ position: { x: 0, y: 0, z: 0 } });
    await game.frames(2);
    const badge = game.ui.image("images/badge.png");
    assert.equal(badge.state, "ready");
    assert.deepEqual([badge.width, badge.height, badge.bytes], [48, 48, 48 * 48 * 4]);
    assert.equal(game.ui.find({ type: "Image" }).props.width, 32);
    assert.equal(game.ui.find({ type: "Icon" }).props.name, "check");
    assert.equal(game.ui.text(), "0 near");
  },

  "an enemy near turns the count and the icon to danger": async (game, assert) => {
    game.enterMap("test-field").setPlayer({ position: { x: 0, y: 0, z: 0 } });
    game.setActor("o", { type: "Enemy_Octorok", life: 8, maxLife: 8, position: { x: 0, y: 0, z: -10 } });
    await game.frames(2);
    assert.equal(game.ui.find("1 near").props.color, "danger");
    assert.deepEqual(game.ui.find({ type: "Icon" }).props, { name: "warning", color: "danger", size: 24 });
  },

  "with no Link, nothing is shown": async (game, assert) => {
    await game.frames(2);
    assert.equal(game.ui.hud().length, 0);
  },
} satisfies Tests;
