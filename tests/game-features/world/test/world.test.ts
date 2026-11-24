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
    assert.deepEqual(said(game, "ray: "), ["ray: hit ground at y 0.0, Link at y 2.0"]);
  } },

  "world.ray's kinds: a character first, the ground under it without characters; rayAll both": { fake: true, run: async (game, assert) => {
    game.allowRay((from) => [
      { position: { x: from.x, y: 0, z: from.z }, normal: { x: 0, y: 1, z: 0 } },
      { position: { x: from.x, y: 1.5, z: from.z }, normal: { x: 0, y: 1, z: 0 }, kind: "character", actorKey: "7.1" },
    ]);
    game.enterMap("KokiriForest_Child").setPlayer({ position: { x: 1, y: 2, z: 3 } });
    await game.frames(1);
    assert.deepEqual(said(game, "ray"), ["ray: hit character at y 1.5, Link at y 2.0", "ray without characters: hit ground at y 0.0",
      "rayAll: character, ground"]);
  } },

  "without world.ray in the build, the mod asks has() first": { fake: true, run: async (game, assert) => {
    game.enterMap("KokiriForest_Child");
    await game.frames(1);
    assert.deepEqual(said(game, "ray: "), ["ray: not in this build"]);
  } },

  "the shapes: a sphere swept down stops its radius above the ground; one at Link's feet overlaps it": { fake: true, run: async (game, assert) => {
    game.allowShapes((q) => q.overlap
      ? (q.from.y - (q.radius ?? 0) <= 0 ? { position: { x: q.from.x, y: 0, z: q.from.z }, normal: { x: 0, y: 1, z: 0 } } : null)
      : { position: { x: q.from.x, y: 0, z: q.from.z }, normal: { x: 0, y: 1, z: 0 }, center: { x: q.from.x, y: q.radius ?? 0, z: q.from.z } });
    game.enterMap("KokiriForest_Child").setPlayer({ position: { x: 1, y: 0, z: 3 } });
    await game.frames(1);
    assert.deepEqual(said(game, "sphereCast: "), ["sphereCast: hit ground, its centre at y 0.3, Link at y 0.0"]);
    assert.deepEqual(said(game, "overlapSphere: "), ["overlapSphere: ground"]);
  } },

  "without the shapes in the build, the mod asks has() first": { fake: true, run: async (game, assert) => {
    game.enterMap("KokiriForest_Child");
    await game.frames(1);
    assert.deepEqual(said(game, "shapes: "), ["shapes: not in this build"]);
  } },

  // (the ground under Link: a ray from a metre above his feet to ten below hits where he stands, in his house at the
  // start. A build without the game's ray query skips it)
  "world.ray in the game finds the floor at Link's feet": { game: true, run: async (game, assert) => {
    if (!game.hasFeature("world.ray"))
      return game.skip("has(\"world.ray\") is false: this build has no ray query");
    await game.loadSave("kokiri-start");
    const line = await game.waitFor(() => said(game, "ray: ")[0], 120);
    const m = /^ray: hit ground at y (-?[\d.]+), Link at y (-?[\d.]+)$/.exec(line);
    assert.ok(m, line);
    assert.ok(Math.abs(Number(m![1]) - Number(m![2])) <= 0.3, line);
  } },

  // (a sphere of 0.3 m swept down from Link's chest stops with its centre 0.3 m above the floor he stands on, and one at
  // his feet touches the floor: the 2026-11-23 runs. A build without the game's shape query skips it)
  "the shapes in the game: a sphere onto the floor at Link's feet, and one overlapping it": { game: true, run: async (game, assert) => {
    if (!game.hasFeature("world.sphereCast"))
      return game.skip("has(\"world.sphereCast\") is false: this build has no shape query");
    await game.loadSave("kokiri-start");
    const line = await game.waitFor(() => said(game, "sphereCast: ")[0], 120);
    const m = /^sphereCast: hit ground, its centre at y (-?[\d.]+), Link at y (-?[\d.]+)$/.exec(line);
    assert.ok(m, line);
    assert.ok(Math.abs(Number(m![1]) - Number(m![2]) - 0.3) <= 0.15, line);
    const over = await game.waitFor(() => said(game, "overlapSphere: ")[0], 60);
    assert.ok(/\bground\b/.test(over), over);
  } },
} satisfies Tests;
