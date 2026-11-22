// longshot/camera: the camera's state read, then taken for a second (override: moved, turned, its fov), and given back.
// The fake game's camera is the test's (game.camera.set); the game's is the gameplay camera.

import type { FakeGame, Tests } from "@longshot/mod-tools";

const said = (game: FakeGame) => game.logs.map((l) => l.text);
const VIEW = { position: { x: 0, y: 2, z: 5 }, target: { x: 0, y: 1, z: 0 }, fov: 50 };

export default {
  // (UNCONFIRMED in the game: the override's position and fov while the game's own camera runs)
  "the camera is read, taken, moved and given back": async (game, assert) => {
    await game.loadSave("kokiri-start");
    if (!game.isReal)
      game.camera.set(VIEW);
    await game.waitFor(() => said(game).includes("override: off"), 300);
    const lines = said(game);
    assert.match(lines[0], /^camera: the game's, fov (read|unread)$/);
    assert.deepEqual(lines.slice(1), ["override: on", "override: state overridden true", "override: off"]);
  },

  "the view the game draws is the override's while it holds it": { fake: true, run: async (game, assert) => {
    game.enterMap("KokiriForest_Child");
    game.camera.set(VIEW);
    await game.frames(3);
    assert.equal(game.camera.view?.overridden, true);
    assert.deepEqual(game.camera.view?.position, { x: 0, y: 5, z: 5 });
    assert.equal(game.claims.camera, "features/camera");
    await game.frames(10);
    assert.equal(game.camera.view?.fov, 60);
    await game.frames(60);
    assert.equal(game.camera.view?.overridden, false);
    assert.deepEqual(game.claims, {});
  } },

  "no camera (the title screen): nothing is taken": { fake: true, run: async (game, assert) => {
    game.camera.set(null);
    await game.frames(5);
    assert.deepEqual(said(game), []);
  } },
} satisfies Tests;
