// TypeScript mods as the examples are written (all of modapi/examples): TSX built for longshot/ui's JSX runtime, a
// content module built beside the entry, the build's link step knowing every export of the API's modules, and the fake
// RomFS one object for the unsafe tier and the content stage. On mods made in a temporary folder (no game):
//   node --experimental-vm-modules --test modapi/packages/mod-tools/test/
// (tests/test_mod_tools.py runs it.) The tests that compile skip, saying so, where no compiler is (the mod's typescript,
// found from its folder or on NODE_PATH; Node 22.13's type stripping for .ts only).

import { test } from "node:test";
import assert from "node:assert/strict";
import fs from "node:fs";
import os from "node:os";
import path from "node:path";
import { build, linkCheck } from "../lib/build.js";
import { FakeGame } from "../lib/fake-game.js";

const tmp = () => fs.mkdtempSync(path.join(os.tmpdir(), "longshot-mod-ts-test-"));

function makeMod(files, manifest = {}) {
  const dir = tmp();
  const m = { id: "mooki/ts-mod", name: "TS Mod", version: "1.0.0", license: "MIT", api: "0.1", runtime: "js",
    entry: "dist/main.js", game: { builds: ["*"] }, permissions: [], ...manifest };
  fs.writeFileSync(path.join(dir, "mod.json"), JSON.stringify(m, null, 2) + "\n");
  for (const [name, text] of Object.entries(files)) {
    fs.mkdirSync(path.dirname(path.join(dir, name)), { recursive: true });
    fs.writeFileSync(path.join(dir, name), text);
  }
  return dir;
}

// (build, or the test's skip when there is no compiler for the mod)
async function built(t, dir) {
  try {
    assert.equal(await build({ modDir: dir, print: () => {} }), 0);
    return true;
  } catch (err) {
    if (err && err.name === "NoCompilerError") {
      t.skip(`no compiler here: ${err.message.split(":")[0]}`);
      return false;
    }
    throw err;
  }
}

test("a .tsx is built to dist/main.js, its JSX for longshot/ui's runtime, with no jsx option in its tsconfig", async (t) => {
  const dir = makeMod({
    "src/main.tsx": 'import { Hud, Text, mount } from "longshot/ui";\n'
      + "const Hello = ({ who }: { who: string }) => <Hud><Text>{`hello ${who}`}</Text></Hud>;\n"
      + 'mount(<Hello who="Link" />);\n',
    "tsconfig.json": JSON.stringify({ compilerOptions: { target: "ES2023", strict: true } }),
  }, { permissions: ["ui.hud"] });
  if (!(await built(t, dir)))
    return;
  const js = fs.readFileSync(path.join(dir, "dist", "main.js"), "utf8");
  assert.match(js, /^\/\/ Built from src\/main\.tsx by longshot-mod build/);
  assert.match(js, /from "longshot\/ui\/jsx-runtime"/);
  assert.ok(!js.includes("<Hud>"), "no JSX is left for the game");
  const game = new FakeGame({ modDir: dir });   // (the fake game runs src/main.tsx itself)
  await game.frames(1);
  assert.equal(game.ui.text(), "hello Link");
});

test("a content module in TypeScript: src/content.ts built to dist/content.js, and run from its source", async (t) => {
  const dir = makeMod({
    "src/content.ts": 'import { item } from "longshot/content";\n'
      + 'const id: string = item({ id: "Rupee7", from: "Obj_Rupee_Blue", getMessage: { en: "Seven!" } });\n'
      + 'export default id;\n',
    "src/main.ts": 'import log from "longshot/log";\nlog.info("entry");\n',
  }, { content: "dist/content.js", permissions: ["content.add"], multiplayer: "all" });
  if (!(await built(t, dir)))
    return;
  assert.deepEqual(fs.readdirSync(path.join(dir, "dist")).sort(), ["content.js", "main.js"]);
  const game = new FakeGame({ modDir: dir });
  await game.start();
  assert.equal(game.content.error, null);
  assert.deepEqual(Object.keys(game.content.names), ["Rupee7"]);
  game.stop();
});

test("the build's link step knows a namespace's filters as exports: game.textShown of longshot/game", async () => {
  const dir = makeMod({});
  const files = new Map([["main.js", 'import { textShown, update } from "longshot/game";\nexport { textShown, update };\n']]);
  assert.equal(await linkCheck(dir, files, "main.js"), true);
  await assert.rejects(linkCheck(dir, new Map([["main.js", 'import { noSuch } from "longshot/game";\n']]), "main.js"),
    /does not provide an export named 'noSuch'/);
});

test("game.romfs is the unsafe tier's (add, remove) and holds the content stage's file names", () => {
  const dir = makeMod({ "dist/main.js": "" }, { entry: "dist/main.js" });
  const game = new FakeGame({ modDir: dir, romfs: { actors: ["Obj_Rupee_Blue"] } });
  assert.equal(typeof game.romfs.add, "function");
  game.romfs.add("Event/example.txt", "a file").remove("Event/example.txt");
  assert.deepEqual(game.romfs.actors, ["Obj_Rupee_Blue"]);
  assert.deepEqual(game.romfs.mals, ["Mals/USen.Product.100.sarc.zs"]);
  game.stop();
});
