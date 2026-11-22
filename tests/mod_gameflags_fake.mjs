// The fake game's side of content.flag (tests/test_mod_gameflags.py runs it): the mod folder the Python side wrote run in
// the fake game (its content module declares flags, its entry reads and writes them through game.flags and listens to
// flagChanged), its log lines and the content stage's results printed for the Python side to check, and the fake game's
// flagHash for names the Python side gives (compared with MurmurHash3 x86 32 worked out there).
//
//   node tests/mod_gameflags_fake.mjs <repo root> <mod folder> <name>...
// Prints "hash [name, hash]" per name, "result <json>" for the content stage, "flag <name> <kind> <value>" per flag
// the fake game has, and "log <line>" per log line of the mod.

import path from "node:path";
import { pathToFileURL } from "node:url";

const [root, modDir, ...names] = process.argv.slice(2);
const lib = (name) => import(pathToFileURL(path.join(root, "assets/modding/packages/mod-tools/lib", name)).href);
const { flagHash } = await lib("fake-content.js");
const { FakeGame } = await lib("index.js");

for (const n of names)
  console.log("hash " + JSON.stringify([n, flagHash(n)]));
const game = new FakeGame({ modDir });
game.enterMap("field");
await game.frames(4);
console.log("result " + JSON.stringify({ results: game.content.results, error: game.content.error,
  problems: game.content.problems, outputs: Object.keys(game.content.outputs).sort() }));
for (const r of game.content.results)
  if (r.kind === "flag")
    console.log(`flag ${r.name} ${game._flagExists(r.name) ? game._flagKind(r.name) : "none"} ${game.flag(r.name) ?? "none"}`);
for (const l of game.logs)
  console.log("log " + l.text);
game.stop();
