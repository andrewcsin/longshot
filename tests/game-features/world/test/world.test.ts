// Where Link is: player.setPosition and the teleport (the setup API's, as a test reaches a place), and world.ray.

import type { FakeGame, Tests } from "@longshot/mod-tools";

const said = (game: FakeGame, prefix: string) => game.logs.filter((l) => l.text.startsWith(prefix)).map((l) => l.text);
const near = (a: { x: number; y: number; z: number }, b: { x: number; y: number; z: number }, by: number) =>
  Math.hypot(a.x - b.x, a.z - b.z) <= by;

export default {
  // (UNCONFIRMED in the game: player.setPosition, through Link's controller)
  "player.setPosition moves Link, and the mod sees him there": async (game, assert) => {
    await game.loadSave("kokiri-start");
    await game.frames(2);
    const from = game.player()!.position;
    const to = { x: from.x + 2, y: from.y, z: from.z };
    await game.setPosition(to);
    await game.waitFor(() => near(game.player()!.position, to, 0.5), 120);
    await game.waitFor(() => said(game, "at ").length >= 2, 60);
  },

  "teleport takes Link to another map": { timeout: 3600, run: async (game, assert) => {
    await game.loadSave("kokiri-start");
    await game.teleport("HyruleField_Child");
    assert.equal(game.state().map, "HyruleField_Child");
    assert.equal(game.state().mode, "play");
    assert.ok(game.player() !== null);
  } },

  "world.ray finds the ground under Link": { fake: true, run: async (game, assert) => {
    game.allowRay((from) => ({ position: { x: from.x, y: 0, z: from.z }, normal: { x: 0, y: 1, z: 0 } }));
    game.enterMap("KokiriForest_Child").setPlayer({ position: { x: 1, y: 2, z: 3 } });
    await game.frames(1);
    assert.deepEqual(said(game, "ray: "), ["ray: hit at y 0.0"]);
  } },

  "without world.ray in the build, the mod asks has() first": { fake: true, run: async (game, assert) => {
    game.enterMap("KokiriForest_Child");
    await game.frames(1);
    assert.deepEqual(said(game, "ray: "), ["ray: not in this build"]);
  } },

  // (UNCONFIRMED in the game: world.ray. has("world.ray") is false until the game's ray cast is enabled)
  "world.ray in the game": { game: true, run: async (game, assert) => {
    if (!game.hasFeature("world.ray"))
      return game.skip("has(\"world.ray\") is false: the game's ray cast is not enabled in this build");
    await game.loadSave("kokiri-start");
    const line = await game.waitFor(() => said(game, "ray: ")[0], 120);
    assert.match(line, /^ray: hit at y -?\d/);
  } },
} satisfies Tests;
