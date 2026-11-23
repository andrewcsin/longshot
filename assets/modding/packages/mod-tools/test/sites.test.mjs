// The mod's own hook sites in the fake game (lib/fake-unsafe.js, as host/modapi/hooks.c serves them), game-free: several
// listeners a site, called in the order they listened, each filter seeing the arguments as the one before left them and the
// answer so far; a row of sites.toml naming one of the game's sites (`site = "..."`) with that site's form; sites()'s place
// in the chain; the limit of listeners a site. (tests/test_mod_tools.py runs it.)

import { test } from "node:test";
import assert from "node:assert/strict";
import fs from "node:fs";
import os from "node:os";
import path from "node:path";
import { FakeGame } from "../lib/fake-game.js";
import { readSites } from "../lib/fake-unsafe.js";

const SITES = `format = 1

[[site]]
name = "gate"
doc = "A made-up serial filter"
signature = "d2800ce0 d65f03c0"
shape = "filter"
thread = "serial"
can_return = true
args = ["w2:u32:n"]

[[site]]
site = "items.pouchAdd"
name = "pouch"
`;

const MAIN = `import hooks from "longshot/hooks";
import log from "longshot/log";
hooks.listen("gate", (d, a) => { log.info("first " + d.n + " " + a); d.n = d.n + 1; return true; });
hooks.listen("gate", (d, a) => { log.info("second " + d.n + " " + a); d.n = d.n * 10; });
hooks.listen("pouch", (e) => { log.info("pouch " + e.count + " " + Object.isFrozen(e)); });
hooks.listen("pouch", (e) => { log.info("pouch2 " + e.count); });
let n = 2;
try { for (;;) { hooks.listen("gate", () => {}); n++; } } catch (e) { log.info("limit " + n + " " + e.name); }
log.info(hooks.sites().map((s) => s.name + ":" + s.thread + ":" + s.shape + ":" + s.place + "/" + s.chain + ":" + s.engine)
  .join(","));
`;

function makeMod() {
  const dir = fs.mkdtempSync(path.join(os.tmpdir(), "longshot-sites-"));
  fs.writeFileSync(path.join(dir, "mod.json"), JSON.stringify({ id: "mooki/sites", name: "Sites", version: "1.0.0",
    api: "0.1", runtime: "js", entry: "main.js", permissions: ["hooks.unsafe"] }));
  fs.writeFileSync(path.join(dir, "main.js"), MAIN);
  fs.writeFileSync(path.join(dir, "sites.toml"), SITES);
  return dir;
}

const infos = (game) => game.logs.filter((l) => l.level === "info").map((l) => l.text);

test("sites: listeners in order, the answer passed on, a game's site by name, places in the chain", async () => {
  const game = new FakeGame({ modDir: makeMod() });
  game.sites.define("items.pouchAdd", { thread: "worker", shape: "event", args: ["x1:ptr:name", "w3:i32:count"] });
  await game.frames(1);
  assert.deepEqual(infos(game).slice(0, 2), ["limit 8 LimitError", "gate:serial:filter:1/1:,pouch:worker:event:1/1:items.pouchAdd"]);
  assert.deepEqual(game.sites.reach("gate", { n: 7 }), { answer: true, args: { n: 80 } });
  assert.deepEqual(infos(game).slice(2), ["first 7 false", "second 8 true"]);
  assert.deepEqual(game.sites.reach("pouch", { name: 0x85000000, count: 3 }), { answer: false, args: null });
  await game.frames(1);
  assert.deepEqual(infos(game).slice(4), ["pouch 3 true", "pouch2 3"]);
});

test("sites: a row naming a game's site holds only site, name and doc", () => {
  assert.throws(() => readSites('format = 1\n[[site]]\nsite = "items.pouchAdd"\nat = "entry"\n'), /holds only site, name and doc/);
  assert.equal(readSites('format = 1\n[[site]]\nsite = "items.pouchAdd"\n')[0].name, "items.pouchAdd");
});
