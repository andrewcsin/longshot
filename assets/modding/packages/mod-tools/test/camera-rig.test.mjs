// longshot/camera's rig options in the fake game (lib/fake-input.js's FakeCamera, as api's camera service checks them):
// small mods written to a temporary folder and run in the fake game. near: checked at the call, the view's, and a
// NotAvailableError on a game build without it; drivePlayerFacing the same; collide only with a world to cast against
// (allowRay), the eye kept in front of the first hit. The game's side over a fake guest is
// game/crates/oot's camera tests.
//   node --experimental-vm-modules --test assets/modding/packages/mod-tools/test/   (tests/test_mod_tools.py runs it.) Nothing here
//   comes from the game.

import { test } from "node:test";
import assert from "node:assert/strict";
import fs from "node:fs";
import os from "node:os";
import path from "node:path";
import { FakeGame } from "../lib/index.js";

const tmp = fs.mkdtempSync(path.join(os.tmpdir(), "mod-camera-rig-"));
process.on("exit", () => fs.rmSync(tmp, { recursive: true, force: true }));
let serial = 0;
function mod(main) {
  const dir = path.join(tmp, `mod${++serial}`);
  fs.mkdirSync(dir, { recursive: true });
  fs.writeFileSync(path.join(dir, "mod.json"), JSON.stringify({ id: `local/rig${serial}`, name: "Rig", version: "1.0.0",
    license: "MIT", api: "0.1", runtime: "js", entry: "main.js", game: { builds: ["*"] }, multiplayer: "all",
    permissions: ["state.read", "camera.write"], claims: ["camera"] }));
  fs.writeFileSync(path.join(dir, "main.js"), main);
  return dir;
}
function run(name, dir, body, options = {}) {
  test(name, async () => {
    const game = new FakeGame({ modDir: dir, ...options });
    try {
      await body(game);
    } finally {
      game.stop();
    }
  });
}
const texts = (game) => game.logs.map((l) => l.text);

// (the rig options with a feature of their own)
const OPTIONS = ["near", "drivePlayerFacing", "collide"];
// (the first frame: each rig tried and released, its outcome logged; then the last one kept)
const tries = (rigs, keep) => `
  import camera from "longshot/camera";
  import { has } from "longshot";
  import { update } from "longshot/game";
  import log from "longshot/log";
  let n = 0;
  update.on(() => {
    if (n++ !== 0) return;
    const out = ${JSON.stringify(rigs)}.map((r) => {
      try { camera.override(r).release(); return "took"; } catch (e) { return e.name; }
    });
    log.info(out.join(","));
    log.info("has " + ${JSON.stringify(Object.keys(keep).filter((k) => OPTIONS.includes(k)))}.map((k) => has("camera.override." + k)).join(","));
    camera.override(${JSON.stringify(keep)});
  });
`;

run("near: 0.01 to 10 metres, the view's while the override is on", mod(tries([{ near: 0 }, { near: 10.5 }, { near: 0.01 }],
  { near: 0.2 })), async (game) => {
  await game.frames(2);
  assert.deepEqual(texts(game), ["ArgumentError,ArgumentError,took", "has true"]);
  assert.equal(game.camera.view.near, 0.2);
});

run("near: NotAvailableError on a game build without it", mod(tries([{ near: 0.2 }], {})), async (game) => {
  game.removed.add("camera.override.near");
  await game.frames(2);
  assert.deepEqual(texts(game), ["NotAvailableError", "has "]);
  assert.equal(game.camera.view.near, null, "no near plane: the game's");
});

run("drivePlayerFacing: the view's while the override is on", mod(tries([{ drivePlayerFacing: false }],
  { drivePlayerFacing: true })), async (game) => {
  await game.frames(2);
  assert.deepEqual(texts(game), ["took", "has true"]);
  assert.equal(game.camera.view.drivesPlayerFacing, true);
});

run("drivePlayerFacing: NotAvailableError on a game build without it", mod(tries([{ drivePlayerFacing: true }], {})),
  async (game) => {
    game.removed.add("camera.override.drivePlayerFacing");
    await game.frames(2);
    assert.deepEqual(texts(game), ["NotAvailableError", "has "]);
    assert.equal(game.camera.view.drivesPlayerFacing, false);
  });

// (a wall 2 m in front of the pivot along -z: the eye 4 m behind Link pulled to 1.8 m)
const wall = (from, to) => (to.z < from.z - 2 ? { position: { x: from.x, y: from.y, z: from.z - 2 }, normal: { x: 0, y: 0, z: 1 },
  distance: 2 } : null);
run("collide: the eye in front of the wall between it and Link; refused without a pivot",
  mod(tries([{ collide: true, look: "fixed" }, { collide: true }], { attach: "player", offset: { x: 0, y: 1.5, z: -4 },
    collide: true })), async (game) => {
    game.allowRay(wall).setPlayer({ position: { x: 0, y: 0, z: 0 } });
    await game.frames(2);
    assert.deepEqual(texts(game), ["ArgumentError,took", "has true"]);
    const p = game.camera.view.position;
    assert.ok(Math.abs(p.z + 1.8) < 1e-9 && Math.abs(p.y - 1.5) < 1e-9, JSON.stringify(p));
  });

run("collide: absent while world.ray is", mod(tries([{ collide: true, attach: "player" }], {})), async (game) => {
  await game.frames(2);
  assert.deepEqual(texts(game), ["NotAvailableError", "has "]);
});
