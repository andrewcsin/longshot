// A mod's content flags by their ids in the fake game, game-free: `game.flags` get, has and set and `flagChanged` take
// ":Seen" (the mod's own flag) and "owner/name:Seen" (another mod's), each read as its game name, the mod's word and
// the id, as content.flag names it (game/crates/api/src/services/game.rs flag_name; lib/fake-game.js _flagName). The
// test game's flag() and setFlag() take the same names. (tests/test_mod_tools.py runs it.)

import { test } from "node:test";
import assert from "node:assert/strict";
import fs from "node:fs";
import os from "node:os";
import path from "node:path";
import { FakeGame } from "../lib/fake-game.js";

const ID = "mooki/flag-ids";

/** A mod's word: "M" and the FNV-1a 32 of its id, 8 hex digits, written out here. */
function word(id) {
  let h = 0x811c9dc5;
  for (const c of Buffer.from(id, "utf8"))
    h = Math.imul(h ^ c, 0x01000193) >>> 0;
  return "M" + h.toString(16).padStart(8, "0");
}

function makeMod(main) {
  const dir = fs.mkdtempSync(path.join(os.tmpdir(), "longshot-flag-ids-"));
  const m = { id: ID, name: "Flag Ids", version: "1.0.0", api: "0.1", runtime: "js", entry: "main.js",
    permissions: ["state.read", "state.write"], multiplayer: "all" };
  fs.writeFileSync(path.join(dir, "mod.json"), JSON.stringify(m, null, 2) + "\n");
  fs.writeFileSync(path.join(dir, "main.js"), main);
  return dir;
}

const MAIN = `import { flagChanged, flags, update } from "longshot/game";
import log from "longshot/log";
let n = 0;
update.on(() => {
  n++;
  if (n === 1) {
    flagChanged.on((e) => log.info("changed " + e.flag + " " + e.previous + " -> " + e.value), { flag: ":Seen" });
    log.info("read " + flags.get(":Seen") + ", has " + flags.has(":Seen") + ", other " + flags.get("other/mod:Seen")
      + ", has bad " + flags.has(":9Seen"));
    try { flags.get(":9Seen"); } catch (err) { log.info("get bad: " + err.name); }
    try { flagChanged.on(() => {}, { flag: ":" }); } catch (err) { log.info("watch bad: " + err.name); }
  } else if (n === 3) {
    log.info("set " + flags.set(":Seen", 1));
  }
});
`;

test("a mod's own flag by \":id\", another's by \"owner/name:id\": read, written and watched as their game names", async () => {
  const game = new FakeGame({ modDir: makeMod(MAIN) });
  const own = word(ID) + ".Seen", other = word("other/mod") + ".Seen";
  game.setFlag(":Seen", 0, { kind: "int" }).setFlag(other, 7, { kind: "int" });
  assert.equal(game.flag(own), 0, "the test game's setFlag(\":Seen\") sets the mod's own flag by its game name");
  await game.start();
  game.enterMap("test-room");
  await game.frames(6);
  const said = (prefix) => game.logs.filter((l) => l.text.startsWith(prefix)).map((l) => l.text);
  assert.deepEqual(said("read "), ["read 0, has true, other 7, has bad false"]);
  assert.deepEqual(said("get bad: "), ["get bad: UnknownNameError"], "a \":\" naming no flag is UnknownNameError");
  assert.deepEqual(said("watch bad: "), ["watch bad: UnknownNameError"]);
  assert.deepEqual(said("set "), ["set true"]);
  assert.deepEqual(said("changed "), ["changed " + own + " 0 -> 1"], "flagChanged tells the game name");
  assert.equal(game.flag(":Seen"), 1, "the test game's flag(\":Seen\") reads it");
  assert.equal(game.flag(own), 1);
});
