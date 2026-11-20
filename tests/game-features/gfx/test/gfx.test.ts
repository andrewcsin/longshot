// longshot/gfx: a screen effect (gfx.shader) and world shapes (gfx.world). The fake game keeps what the renderer is
// given (game.gfx); in the game, the renderer answers the effect's state.

import type { FakeGame, Tests } from "@longshot/mod-tools";

const said = (game: FakeGame, prefix: string) => game.logs.filter((l) => l.text.startsWith(prefix)).map((l) => l.text);

export default {
  // (UNCONFIRMED in the game: the effect's state on this PC's renderer, and the world layer drawn)
  "the effect is made, read and switched off; the world shapes are made": async (game, assert) => {
    await game.loadSave("kokiri-start");
    const line = await game.waitFor(() => said(game, "effect: ").find((t) => / at /.test(t)), 120);
    assert.match(line, /^effect: (waiting|running|stopped|unsupported) at afterUpscale, on$/);
    assert.deepEqual(said(game, "effect: off"), ["effect: off after setEnabled(false)"]);
    assert.deepEqual(said(game, "world: "), ["world: ring and label made"]);
    assert.deepEqual(game.faults, []);
  },

  "the renderer is given the effect with its params": { fake: true, run: async (game, assert) => {
    await game.start();
    await game.frames(1);
    const [e] = game.gfx.effects;
    assert.equal(e.shader, "effects/sepia.glsl");
    assert.equal(e.at, "afterUpscale");
    assert.deepEqual(e.params.tint, [1.07, 0.74, 0.43]);
    game.gfx.report(e, { state: "running", gpuMs: 0.2 });
    await game.frames(30);
    assert.deepEqual(said(game, "effect: running"), ["effect: running at afterUpscale, on"]);
    assert.equal(game.gfx.effects[0].enabled, false);
    assert.ok(Math.abs(game.gfx.effects[0].params.amount[0] - 0.9) < 1e-9);
  } },

  "the ring and the label follow Link": { fake: true, run: async (game, assert) => {
    game.enterMap("KokiriForest_Child").setPlayer({ position: { x: 0, y: 0, z: 0 } });
    await game.frames(2);
    const kinds = game.gfx.world.shapes.map((s) => s.kind).sort();
    assert.deepEqual(kinds, ["billboard", "circle"]);
    game.setPlayer({ position: { x: 5, y: 0, z: 0 } });
    await game.frames(2);
    const ring = game.gfx.world.shapes.find((s) => s.kind === "circle")!;
    assert.equal(ring.a.x, 5);
    assert.equal(game.gfx.world.shapes.find((s) => s.kind === "billboard")!.text, "Link");
  } },
} satisfies Tests;
