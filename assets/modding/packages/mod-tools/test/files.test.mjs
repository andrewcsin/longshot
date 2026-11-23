// longshot/files and JSON modules in the fake game (lib/fake-files.js, as host/modapi/files.c and runtime.c make them):
// small mods written to a temporary folder and run in the fake game. The path rules (`..`, absolute, a drive or ':', a
// backslash, a '.' name, node_modules, a link out, a name whose case is not the disk's), the reads settled at the next
// frame, NotFoundError, a file that is not UTF-8 or not JSON, the 4 MB and 16 MB caps, list, exists and size, textSync
// refused in the mod's script; JSON imports (the value, one module for two importers, TypeScript's attribute kept by oxc,
// each refusal), a worker's and the content module's sync reads; lint's checks of a JSON import and a literal path, and
// pack carrying the data. The game's side is tests/test_mod_files.py's.
//   node --experimental-vm-modules --test assets/modding/packages/mod-tools/test/   (tests/test_mod_tools.py runs it.)

import { test } from "node:test";
import assert from "node:assert/strict";
import fs from "node:fs";
import os from "node:os";
import path from "node:path";
import { FakeGame } from "../lib/index.js";
import { loadCompiler } from "../lib/compile.js";
import { linkCheck } from "../lib/link.js";
import { lintMod } from "../lib/lint.js";
import { packFiles } from "../lib/pack.js";

const tmp = fs.mkdtempSync(path.join(os.tmpdir(), "mod-files-"));
process.on("exit", () => fs.rmSync(tmp, { recursive: true, force: true }));
let serial = 0;
function mod(files, manifest = {}) {
  const dir = path.join(tmp, `mod${++serial}`);
  const m = { id: `local/files${serial}`, name: "Files", version: "1.0.0", license: "MIT", api: "0.1", runtime: "js",
    entry: "main.js", game: { builds: ["*"] }, permissions: [], ...manifest };
  fs.mkdirSync(dir, { recursive: true });
  fs.writeFileSync(path.join(dir, "mod.json"), JSON.stringify(m));
  for (const [name, data] of Object.entries(files)) {
    fs.mkdirSync(path.dirname(path.join(dir, name)), { recursive: true });
    fs.writeFileSync(path.join(dir, name), data);
  }
  return dir;
}
// (what the mod logged by name: "name = <JSON>" as the JSON, "name ! <error>" as "! <error>")
const said = (game) => Object.fromEntries(game.logs.map((l) => /^(\S+) (=|!) (.*)$/.exec(l.text)).filter(Boolean)
  .map((m) => [m[1], m[2] === "=" ? m[3] : "! " + m[3]]));
const PRELUDE = `
import files from "longshot/files";
import log from "longshot/log";
const t = async (name, f) => {
  try { log.info(name + " = " + JSON.stringify(await f())); } catch (e) { log.info(name + " ! " + e.name); }
};
const s = (name, f) => {
  try { log.info(name + " = " + JSON.stringify(f())); } catch (e) { log.info(name + " ! " + e.name); }
};
`;
const deep = (n) => "[".repeat(n) + "]".repeat(n);
const MB4 = 4 << 20;

async function compiler(t, dir) {
  try {
    return await loadCompiler(dir);
  } catch (err) {
    if (err && err.name === "NoCompilerError") {
      t.skip("no oxc-transform here");
      return null;
    }
    throw err;
  }
}

test("the reads, the path rules, list, exists and size, as the game's", async () => {
  const outside = path.join(tmp, "outside");
  fs.mkdirSync(outside, { recursive: true });
  fs.writeFileSync(path.join(outside, "secret.txt"), "not the mod's");
  const dir = mod({
    "main.js": PRELUDE + `
import table from "./data/table.json" with { type: "json" };
import again from "./data/again.js";
log.info("import = " + JSON.stringify(table) + " " + (again === table));
s("list", () => files.list(""));
s("listdata", () => files.list("data"));
s("listnone", () => files.list("nope"));
s("exists", () => files.exists("data/table.json"));
s("existsno", () => files.exists("data/no.json"));
s("existsdir", () => files.exists("data"));
s("size", () => files.size("data/note.txt"));
s("sizeno", () => files.size("no.txt"));
s("textSync", () => files.textSync("data/note.txt"));
t("text", () => files.text("data/note.txt"));
t("bytes", async () => Array.from(new Uint8Array(await files.bytes("data/b.bin"))));
t("frozen", async () => Object.isFrozen(await files.bytes("data/b.bin")));
t("json", () => files.json("data/table.json"));
t("missing", () => files.text("data/none.txt"));
t("folder", () => files.text("data"));
t("badjson", () => files.json("data/bad.json"));
t("bom", () => files.json("data/bom.json"));
t("deep", () => files.json("data/deep.json"));
t("deep255", async () => typeof (await files.json("data/deep255.json")));
t("notutf8", () => files.text("data/latin1.txt"));
t("big", () => files.text("big.txt"));
t("dotdot", () => files.text("../outside.txt"));
t("abs", () => files.text("/etc/hostname"));
t("drive", () => files.text("C:/x.txt"));
t("backslash", () => files.text("data\\\\note.txt"));
t("dot", () => files.text(".env"));
t("nodemod", () => files.text("node_modules/x/index.js"));
t("linkdir", () => files.text("out/secret.txt"));
t("case", () => files.text("Data/note.txt"));
`,
    "data/table.json": '\n  {"name": "table", "rows": [1, 2.5, "x", null, true]}\n',
    "data/again.js": 'import t from "./table.json" with { type: "json" };\nexport default t;\n',
    "data/note.txt": "héllo\n",
    "data/b.bin": Buffer.from([0, 1, 254, 255]),
    "data/bad.json": '{"a": 1,}',
    "data/bom.json": Buffer.from([0xef, 0xbb, 0xbf, 0x7b, 0x7d]),
    "data/deep.json": deep(256),
    "data/deep255.json": deep(255),
    "data/latin1.txt": Buffer.from("café", "latin1"),
    "big.txt": Buffer.alloc(MB4 + 1, 0x61),
    ".env": "TOKEN=secret",
    "node_modules/x/index.js": "x",
  });
  fs.symlinkSync(outside, path.join(dir, "out"));
  const game = new FakeGame({ modDir: dir });
  try {
    await game.start();
    await game.frames(2);
    const got = said(game);
    const want = {
      import: '{"name":"table","rows":[1,2.5,"x",null,true]} true',
      list: JSON.stringify(["big.txt", "data/again.js", "data/b.bin", "data/bad.json", "data/bom.json", "data/deep.json",
        "data/deep255.json", "data/latin1.txt", "data/note.txt", "data/table.json", "main.js", "mod.json"]),
      listdata: JSON.stringify(["data/again.js", "data/b.bin", "data/bad.json", "data/bom.json", "data/deep.json",
        "data/deep255.json", "data/latin1.txt", "data/note.txt", "data/table.json"]),
      listnone: "! NotFoundError", exists: "true", existsno: "false", existsdir: "false", size: "7", sizeno: "null",
      textSync: "! ContextError", text: '"héllo\\n"', bytes: "[0,1,254,255]", frozen: "true",
      json: '{"name":"table","rows":[1,2.5,"x",null,true]}', missing: "! NotFoundError", folder: "! NotFoundError",
      badjson: "! ArgumentError", bom: "! ArgumentError", deep: "! ArgumentError", deep255: '"object"',
      notutf8: "! ArgumentError", big: "! LimitError", dotdot: "! ArgumentError", abs: "! ArgumentError",
      drive: "! ArgumentError", backslash: "! ArgumentError", dot: "! ArgumentError", nodemod: "! ArgumentError",
      linkdir: "! NotFoundError", case: "! NotFoundError",
    };
    for (const [k, v] of Object.entries(want))
      assert.equal(got[k], v, k);
  } finally {
    game.stop();
  }
});

test("16 MB of reads a frame at most, and a file changed on disk read as it is now", async () => {
  const dir = mod({
    "main.js": PRELUDE + `
import { update } from "longshot/game";
let taken = 0, limits = 0;
for (let i = 0; i < 6; i++)
  try { files.bytes("four.bin"); taken++; } catch (e) { if (e.name === "LimitError") limits++; }
log.info("calls " + taken + " " + limits);
update.on((e) => { if (e.frame === 2) t("again", () => files.text("note.txt")); });
t("first", () => files.text("note.txt"));
`,
    "four.bin": Buffer.alloc(MB4), "note.txt": "one\n",
  }, { permissions: ["state.read"] });
  const game = new FakeGame({ modDir: dir });
  try {
    await game.start();
    await game.frames(1);
    fs.appendFileSync(path.join(dir, "note.txt"), "two\n");
    await game.frames(3);
    const texts = game.logs.map((l) => l.text);
    assert.ok(texts.includes("calls 4 2"), texts.join("\n"));
    const got = said(game);
    assert.equal(got.first, "! LimitError", "past 16 MB, a small read refused too");
    assert.equal(got.again, '"one\\ntwo\\n"');
  } finally {
    game.stop();
  }
});

test("a JSON import's refusals, as the game's", async () => {
  const cases = [
    ['import t from "./t.json";', { "t.json": "{}" }, /with \{ type: "json" \}/],
    ['import t from "./t.json" with { type: "css" };', { "t.json": "{}" }, /only/],
    ['import t from "./t.js" with { type: "json" };', { "t.js": "export default 1;" }, /a \.json file/],
    ['import t from "./t.json" with { type: "json" };', { "t.json": "{a: 1}" }, /not JSON/],
    ['import t from "./none.json" with { type: "json" };', {}, /no such file/],
    ['import t from "./.t.json" with { type: "json" };', { ".t.json": "{}" }, /never read/],
  ];
  for (const [main, files, why] of cases) {
    const game = new FakeGame({ modDir: mod({ "main.js": main, ...files }) });
    try {
      await assert.rejects(game.start(), why, main);
    } finally {
      game.stop();
    }
  }
});

test("a TypeScript mod's JSON import: oxc keeps its attribute, and the link check knows its default", async (t) => {
  const dir = mod({
    "src/main.ts": 'import log from "longshot/log";\nimport table from "../data/t.json" with { type: "json" };\n'
      + 'const n: number = table.rows.length;\nlog.info("ts = " + n);\n',
    "data/t.json": '{"rows": [1, 2, 3]}',
  }, { entry: "src/main.ts" });
  const c = await compiler(t, dir);
  if (!c)
    return;
  assert.equal(await linkCheck(dir, c, "src/main.ts"), true);
  const game = new FakeGame({ modDir: dir });
  try {
    await game.start();
    assert.equal(said(game).ts, "3");
  } finally {
    game.stop();
  }
  fs.writeFileSync(path.join(dir, "data/t.json"), "{,}");
  await assert.rejects(linkCheck(dir, c, "src/main.ts"), /not JSON/);
});

test("a worker's and the content module's sync reads; their async reads refused", async () => {
  const dir = mod({
    "content.js": PRELUDE + `
import table from "./data/t.json" with { type: "json" };
s("ctext", () => files.textSync("data/note.txt"));
s("cbytes", () => Array.from(new Uint8Array(files.bytesSync("data/b.bin"))));
s("cimport", () => table.name);
s("casync", () => files.text("data/note.txt"));
`,
    "main.js": PRELUDE + `
import { start } from "longshot/worker";
start("work.js").message.on((m) => log.info("worker = " + JSON.stringify(m)));
`,
    "work.js": `
import files from "longshot/files";
import table from "./data/t.json" with { type: "json" };
import { parent } from "longshot/worker";
let asyncName = "";
try { files.text("data/note.txt"); } catch (e) { asyncName = e.name; }
parent.post([files.textSync("data/note.txt"), new Uint8Array(files.bytesSync("data/b.bin"))[0], table.name, asyncName,
  files.list("data")]);
`,
    "data/t.json": '{"name": "t"}', "data/note.txt": "n", "data/b.bin": Buffer.from([9]),
  }, { content: "content.js", permissions: ["content.add"], multiplayer: "all" });
  const game = new FakeGame({ modDir: dir });
  try {
    await game.start();
    await game.frames(3);
    const got = said(game);
    assert.equal(got.ctext, '"n"');
    assert.equal(got.cbytes, "[9]");
    assert.equal(got.cimport, '"t"');
    assert.equal(got.casync, "! ContextError");
    assert.equal(got.worker, '["n",9,"t","ContextError",["data/b.bin","data/note.txt","data/t.json"]]');
  } finally {
    game.stop();
  }
});

test("lint checks a JSON import and a literal path; pack carries the data", () => {
  const dir = mod({
    "main.js": `
import files from "longshot/files";
import good from "./data/good.json" with { type: "json" };
import bad from "./data/bad.json" with { type: "json" };
import gone from "./data/gone.json" with { type: "json" };
import bare from "./data/good.json";
files.text("data/note.txt");
files.json("data/bad.json");
files.bytes("data/none.dat");
files.text("../up.txt");
files.text("test/fixture.txt");
files.exists("data/maybe.json");
`,
    "data/good.json": "{}", "data/bad.json": "{,}", "data/note.txt": "x", "test/fixture.txt": "x",
  });
  const { errors } = lintMod(dir);
  const has = (re) => errors.some((e) => re.test(e));
  assert.ok(has(/main\.js:4: .*data\/bad\.json.*not JSON/), errors.join("\n"));
  assert.ok(has(/main\.js:5: .*data\/gone\.json.*no such file/), errors.join("\n"));
  assert.ok(has(/main\.js:6: .*with \{ type: "json" \}/), errors.join("\n"));
  assert.ok(has(/main\.js:8: .*files\.json\("data\/bad\.json"\).*not JSON/), errors.join("\n"));
  assert.ok(has(/main\.js:9: .*data\/none\.dat.*no such file/), errors.join("\n"));
  assert.ok(has(/main\.js:10: .*\.\.\/up\.txt/), errors.join("\n"));
  assert.ok(has(/main\.js:11: .*test\/fixture\.txt.*pack leaves it out/), errors.join("\n"));
  assert.ok(!has(/main\.js:(3|7|12):/), errors.join("\n"));
  const names = packFiles(dir).map((f) => f.name);
  assert.ok(names.includes("data/good.json") && names.includes("data/note.txt") && !names.includes("test/fixture.txt"),
    names.join(", "));
});
