// longshot/actors' attach, detach, attached and answer in the fake game (lib/fake-game.js, as host/modapi/attach.c over
// host/game/attach.c and queries.c makes them): small mods written to a temporary folder and run in the fake game. The
// checks at the call (the bone, the offset, the angles, Link never a child, an actor not attached to itself), the
// attachment made at the frame after the call, an actor the game holds refused, detach() once, attached again moved, the
// ends (the child gone or dead, the parent gone or dead, the mod stopped), the limit, NotAvailableError in a co-op room,
// PermissionError without actors.write; the answer hooks: a filter required, asked about the actors it names only, their
// answers in the query's table, the first hook's answer standing, a throw or another value no answer and a fault, the
// limit, and off() taking the answers back. The game's side over a fake guest is tests/test_game_attach.py's.
//   node --experimental-vm-modules --test assets/modding/packages/mod-tools/test/   (tests/test_mod_tools.py runs it.) Nothing here
//   comes from the game.

import { test } from "node:test";
import assert from "node:assert/strict";
import fs from "node:fs";
import os from "node:os";
import path from "node:path";
import { FakeGame } from "../lib/index.js";

const tmp = fs.mkdtempSync(path.join(os.tmpdir(), "mod-attach-"));
process.on("exit", () => fs.rmSync(tmp, { recursive: true, force: true }));
const check = (ok, name, why) => assert.ok(ok, `${name}: ${why}`);
let serial = 0;
function mod(main, manifest = {}) {
  const dir = path.join(tmp, `mod${++serial}`);
  fs.mkdirSync(dir, { recursive: true });
  fs.writeFileSync(path.join(dir, "mod.json"), JSON.stringify({ id: `local/attach${serial}`, name: "Attach", version: "1.0.0",
    license: "MIT", api: "0.1", runtime: "js", entry: "main.js", game: { builds: ["*"] }, multiplayer: "all",
    permissions: ["state.read", "actors.read", "actors.write"], ...manifest }));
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
const eq = (a, b) => JSON.stringify(a) === JSON.stringify(b);
const sorted = (o) => Object.fromEntries(Object.entries(o).sort(([a], [b]) => (a < b ? -1 : a > b)));
const scene = (game) => game.enterMap("KokiriForest_Child")
  .setActor("link", { type: "Player", life: 12, maxLife: 12, position: { x: 0, y: 0, z: 0 } })
  .setActor("pot", { type: "Obj_Pot", position: { x: 1, y: 0, z: 0 } })
  .setActor("rock", { type: "Obj_Rock", position: { x: 2, y: 0, z: 0 } })
  .setActor("oct", { type: "Enemy_Octorok", life: 8, maxLife: 8, position: { x: 3, y: 0, z: 0 } });

const MAIN = `
  import { attach, detach, attached, list } from "longshot/actors";
  import { update } from "longshot/game";
  import log from "longshot/log";
  const one = (t) => list({ type: t })[0];
  let n = 0;
  update.on(() => {
    if (!one("Player")) return;
    n++;
    const link = one("Player"), pot = one("Obj_Pot"), rock = one("Obj_Rock"), oct = one("Enemy_Octorok");
    if (n === 1) {
      const bad = [() => attach(pot.actor, link.actor, {}), () => attach(pot.actor, link.actor, { bone: "" }),
        () => attach(pot.actor, link.actor, { bone: "Head Bone" }), () => attach(pot.actor, link.actor, { bone: "x".repeat(64) }),
        () => attach(pot.actor, link.actor, { bone: "Head", offset: { x: 1, y: 2 } }),
        () => attach(pot.actor, link.actor, { bone: "Head", offset: { x: 1e4, y: 0, z: 0 } }),
        () => attach(pot.actor, link.actor, { bone: "Head", rotation: { yaw: 4000 } }),
        () => attach(pot.actor, link.actor, { bone: "Head", mode: "multiBone" }),
        () => attach(pot.actor, pot.actor, { bone: "Head" }), () => attach(link.actor, pot.actor, { bone: "Head" })];
      log.info("bad " + bad.map((f) => { try { f(); return "took"; } catch (e) { return e.name; } }).join(","));
      log.info("a " + attach(pot.actor, link.actor, { bone: "Weapon_R", offset: { x: 0, y: 0.1, z: 0 }, mode: "position" })
        + " " + attached(pot.actor) + " held " + attach(rock.actor, link.actor, { bone: "Weapon_R" })
        + " method " + oct.actor.attach(link.actor, { bone: "Head" }));
    }
    if (n === 3) {
      log.info("again " + attach(pot.actor, oct.actor, { bone: "Head", rotation: { yaw: 90 } }));
      log.info("c " + detach(oct.actor) + " " + detach(oct.actor) + " " + attached(oct.actor));
    }
  });
`;
run("attach: checked at the call; made at the next frame; held refused; detach once; attached again moved",
  mod(MAIN), async (game) => {
    scene(game).holdActor("rock");
    await game.frames(2);
    check(eq(texts(game), ["bad " + Array(10).fill("ArgumentError").join(","), "a true true held false method true"]),
      "attach: the checks, then taken (Link never a child; the held rock refused)", JSON.stringify(texts(game)));
    check(eq(game.attached.live.map((a) => [a.child, a.parent, a.bone, a.mode, a.offset.y, a.state]),
      [["pot", "link", "Weapon_R", "position", 0.1, "asked"], ["oct", "link", "Head", "follow", 0, "asked"]]),
    "attach: asked, then made at the frame after the call", JSON.stringify(game.attached));
    await game.frames(1);
    check(game.attached.live.every((a) => a.state === "made"), "attach: made", JSON.stringify(game.attached));
    await game.frames(2);
    check(eq(texts(game).slice(2), ["again true", "c true false false"]), "attach: attached again; detach once",
      JSON.stringify(texts(game)));
    check(eq(game.attached.live.map((a) => [a.child, a.parent, Math.round(a.rotation.yaw)]), [["pot", "oct", 90]])
      && eq(game.attached.ended.map((a) => [a.child, a.why]), [["pot", "detached"], ["oct", "detached"]]),
    "attach: the pot moved to the Octorok's head, the Octorok detached", JSON.stringify(game.attached));
  });

run("attach: the child gone or dead, the parent gone or dead, the mod stopped: each ends", mod(`
  import { attach, list } from "longshot/actors";
  import { update } from "longshot/game";
  let done = false;
  update.on(() => {
    const [link] = list({ type: "Player" });
    if (done || !link) return;
    done = true;
    const t = (x) => list({ type: x })[0].actor;
    attach(t("Obj_Pot"), link.actor, { bone: "B" });
    attach(t("Obj_Rock"), t("Enemy_Octorok"), { bone: "B" });
    attach(t("Enemy_Octorok"), link.actor, { bone: "B" });
    attach(t("Enemy_Keese"), t("Npc_Mido"), { bone: "B" });
  });
`), async (game) => {
  scene(game).setActor("keese", { type: "Enemy_Keese", life: 2, maxLife: 2, position: { x: 4, y: 0, z: 0 } })
    .setActor("mido", { type: "Npc_Mido", position: { x: 5, y: 0, z: 0 } });
  await game.frames(3);
  game.removeActor("pot");
  game.damage({ target: "oct", hit: 8 });
  game.removeActor("mido");
  await game.frames(1);
  check(eq(game.attached.ended.map((a) => [a.child, a.why]).sort(),
    [["keese", "parent"], ["oct", "died"], ["pot", "gone"], ["rock", "parent"]]),
  "attach: the pot gone, the Octorok dead (its own and the rock's on it), Mido gone (the Keese's)", JSON.stringify(game.attached));
  check(game.attached.live.length === 0, "attach: nothing left", JSON.stringify(game.attached));
});

run("attach: a stop undoes what is left", mod(`
  import { attach, list } from "longshot/actors";
  import { update } from "longshot/game";
  update.on(() => { const [l] = list({ type: "Player" }), [p] = list({ type: "Obj_Pot" }); if (l && p) attach(p.actor, l.actor, { bone: "B" }); });
`), async (game) => {
  scene(game);
  await game.frames(3);
  game.stop();
  check(eq(game.attached.ended.slice(-1).map((a) => a.why), ["stopped"]) && game.attached.live.length === 0,
    "attach: stopped", JSON.stringify(game.attached));
});

run("attach: 16 at once (LimitError past it); NotAvailableError in a co-op room; PermissionError without actors.write",
  mod(`
  import { attach, list } from "longshot/actors";
  import { update } from "longshot/game";
  import log from "longshot/log";
  let n = 0;
  update.on(() => {
    const [link] = list({ type: "Player" });
    if (!link) return;
    if (++n === 1) {
      const r = [];
      for (const a of list({ typePrefix: "Obj_" }).slice(0, 17))
        try { r.push(String(attach(a.actor, link.actor, { bone: "B" }))); } catch (e) { r.push(e.name); }
      log.info("limits " + r.join(","));
    }
    if (n === 2) {
      const a = list({ typePrefix: "Npc_" })[0];
      try { attach(a.actor, link.actor, { bone: "B" }); log.info("room took"); } catch (e) { log.info("room " + e.name + " " + e.feature); }
    }
  });
`), async (game) => {
  scene(game).setActor("npc", { type: "Npc_Mido", position: { x: 9, y: 0, z: 0 } });
  for (let i = 0; i < 20; i++)
    game.setActor(`obj${i}`, { type: "Obj_Barrel", position: { x: i, y: 0, z: 5 } });
  await game.frames(2);
  game.setCoopRoom(true);
  await game.frames(1);
  check(eq(texts(game), ["limits " + [...Array(16).fill("true"), "LimitError"].join(","),
    "room NotAvailableError actors.attach"]), "attach: the limit, the room", JSON.stringify(texts(game)));
});

run("attach: attach, detach and answer need actors.write", mod(`
  import { attach, detach, answer } from "longshot/actors";
  import log from "longshot/log";
  for (const f of [() => attach(null, null, { bone: "B" }), () => detach(null), () => answer("isDead", { type: "Enemy_Keese" }, () => true)])
    try { f(); log.info("took"); } catch (e) { log.info(e.name); }
`, { permissions: ["state.read", "actors.read"] }), async (game) => {
  await game.frames(1);
  check(eq(texts(game), ["PermissionError", "PermissionError", "PermissionError"]), "attach: permission",
    JSON.stringify(texts(game)));
});

const ANSWER = `
  import { answer } from "longshot/actors";
  import { update } from "longshot/game";
  import log from "longshot/log";
  const bad = [() => answer("isDead", {}, () => true), () => answer("isAlive", { type: "Enemy_Keese" }, () => true),
    () => answer("isDead", { type: "x".repeat(70) }, () => true), () => answer("isDead", { type: "Enemy_Keese" })];
  log.info("bad " + bad.map((f) => { try { f(); return "took"; } catch (e) { return e.name; } }).join(","));
  let calls = 0;
  const sub = answer("isDead", { type: "Enemy_Keese" }, (a) => { calls++; return a.life < 5 ? true : null; });
  answer("isThrown", { typePrefix: "Obj_" }, () => false);
  answer("isDead", { typePrefix: "Enemy_" }, () => false);
  let n = 0;
  update.on(() => {
    if (++n === 3) { sub.off(); log.info("calls " + calls); }
    if (n === 4) {
      const r = [];
      for (let i = 0; i < 7; i++) try { answer("isPutAway", { type: "Obj_Pot" }, () => null); r.push("ok"); } catch (e) { r.push(e.name); }
      log.info("more " + r.join(","));
    }
  });
`;
run("answer: a filter required; the hook asked only about its actors; the first answer stands; off() takes it back",
  mod(ANSWER), async (game) => {
    scene(game).setActor("weak", { type: "Enemy_Keese", life: 2, maxLife: 8, position: { x: 6, y: 0, z: 0 } })
      .setActor("strong", { type: "Enemy_Keese", life: 6, maxLife: 8, position: { x: 7, y: 0, z: 0 } });
    await game.frames(2);
    check(eq(sorted(game.answers("isDead")), { oct: false, strong: false, weak: true }) && eq(sorted(game.answers("isThrown")),
      { pot: false, rock: false }) && eq(game.answers("isPutAway"), {}), "answer: the tables",
    JSON.stringify([game.answers("isDead"), game.answers("isThrown")]));
    await game.frames(3);
    check(eq(sorted(game.answers("isDead")), { oct: false, strong: false, weak: false }), "answer: off: the Keese's hook gone",
      JSON.stringify(game.answers("isDead")));
    check(eq(texts(game), ["bad " + Array(4).fill("ArgumentError").join(","), "calls 4", "more ok,ok,ok,ok,ok,ok,LimitError"]),
      "answer: the checks, the calls, the limit", JSON.stringify(texts(game)));
  });

run("answer: a hook that throws or answers something else gives no answer, and is a fault", mod(`
  import { answer } from "longshot/actors";
  answer("isDead", { type: "Enemy_Octorok" }, () => { throw new Error("boom"); });
  answer("isThrown", { type: "Obj_Pot" }, () => 3);
`), async (game) => {
  scene(game);
  await game.frames(2);
  check(eq(game.answers("isDead"), {}) && eq(game.answers("isThrown"), {}), "answer: none",
    JSON.stringify([game.answers("isDead"), game.answers("isThrown")]));
  check(game.faults.filter((f) => /answer\(\) hook/.test(f.where ?? "")).length >= 2, "answer: faults",
    JSON.stringify(game.faults));
}, { strict: false });


// (an actor's file beside its type, as host/game/actors.c reads them: a filter of list(), the events and answer() by it;
// an actor with no type has its file's as its type)
run("file: list(), the events and answer() by an actor's file; no type: its file's", mod(`
  import { answer, list, spawned } from "longshot/actors";
  import { update } from "longshot/game";
  import log from "longshot/log";
  spawned.on((e) => log.info("spawned " + e.type + "/" + e.file), { file: "Obj_Pot_A_01" });
  answer("isThrown", { file: "Obj_Pot_B_01" }, () => true);
  try { answer("isThrown", { file: "" }, () => true); log.info("took"); } catch (e) { log.info("empty " + e.name); }
  let n = 0;
  update.on(() => {
    if (++n !== 2) return;
    log.info("list " + list({ type: "Pot" }).length + " " + list({ file: "Obj_Pot_A_01" }).map((a) => a.key).length + " "
      + list({ type: "Pot", file: "Obj_Pot_B_01" }).length + " " + list({ file: "Obj_Box" }).map((a) => a.type).join(","));
  });
`), async (game) => {
  game.enterMap("KokiriForest_Child")
    .setActor("a1", { type: "Pot", file: "Obj_Pot_A_01" }).setActor("a2", { type: "Pot", file: "Obj_Pot_A_01" })
    .setActor("b", { type: "Pot", file: "Obj_Pot_B_01" }).setActor("box", { file: "Obj_Box" });
  await game.frames(3);
  check(eq(texts(game), ["empty ArgumentError", "spawned Pot/Obj_Pot_A_01", "spawned Pot/Obj_Pot_A_01", "list 3 2 1 Obj_Box"]),
    "file: the event filter, list(), a type from the file", JSON.stringify(texts(game)));
  check(eq(game.answers("isThrown"), { b: true }), "file: answer() asked about that file's only",
    JSON.stringify(game.answers("isThrown")));
});
