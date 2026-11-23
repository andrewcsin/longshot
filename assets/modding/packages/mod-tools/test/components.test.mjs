// longshot-mod types --game (lib/components.js) over a made-up RomFS this test writes: its packs (zstd SARC archives of
// BYML files, by the zstd command), their ActorParams' components and the component files' keys, made into
// longshot-components.d.ts and .json; and the fake game's check of content.actor's components against them.
//   node --test assets/modding/packages/mod-tools/test/   (tests/test_mod_tools.py runs it.) Nothing here comes from the game.

import { test } from "node:test";
import assert from "node:assert/strict";
import { spawnSync } from "node:child_process";
import fs from "node:fs";
import os from "node:os";
import path from "node:path";
import { checkComponents, componentTypes, readByml, readSarc, scanComponents, writeComponentTypes } from "../lib/components.js";

const zstd = spawnSync("zstd", ["--version"]).status === 0;

import { F, I, byml, madeUpRomfs, sarc } from "./romfs-fixture.mjs";

test("the made-up files read back", () => {
  const doc = readByml(byml({ A: I(-3), B: "x", C: [F(0.5)], D: { E: true } }));
  assert.deepEqual(doc, { A: { t: "int", v: -3 }, B: { t: "string", v: "x" }, C: [{ t: "float", v: 0.5 }], D: { E: { t: "bool", v: true } } });
  assert.deepEqual([...readSarc(sarc({ "a/b.bgyml": Buffer.from("YB") })).keys()], ["a/b.bgyml"]);
});

test("types --game: each component type's paths and types, the references naming them", { skip: !zstd && "no zstd command" }, () => {
  const dir = madeUpRomfs();
  const scan = scanComponents(path.join(dir, "romfs"));
  assert.equal(scan.actors, 2);
  assert.deepEqual(scan.refs, { DropRef: ["DropParam"], LifeRef: ["LifeParam"] });   // ("" left out; a missing file: its type only)
  assert.deepEqual(scan.types.LifeParam, {
    Extra: ["int"], LifeParameters: ["string"], "LifeParameters/MaxLife": ["int"], "LifeParameters/Speed": ["float"],
    "LifeParameters/Tags": ["string[]"], On: ["bool"] });
  assert.deepEqual(scan.types.DropParam, { List: ["string[]"], "List/#/Items": ["object[]"], "List/#/Items/#/Count": ["int"],
    "List/#/Items/#/Name": ["string"] }, "a list of the files it names, and a list of dictionaries in that file: by any index");
  const dts = componentTypes(scan);
  assert.match(dts, /Never commit or ship it/);
  assert.match(dts, /export type LifeParamPaths = \{/);
  assert.match(dts, /readonly "LifeParameters\/MaxLife"\?: number \| ContentRelative;/);
  assert.match(dts, /readonly "LifeParameters\/Tags"\?: readonly \(string\)\[\];/);
  assert.ok(dts.includes("readonly [path: `List/${number}/Items/${number}/Count`]: number | ContentRelative;"), dts);
  // (the references in order, each with and without its Ref)
  assert.match(dts, /declare module "longshot\/content" \{\n {2}interface ContentComponents \{\n {4}readonly DropRef\?: DropParamPaths;\n {4}readonly Drop\?: DropParamPaths;\n {4}readonly LifeRef\?: LifeParamPaths;\n {4}readonly Life\?: LifeParamPaths;\n {2}\}\n\}\n$/);
  // the files beside mod.json, and the fake game's check against them
  const mod = fs.mkdtempSync(path.join(os.tmpdir(), "longshot-components-mod-"));
  const r = writeComponentTypes(mod, dir);
  assert.deepEqual(r.files.map((f) => path.basename(f)), ["longshot-components.d.ts", "longshot-components.json"]);
  const types = JSON.parse(fs.readFileSync(r.files[1], "utf8"));
  const decl = (components) => ({ name: "Enemy_M1_X", def: { components } });
  assert.deepEqual(checkComponents(types, decl({ Life: { "LifeParameters/MaxLife": 8, Extra: { $add: 1 } },
    Drop: { "List/0/Items/2/Count": 3 } })), []);
  assert.deepEqual(checkComponents(types, decl({ Life: { "LifeParameters/MaxLife": "lots", Nope: 1 }, Wings: { A: 1 } })), [
    "Enemy_M1_X: Life's LifeParameters/MaxLife is int in the game, not \"lots\"",
    "Enemy_M1_X: Life has no Nope in the game's LifeParam",
    "Enemy_M1_X: the game's actors have no component Wings"]);
});

test("types --game: a folder with no game is said", () => {
  assert.throws(() => writeComponentTypes(os.tmpdir(), fs.mkdtempSync(path.join(os.tmpdir(), "no-game-"))), /has no game RomFS/);
});
