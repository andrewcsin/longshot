// longshot/actors' readings of who holds what, in the fake game (lib/fake-game.js, as host/modapi/actors.c over
// host/game/actors.c's poll makes them): small mods written to a temporary folder and run in the fake game. The lift
// events' lifter (the actor the liftable's link names, by the list; null for none, and null on a build without the
// feature); info's target and behaviour, the same way; despawn (actors.remove): an actor of the game's taken away at the
// next frame, never Link, nor one the game holds. The game's side over a fake guest is tests/test_game_actors.py's and
// tests/test_game_spawn.py's.
//   node --experimental-vm-modules --test assets/modding/packages/mod-tools/test/   (tests/test_mod_tools.py runs it.) Nothing here
//   comes from the game.

import { test } from "node:test";
import assert from "node:assert/strict";
import fs from "node:fs";
import os from "node:os";
import path from "node:path";
import { FakeGame } from "../lib/index.js";

const tmp = fs.mkdtempSync(path.join(os.tmpdir(), "mod-actors-"));
process.on("exit", () => fs.rmSync(tmp, { recursive: true, force: true }));
let serial = 0;
function mod(main, permissions = ["state.read", "actors.read"]) {
  const dir = path.join(tmp, `mod${++serial}`);
  fs.mkdirSync(dir, { recursive: true });
  fs.writeFileSync(path.join(dir, "mod.json"), JSON.stringify({ id: `local/actors${serial}`, name: "Actors",
    version: "1.0.0", license: "MIT", api: "0.1", runtime: "js", entry: "main.js", game: { builds: ["*"] },
    multiplayer: "all", permissions }));
  fs.writeFileSync(path.join(dir, "main.js"), main);
  return dir;
}
function run(name, dir, body) {
  test(name, async () => {
    const game = new FakeGame({ modDir: dir });
    try {
      await body(game);
    } finally {
      game.stop();
    }
  });
}
const texts = (game) => game.logs.map((l) => l.text);

const LIFTS = `
  import { lifted, thrown, dropped, info } from "longshot/actors";
  import log from "longshot/log";
  const by = (e) => e.lifter === null ? "none" : info(e.lifter).type;
  lifted.on((e) => log.info("lifted " + e.type + " by " + by(e)));
  thrown.on((e) => log.info("thrown " + e.type + " by " + by(e)));
  dropped.on((e) => log.info("dropped " + e.type + " by " + by(e)));
`;
const lifting = async (game) => {
  game.enterMap("KokiriForest_Child").setActor("link", { type: "Player", life: 12, maxLife: 12 })
    .setActor("pot", { type: "Obj_Pot", lift: "free" });
  await game.frames(1);
  game.setActor("pot", { lift: "carried", lifter: "link" });
  await game.frames(1);
  game.setActor("pot", { lift: "thrown" });
  await game.frames(1);
  game.setActor("pot", { lift: "carried", lifter: null });
  await game.frames(1);
  game.setActor("pot", { lift: "putDown", lifter: "gone" });   // (a key the list does not have: none)
  await game.frames(1);
};

run("the lift events name their lifter, the actor the liftable's link names, or none", mod(LIFTS), async (game) => {
  await lifting(game);
  assert.deepEqual(texts(game), ["lifted Obj_Pot by Player", "thrown Obj_Pot by Player", "lifted Obj_Pot by none",
    "dropped Obj_Pot by none"]);
});

run("on a build without actors.lifted.lifter, lifter reads null", mod(LIFTS), async (game) => {
  game.removeFeature("actors.lifted.lifter");
  await lifting(game);
  assert.deepEqual(texts(game), ["lifted Obj_Pot by none", "thrown Obj_Pot by none", "lifted Obj_Pot by none",
    "dropped Obj_Pot by none"]);
});

const SIGHTS = `
  import { list, info } from "longshot/actors";
  import { update } from "longshot/game";
  import log from "longshot/log";
  update.on(() => {
    for (const a of list({ type: "Enemy_Octorok" }))
      log.info((a.target === null ? "none" : info(a.target).type) + " " + a.behaviour);
  });
`;
const sights = async (game) => {
  game.enterMap("KokiriForest_Child").setActor("link", { type: "Player", life: 12, maxLife: 12 })
    .setActor("oct", { type: "Enemy_Octorok", life: 8, maxLife: 8, target: "link", behaviour: "chase" });
  await game.frames(2);
  game.setActor("oct", { target: "gone", behaviour: null });
  await game.frames(2);   // (update reads the list of the frame's start: the change shows a frame later)
};

run("info's target names the actor it has in its sights, behaviour what it does; null for none", mod(SIGHTS),
  async (game) => {
    await sights(game);
    assert.deepEqual(texts(game), ["Player chase", "Player chase", "none null"]);
  });

run("on a build without actors.info.target and actors.info.behaviour, both read null", mod(SIGHTS), async (game) => {
  game.removeFeature("actors.info.target", "actors.info.behaviour");
  await sights(game);
  assert.deepEqual(texts(game), ["none null", "none null", "none null"]);
});

const DESPAWN = `
  import { list, despawn, removed } from "longshot/actors";
  import { update } from "longshot/game";
  import log from "longshot/log";
  let done = false;
  removed.on((e) => log.info("removed " + e.type));
  update.on(() => {
    const all = list();
    if (done || all.length < 5) return;
    done = true;
    const by = (t) => all.find((a) => a.type === t).actor;
    const r = [despawn(by("Enemy_Octorok")), by("Obj_Pot").despawn({ fade: true, respawn: false }), despawn(by("Obj_Box")),
      despawn(by("Obj_Jar")), despawn(by("Enemy_Octorok"), { fade: true })];
    try { despawn(by("Player")); r.push("took"); } catch (e) { r.push(e.name); }
    log.info("despawn " + r.join(","));
  });
`;
const scene = (game) => game.enterMap("KokiriForest_Child").setActor("link", { type: "Player", life: 12, maxLife: 12 })
  .setActor("oct", { type: "Enemy_Octorok", life: 8, maxLife: 8 }).setActor("pot", { type: "Obj_Pot", lift: "free" })
  .setActor("box", { type: "Obj_Box" }).setActor("jar", { type: "Obj_Jar", lift: "carried" }).holdActor("box");
const REMOVER = ["state.read", "actors.read", "actors.remove"];

run("despawn takes the game's actors away at the next frame; Link, held and carried ones are not", mod(DESPAWN, REMOVER),
  async (game) => {
    scene(game);
    await game.frames(4);
    assert.deepEqual(texts(game), ["despawn true,true,false,false,true,ArgumentError", "removed Enemy_Octorok",
      "removed Obj_Pot"]);
    assert.deepEqual(game.despawned.map((d) => [d.key, d.fade, d.respawn]), [["oct", false, null], ["pot", true, false]]);
  });

const ONE = `
  import { list, despawn } from "longshot/actors";
  import { update } from "longshot/game";
  import log from "longshot/log";
  update.on(() => {
    const a = list({ type: "Enemy_Octorok" })[0];
    if (a) try { despawn(a.actor); log.info("took"); } catch (e) { log.info(e.name); }
  });
`;
run("despawn in a co-op room is NotAvailableError", mod(ONE, REMOVER), async (game) => {
  scene(game).setCoopRoom(true);
  await game.frames(2);
  assert.deepEqual(texts(game), ["NotAvailableError"]);
  assert.deepEqual(game.despawned, []);
});

run("despawn without actors.remove is a PermissionError", mod(ONE), async (game) => {
  scene(game);
  await game.frames(2);
  assert.deepEqual(texts(game), ["PermissionError"]);
});

run("despawn outside play answers false, and asks nothing", mod(DESPAWN, REMOVER), async (game) => {
  scene(game).setState({ mode: "title" });
  await game.frames(3);
  assert.deepEqual(texts(game), ["despawn false,false,false,false,false,ArgumentError"]);
  assert.deepEqual(game.despawned, []);
});

test("setActor's lifter and target are an actor's key or null, behaviour a name or null", () => {
  const game = new FakeGame({ modDir: mod("") });
  try {
    assert.throws(() => game.setActor("pot", { lifter: 3 }), /lifter is the key/);
    assert.throws(() => game.setActor("oct", { target: {} }), /target is the key/);
    assert.throws(() => game.setActor("oct", { behaviour: "" }), /behaviour is the name/);
  } finally {
    game.stop();
  }
});
