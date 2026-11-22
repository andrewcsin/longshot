// The fake game's actors.spawn and actors.remove (lib/fake-game.js, as host/modapi/spawn.c over host/game/spawn.c makes
// them; tests/test_game_spawn.py runs it with Node 22 or later): small mods written to a temporary folder and run in the
// fake game. The checks at the call, the Promise settled with the list's key at the frame after the call's (made, taken
// and listed), null when the game makes none or outside play, remove() of its own only, the game removing it, a map
// change and a stop taking what it spawned, the limits, NotAvailableError in a co-op room, PermissionError without
// actors.spawn, and lint's rule that a mod with it is not "local".
//
//   node tests/mod_spawn_fake.mjs <repo root> <temporary folder>
// Prints "ok <name>" per case, "FAIL <name>: why" for a failure, and exits 1 when any failed.

import fs from "node:fs";
import path from "node:path";
import { pathToFileURL } from "node:url";

const [root, tmp] = process.argv.slice(2);
const lib = (name) => import(pathToFileURL(path.join(root, "assets/modding/packages/mod-tools/lib", name)).href);
const { FakeGame } = await lib("index.js");
const { manifestProblems } = await lib("together.js").catch(() => ({}));

let failed = 0;
const check = (ok, name, why) => {
  if (ok)
    console.log("ok " + name);
  else {
    failed += 1;
    console.log(`FAIL ${name}: ${why}`);
  }
};
let serial = 0;
function mod(main, manifest = {}) {
  const dir = path.join(tmp, `mod${++serial}`);
  fs.mkdirSync(dir, { recursive: true });
  fs.writeFileSync(path.join(dir, "mod.json"), JSON.stringify({ id: `local/spawn${serial}`, name: "Spawn", version: "1.0.0",
    license: "MIT", api: "0.1", runtime: "js", entry: "main.js", game: { builds: ["*"] }, multiplayer: "all",
    permissions: ["state.read", "actors.read", "actors.spawn"], ...manifest }));
  fs.writeFileSync(path.join(dir, "main.js"), main);
  return dir;
}
async function run(name, dir, body) {
  try {
    const game = new FakeGame({ modDir: dir });
    await body(game);
    game.stop();
  } catch (err) {
    check(false, name, err && err.stack ? err.stack.split("\n").slice(0, 3).join(" / ") : String(err));
  }
}
const texts = (game) => game.logs.map((l) => l.text);
const eq = (a, b) => JSON.stringify(a) === JSON.stringify(b);

const MAIN = `
  import { spawn, remove, list, spawned, removed } from "longshot/actors";
  import { update } from "longshot/game";
  import log from "longshot/log";
  const o = { x: 0, y: 0, z: 0 };
  const bad = [{}, { type: "Obj_Pot" }, { position: o }, { type: "bad name!", position: o }, { type: "", position: o },
    { type: "Obj_Pot", position: { x: 0, y: 0 } }, { type: "Obj_Pot", position: { x: NaN, y: 0, z: 0 } },
    { type: "Obj_Pot", position: { x: 2e6, y: 0, z: 0 } }, { type: "Obj_Pot", position: o, rotation: { yaw: 4000 } },
    { type: "A".repeat(64), position: o }];
  log.info("bad " + bad.map((a) => { try { spawn(a); return "took"; } catch (e) { return e.name; } }).join(","));
  spawned.on((e) => log.info("spawned " + e.type + " " + e.key));
  removed.on((e) => log.info("removed " + e.type + " " + e.key));
  const keys = [];
  spawn({ type: "Obj_Pot_Middle", position: { x: 1, y: 2, z: 3 }, rotation: { yaw: 90 } }).then((k) => {
    log.info("a " + k + " " + list({ key: k }).map((x) => x.type + "@" + x.position.x + "/" + Math.round(x.rotation.yaw)).join());
    keys.push(k);
  });
  spawn({ type: "Enemy_Nothing", position: o }).then((k) => log.info("b " + k));
  let done = false;
  update.on(() => {
    if (done || !keys.length) return;
    done = true;
    log.info("remove " + [remove(keys[0]), remove(keys[0]), remove("9.9")].join(","));
  });
`;
await run("spawn: checked at the call; settled with the list's key, null for none; remove() its own once", mod(MAIN),
  async (game) => {
    game.enterMap("KokiriForest_Child").refuseSpawn("Enemy_Nothing");
    await game.frames(1);
    check(eq(game.spawned.live.map((s) => [s.type, s.state, s.key]), [["Obj_Pot_Middle", "made", "1.1"]]),
      "spawn: made and taken at the next frame", JSON.stringify(game.spawned));
    await game.frames(3);
    const want = ["bad " + Array(10).fill("ArgumentError").join(","), "spawned Obj_Pot_Middle 1.1",
      "b null", "a 1.1 Obj_Pot_Middle@1/90", "remove true,false,false", "removed Obj_Pot_Middle 1.1"];
    check(eq(texts(game), want), "spawn: checked at the call; settled with the list's key, null for none; remove() its own once",
      JSON.stringify(texts(game)));
    check(eq(game.spawned.ended.map((s) => [s.type, s.why]), [["Enemy_Nothing", "refused"], ["Obj_Pot_Middle", "removed"]]),
      "spawn: what ended, and why", JSON.stringify(game.spawned.ended));
  });

await run("spawn: the game removes it (killed), a map change and a stop take what is left", mod(`
  import { spawn } from "longshot/actors";
  import log from "longshot/log";
  for (let i = 0; i < 3; i++) spawn({ type: "Enemy_Octorok", position: { x: i, y: 0, z: 0 } }).then((k) => log.info("got " + k));
`), async (game) => {
  game.enterMap("HyruleField_Child");
  await game.frames(2);
  const [first] = game.spawned.live;
  game.removeActor(first.testKey);   // (the game deletes it: defeated)
  await game.frames(1);
  check(eq(game.spawned.ended.map((s) => s.why), ["gone"]), "spawn: an actor the game removed is gone",
    JSON.stringify(game.spawned));
  game.enterMap("LostWood_Child");
  check(game.spawned.live.length === 0 && eq(game.spawned.ended.map((s) => s.why), ["gone", "closed", "closed"]),
    "spawn: a map change takes what is left", JSON.stringify(game.spawned));
});

await run("spawn: 8 calls in 60 frames, 16 at once; a stop takes all of it", mod(`
  import { spawn } from "longshot/actors";
  import { update } from "longshot/game";
  import log from "longshot/log";
  const at = { type: "Obj_Pot", position: { x: 0, y: 0, z: 0 } };
  const tries = () => { const r = []; for (let i = 0; i < 9; i++) { try { spawn(at); r.push("ok"); } catch (e) { r.push(e.name); } } return r.join(","); };
  let n = 0;
  update.on(() => { n++; if (n === 1 || n === 62 || n === 123) log.info("try " + tries()); });
`), async (game) => {
  game.enterMap("KokiriForest_Child");
  await game.frames(123);
  const said = texts(game);
  check(eq(said, ["try " + [...Array(8).fill("ok"), "LimitError"].join(","),
    "try " + [...Array(8).fill("ok"), "LimitError"].join(","), "try " + Array(9).fill("LimitError").join(",")]),
  "spawn: 8 calls in 60 frames, 16 at once", JSON.stringify(said));
  check(game.spawned.live.length === 16, "spawn: 16 live", String(game.spawned.live.length));
  game.stop();
  check(game.spawned.live.length === 0 && game.spawned.ended.filter((s) => s.why === "stopped").length === 16,
    "spawn: a stop takes all of it", JSON.stringify(game.spawned.ended.length));
});

await run("spawn: NotAvailableError in a co-op room (a shared-world event when co-op lands)", mod(`
  import { spawn } from "longshot/actors";
  import log from "longshot/log";
  try { spawn({ type: "Obj_Pot", position: { x: 0, y: 0, z: 0 } }); } catch (e) { log.info(e.name + " " + e.feature + " " + /#68/.test(e.message)); }
`), async (game) => {
  game.enterMap("KokiriForest_Child").setCoopRoom(true);
  await game.frames(1);
  check(eq(texts(game), ["NotAvailableError actors.spawn true"]) && game.spawned.live.length === 0,
    "spawn: NotAvailableError in a co-op room", JSON.stringify(texts(game)));
});

await run("spawn: null outside play, nothing asked", mod(`
  import { spawn } from "longshot/actors";
  import log from "longshot/log";
  spawn({ type: "Obj_Pot", position: { x: 0, y: 0, z: 0 } }).then((k) => log.info("title " + k));
`), async (game) => {
  await game.frames(2);
  check(eq(texts(game), ["title null"]) && game.spawned.live.length === 0, "spawn: null outside play, nothing asked",
    JSON.stringify(texts(game)));
});

await run("spawn: PermissionError without actors.spawn", mod(`
  import { spawn, remove } from "longshot/actors";
  import log from "longshot/log";
  for (const f of [() => spawn({ type: "Obj_Pot", position: { x: 0, y: 0, z: 0 } }), () => remove("1.1")])
    try { f(); log.info("took"); } catch (e) { log.info(e.name); }
`, { permissions: ["state.read", "actors.read", "actors.write"] }), async (game) => {
  game.enterMap("KokiriForest_Child");
  await game.frames(1);
  check(eq(texts(game), ["PermissionError", "PermissionError"]), "spawn: PermissionError without actors.spawn",
    JSON.stringify(texts(game)));
});

if (manifestProblems) {
  const p = manifestProblems({ permissions: ["actors.spawn"], multiplayer: "local" });
  check(Array.isArray(p) && p.some((x) => x.includes("actors.spawn cannot be \"local\"")), "lint: a mod with actors.spawn is not local",
    JSON.stringify(p));
}
process.exit(failed ? 1 : 0);
