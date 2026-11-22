// The fake game's side of storage.save.flags (tests/test_modstore.py runs it with Node 22 or later, beside the same
// mod in the real runtime): mod.json's saveFlags read by the manifest vectors' rules (lib/storage.js readSaveFlags against
// tests/mod_vectors/manifest.json's "save flags" cases), then the mod folder the Python side wrote run in the fake game
// through the same steps (two frames, a save into slot 0, one frame, slot 0 loaded, the title screen), its log lines and
// the slot's stored flags printed for the Python side to compare with the game's.
//
//   node tests/modstore_flags_fake.mjs <repo root> <mod folder>
// Prints "FAIL <why>" for a vector the two readers decide otherwise, "log <line>" per log line of the mod,
// "stored <json>" for slot 0's flags, and exits 1 on a failure.

import fs from "node:fs";
import path from "node:path";
import { pathToFileURL } from "node:url";

const [root, modDir] = process.argv.slice(2);
const lib = (name) => import(pathToFileURL(path.join(root, "assets/modding/packages/mod-tools/lib", name)).href);
const { readSaveFlags } = await lib("storage.js");
const { FakeGame } = await lib("index.js");

let failed = 0;
const vectors = JSON.parse(fs.readFileSync(path.join(root, "tests/mod_vectors/manifest.json"), "utf8")).cases;
for (const c of vectors.filter((x) => x.name.startsWith("save flags:"))) {
  const m = c.manifest;
  const r = readSaveFlags(m.saveFlags, [...(m.permissions ?? []), ...(m.optionalPermissions ?? [])]);
  if ((r.problem === null) !== c.valid) {
    failed += 1;
    console.log(`FAIL vector "${c.name}": the fake game's reader says ${r.problem ?? "valid"}`);
  }
}

const game = new FakeGame({ modDir });
game.enterMap("field");
await game.frames(2);
game.saveGame(0);
await game.frames(1);
game.toTitle().loadSlot(0).enterMap("field");   // (back in play: the next toTitle empties the data, loaded null)
await game.frames(1);
game.toTitle();
await game.frames(1);
for (const l of game.logs)
  console.log("log " + l.text);
console.log("stored " + JSON.stringify(game.storedFlags(0)));
game.stop();
process.exit(failed ? 1 : 0);
