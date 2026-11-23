// The longshot-mod commands lint, add, publish and dev, on mods made in a temporary folder (no game, no network):
//   node --test assets/modding/packages/mod-tools/test/
// (tests/test_mod_tools.py runs it.) sites port is tests/test_mod_sites_port.py's, with the lift's code.

import { test } from "node:test";
import assert from "node:assert/strict";
import fs from "node:fs";
import os from "node:os";
import path from "node:path";
import crypto from "node:crypto";
import { fileURLToPath } from "node:url";
import { lint, lintMod } from "../lib/lint.js";
import { blank, scanFile } from "../lib/scan.js";
import { add, includeTypes, setTopLevelArray } from "../lib/add.js";
import { publish, reviewOf } from "../lib/publish.js";
import { dev, restartFields, syncMod, MARK } from "../lib/dev.js";
import { chooseRelease, parseIndex, portalFetch } from "../lib/registry.js";
import { packFiles } from "../lib/pack.js";

const HERE = path.dirname(fileURLToPath(import.meta.url));
const ROOT = path.resolve(HERE, "..", "..", "..", "..", "..");
delete process.env.LONGSHOT_MOD_REGISTRY;
delete process.env.LONGSHOT_GAME;

const tmp = () => fs.mkdtempSync(path.join(os.tmpdir(), "longshot-mod-test-"));
const sha = (b) => crypto.createHash("sha256").update(b).digest("hex");

function makeMod(files, manifest = {}) {
  const dir = tmp();
  const m = { id: "mooki/test-mod", name: "Test Mod", version: "1.0.0", license: "MIT", api: "0.1", runtime: "js",
    entry: "main.js", game: { builds: ["*"] }, permissions: [], ...manifest };
  for (const k of Object.keys(m))
    if (m[k] === undefined)
      delete m[k];
  fs.writeFileSync(path.join(dir, "mod.json"), JSON.stringify(m, null, 2) + "\n");
  for (const [name, text] of Object.entries({ "main.js": "", ...files })) {
    fs.mkdirSync(path.dirname(path.join(dir, name)), { recursive: true });
    fs.writeFileSync(path.join(dir, name), text);
  }
  return dir;
}

const lines = () => {
  const out = [];
  const print = (l) => out.push(l);
  print.text = () => out.join("\n");
  return print;
};

// ---- lint ----

test("lint: state.write with multiplayer left at its default is said as the loader's refusal (the damage-tuner bug)", () => {
  const dir = makeMod({ "main.js": `import { damageTaken } from "longshot/rules";\ndamageTaken.add({ scale: 0.5 });\n` },
    { permissions: ["state.write"] });
  const print = lines();
  assert.equal(lint({ modDir: dir, print }), 1);
  assert.match(print.text(), /not ok - mod\.json: "permissions" has state\.write and "multiplayer" is left at its default, "local": the game's loader refuses/);
  assert.match(print.text(), /"multiplayer": "all"/);
  // and with "all" it is fine
  const fixed = makeMod({ "main.js": `import { damageTaken } from "longshot/rules";\ndamageTaken.add({ scale: 0.5 });\n` },
    { permissions: ["state.write"], multiplayer: "all" });
  assert.deepEqual(lintMod(fixed).errors, []);
});

test("lint: items.grant with an explicit \"local\" is refused too", () => {
  const dir = makeMod({ "main.js": `import { grant } from "longshot/items";\ngrant("Rupee");\n` },
    { permissions: ["items.grant"], multiplayer: "local" });
  assert.ok(lintMod(dir).errors.some((e) => /items\.grant and "multiplayer" is "local"/.test(e)));
});

test("lint: content.add and actors.spawn with multiplayer \"local\" are named as the loader's refusal (host/mod_manifest.c)", () => {
  const spawn = makeMod({ "main.js": `import actors from "longshot/actors";\nactors.spawn({ name: "Enemy_Bokoblin" });\n` },
    { permissions: ["actors.spawn"] });
  const errors = lintMod(spawn).errors;
  assert.ok(errors.some((e) => /"permissions" has actors\.spawn and "multiplayer" is left at its default/.test(e)), errors.join("\n"));
  assert.ok(!errors.some((e) => /undefined/.test(e)), errors.join("\n"));
  const content = makeMod({ "src/content.js": "export default {};\n" },
    { content: "src/content.js", permissions: ["content.add"], multiplayer: "local" });
  const errors2 = lintMod(content).errors;
  assert.ok(errors2.some((e) => /"permissions" has content\.add and "multiplayer" is "local"/.test(e)), errors2.join("\n"));
  assert.ok(!errors2.some((e) => /undefined/.test(e)), errors2.join("\n"));
});

test("lint: a permission used and not declared is an error; one declared and unused a warning", () => {
  const dir = makeMod({
    "main.js": [
      `import player from "longshot/player";`,
      `import { flags, update } from "longshot/game";`,
      `update.on(() => { if (flags.get("X")) player.set({ life: 4 }); });`,
    ].join("\n"),
  }, { permissions: ["storage"], multiplayer: "all" });
  const r = lintMod(dir);
  assert.ok(r.errors.some((e) => /uses state\.write.*main\.js:3 player\.set/.test(e)), r.errors.join("\n"));
  assert.ok(r.errors.some((e) => /uses state\.read.*game\.update/.test(e)), r.errors.join("\n"));
  assert.ok(r.warnings.some((w) => /declares storage, which the code does not seem to use/.test(w)));
});

test("lint: an unknown longshot module and a mod: import without its dependency", () => {
  const dir = makeMod({ "main.js": `import x from "longshot/nothing";\nimport { count } from "mod:mooki/item-names";\n` });
  const r = lintMod(dir);
  assert.ok(r.errors.some((e) => /"longshot\/nothing", which API 0\.1 does not have/.test(e)));
  assert.ok(r.errors.some((e) => /"mod:mooki\/item-names", which "dependencies" does not name/.test(e)));
  const ok = makeMod({ "main.js": `import { count } from "mod:mooki/item-names";\n` },
    { dependencies: ["mooki/item-names >= 1.0.0"] });
  assert.deepEqual(lintMod(ok).errors, []);
});

test("lint: UI surfaces and the network need their permissions", () => {
  const dir = makeMod({
    "main.js": `import { Hud, Text, h, mount } from "longshot/ui";\nimport net from "longshot/net";\n`
      + `mount(h(Hud, {}, h(Text, {}, "hi")));\nnet.connect("wss://tracker.example.org/ws");\n`,
  });
  const r = lintMod(dir);
  assert.ok(r.errors.some((e) => /uses ui\.hud/.test(e)), r.errors.join("\n"));
  assert.ok(r.errors.some((e) => /uses the network/.test(e)), r.errors.join("\n"));
  const ok = makeMod({
    "main.js": `import { Hud, h, mount } from "longshot/ui";\nimport net from "longshot/net";\n`
      + `mount(h(Hud, {}));\nnet.connect("wss://other.example.org/ws");\n`,
  }, { permissions: ["ui.hud"], net: ["wss://tracker.example.org"] });
  const r2 = lintMod(ok);
  assert.deepEqual(r2.errors, []);
  assert.ok(r2.warnings.some((w) => /wss:\/\/other\.example\.org is not in "net"/.test(w)), r2.warnings.join("\n"));
});

test("lint: budget hints", () => {
  const dir = makeMod({
    "main.js": `import { frame } from "longshot/game";\nimport { list } from "longshot/actors";\n`
      + `frame.on(() => { const all = list(); for (;;) { break; } });\n`,
  }, { permissions: ["actors.read"] });
  const r = lintMod(dir);
  assert.deepEqual(r.errors, []);
  assert.ok(r.hints.some((h) => /every frame/.test(h)));
  assert.ok(r.hints.some((h) => /main\.js:3: actors\.list\(\) with no filter/.test(h)));
  assert.ok(r.hints.some((h) => /main\.js:3: a loop with no end condition/.test(h)));
  const big = makeMod({ "main.js": "// x\n" + "x".repeat(2 * 1024 * 1024 + 10) });
  assert.ok(lintMod(big).errors.some((e) => /at most 2 MB/.test(e)));
});

test("lint: the game's own files: refused outside romfs/, held for approval in it", () => {
  const dir = makeMod({ "data/thing.dat": "SARC\u0000\u0000\u0000\u0000", "romfs/Pack/A.pack.zs": "x" });
  const r = lintMod(dir);
  assert.ok(r.errors.some((e) => /^data\/thing\.dat: a SARC archive, outside romfs\//.test(e)), r.errors.join("\n"));
  assert.ok(r.warnings.some((w) => /^romfs\/Pack\/A\.pack\.zs: .* in romfs\/: the portal holds/.test(w)));
});

test("lint: an animation of the author's is kept with its glTF: made again byte for byte, it passes; changed, it is refused", () => {
  const ex = path.join(ROOT, "assets", "modding", "examples", "puffed-cucco", "anims");
  const gltf = fs.readFileSync(path.join(ex, "puff.gltf"), "utf8");
  const anim = fs.readFileSync(path.join(ex, "puff.anim.bfres"));
  const dir = makeMod({ "anims/puff.gltf": gltf });
  fs.writeFileSync(path.join(dir, "anims/puff.anim.bfres"), anim);
  const r = lintMod(dir);
  assert.ok(!r.errors.some((e) => e.startsWith("anims/puff.anim.bfres")), r.errors.join("\n"));
  assert.ok(r.oks.some((o) => /^anims\/puff\.anim\.bfres: the mod's own animation/.test(o)));
  // (one byte of its curves changed: not what its glTF makes, so it may be the game's)
  const changed = Buffer.from(anim);
  changed[changed.length - 9] ^= 0x40;
  fs.writeFileSync(path.join(dir, "anims/puff.anim.bfres"), changed);
  assert.ok(lintMod(dir).errors.some((e) => /^anims\/puff\.anim\.bfres: a BFRES model, outside romfs\//.test(e)));
  // (and with no glTF beside it, the error says to keep it)
  fs.rmSync(path.join(dir, "anims/puff.gltf"));
  fs.writeFileSync(path.join(dir, "anims/puff.anim.bfres"), anim);
  assert.ok(lintMod(dir).errors.some((e) => /kept with the glTF longshot-mod anim made it of/.test(e)));
});

test("lint: comments and strings are not code", () => {
  const { bare, code } = blank(`// player.set()\nconst s = "player.set(1)"; /* x */ import a from "longshot/log";\n`);
  assert.ok(!bare.includes("player.set"));
  assert.ok(code.includes(`"longshot/log"`));
  assert.equal(bare.split("\n").length, 3);
  const dir = makeMod({ "main.js": `import player from "longshot/player";\nconst t = \`\${player.state().life} "x"\`;\n// player.set()\n` },
    { permissions: ["state.read"] });
  const s = scanFile(path.join(dir, "main.js"));
  assert.deepEqual(s.uses.map((u) => u.path), ["player.state"]);
});

test("lint: the example mods have no problems (but the one that breaks every rule)", () => {
  const examples = path.join(ROOT, "assets", "modding", "examples");
  const seen = [];
  const walk = (d) => {
    if (fs.existsSync(path.join(d, "mod.json")))
      return seen.push(d);
    for (const e of fs.readdirSync(d, { withFileTypes: true }))
      if (e.isDirectory() && e.name !== "node_modules" && e.name !== "variants" && !e.name.startsWith("."))
        walk(path.join(d, e.name));
  };
  walk(examples);
  assert.ok(seen.length >= 10);
  for (const d of seen) {
    if (path.basename(d) === "misbehaving")
      continue;
    const r = lintMod(d);
    assert.deepEqual(r.errors, [], `${path.relative(ROOT, d)}:\n${r.errors.join("\n")}`);
    // (each permission an example declares is one the scan sees it use; ui-cases, a test mod, asks for ui.hud unused)
    if (path.basename(d) !== "ui-cases")
      assert.deepEqual(r.warnings.filter((w) => /does not seem to use/.test(w)), [], path.relative(ROOT, d));
  }
});

// ---- add ----

function makeRegistry({ typesText = `declare module "mod:mooki/item-names" {\n  export function name(id: string): Promise<string>;\n}\n`,
  badHash = false } = {}) {
  const dir = tmp();
  fs.mkdirSync(path.join(dir, "types"), { recursive: true });
  fs.writeFileSync(path.join(dir, "types", "item-names.d.ts"), typesText);
  const rel = (version, api, review, extra = {}) => ({
    version, api, package: `packages/mooki.item-names_${version}.lsmod`, sha256: sha(version), size: 10, review,
    types: "types/item-names.d.ts", typesSha256: badHash ? sha("no") : sha(typesText),
    manifest: { id: "mooki/item-names", version, api, exports: ["name"], permissions: [] }, ...extra,
  });
  fs.writeFileSync(path.join(dir, "index.json"), JSON.stringify({
    format: 1,
    mods: {
      "mooki/item-names": { releases: [rel("1.0.0", "0.1", "published"), rel("2.0.0", "0.1", "published"),
        rel("2.5.0", "0.1", "withdrawn"), rel("3.0.0", "0.2", "published")] },
      "mooki/test-mod": { releases: [{ version: "1.0.0", api: "0.1", package: "p.lsmod", sha256: sha("t"),
        manifest: { id: "mooki/test-mod", version: "1.0.0", permissions: ["state.read"] }, review: "published" }] },
    },
  }));
  return dir;
}

test("registry: the newest published release for the mod's API that fits", () => {
  const index = parseIndex(fs.readFileSync(path.join(makeRegistry(), "index.json")));
  assert.equal(chooseRelease(index, "mooki/item-names", { api: "0.1" }).release.version, "2.0.0");
  assert.equal(chooseRelease(index, "mooki/item-names", { api: "0.1", op: "<", want: [2, 0, 0] }).release.version, "1.0.0");
  assert.equal(chooseRelease(index, "mooki/item-names", { api: "0.2" }).release.version, "3.0.0");
  assert.match(chooseRelease(index, "mooki/item-names", { api: "0.1", op: ">", want: [2, 0, 0] }).why, /no release/);
  assert.match(chooseRelease(index, "ana/minimap", { api: "0.1" }).why, /not in the registry/);
});

test("add: mod.json, package.json, the declarations, tsconfig.json and the lock file", async () => {
  const reg = makeRegistry();
  const dir = makeMod({ "package.json": `{\n  "name": "t",\n  "private": true\n}\n`,
    "tsconfig.json": `{\n  // a comment\n  "compilerOptions": {},\n  "include": ["src", "longshot-env.d.ts"]\n}\n` },
  { dependencies: ["? ana/minimap >= 1.1.0"] });
  const print = lines();
  assert.equal(await add({ spec: "mooki/item-names", modDir: dir, registry: reg, print }), 0, print.text());
  const m = JSON.parse(fs.readFileSync(path.join(dir, "mod.json"), "utf8"));
  assert.deepEqual(m.dependencies, ["? ana/minimap >= 1.1.0", "mooki/item-names >= 2.0.0"]);
  assert.match(fs.readFileSync(path.join(dir, "mod.json"), "utf8"), /\n  "name": "Test Mod",\n/);   // (as written)
  assert.deepEqual(JSON.parse(fs.readFileSync(path.join(dir, "package.json"), "utf8")).longshotDependencies,
    { "mooki/item-names": "2.0.0" });
  assert.match(fs.readFileSync(path.join(dir, "types", "mooki", "item-names.d.ts"), "utf8"), /declare module "mod:mooki\/item-names"/);
  const tsconfig = fs.readFileSync(path.join(dir, "tsconfig.json"), "utf8");
  assert.match(tsconfig, /"include": \["src", "longshot-env\.d\.ts", "types"\]/);
  assert.match(tsconfig, /\/\/ a comment/);
  const lock = JSON.parse(fs.readFileSync(path.join(dir, "longshot-lock.json"), "utf8"));
  assert.equal(lock.mods["mooki/item-names"].version, "2.0.0");
  assert.equal(lock.mods["mooki/item-names"].sha256, sha("2.0.0"));
  // the author's files stay out of the package
  const names = packFiles(dir).map((f) => f.name);
  assert.ok(!names.some((n) => n.startsWith("types/") || n === "longshot-lock.json"), names.join(" "));
  // again with a constraint: the entry is replaced, not added twice
  assert.equal(await add({ spec: "mooki/item-names < 2", modDir: dir, registry: reg, optional: true, print }), 0);
  assert.deepEqual(JSON.parse(fs.readFileSync(path.join(dir, "mod.json"), "utf8")).dependencies,
    ["? ana/minimap >= 1.1.0", "? mooki/item-names < 2.0.0"]);
  assert.equal(JSON.parse(fs.readFileSync(path.join(dir, "longshot-lock.json"), "utf8")).mods["mooki/item-names"].version, "1.0.0");
  assert.equal(lintMod(dir).errors.length, 0);
});

test("add: nothing is written when the declarations do not match the index", async () => {
  const dir = makeMod({});
  const before = fs.readFileSync(path.join(dir, "mod.json"), "utf8");
  const print = lines();
  assert.equal(await add({ spec: "mooki/item-names", modDir: dir, registry: makeRegistry({ badHash: true }), print }), 1);
  assert.match(print.text(), /do not match the index's hash/);
  assert.equal(fs.readFileSync(path.join(dir, "mod.json"), "utf8"), before);
  assert.ok(!fs.existsSync(path.join(dir, "types")));
});

test("add and publish: no registry, or the portal's address, is the portal that is not there yet (no network)", async () => {
  const dir = makeMod({});
  const print = lines();
  assert.equal(await add({ spec: "mooki/item-names", modDir: dir, print }), 1);
  assert.match(print.text(), /the mod portal does not exist yet \(it is milestone M12/);
  const print2 = lines();
  assert.equal(await add({ spec: "mooki/item-names", modDir: dir, registry: "https://portal.invalid/", print: print2 }), 1);
  assert.match(print2.text(), /does not exist yet/);
  await assert.rejects(portalFetch("https://portal.invalid/index.json"), { name: "PortalNotThereError" });
  assert.equal(await add({ spec: "Not An Id", modDir: dir, print: lines() }), 2);
});

test("add: a system mod (system/discord) is Longshot's own: mod.json's entry only, no registry, no types, no lock", async () => {
  const dir = makeMod({ "tsconfig.json": `{"include": ["src"]}` });
  const print = lines();
  assert.equal(await add({ spec: "system/discord", modDir: dir, optional: true, print }), 0, print.text());
  assert.deepEqual(JSON.parse(fs.readFileSync(path.join(dir, "mod.json"), "utf8")).dependencies, ["? system/discord"]);
  assert.match(print.text(), /a system mod: it comes with Longshot, nothing to download; its types are @longshot\/api's/);
  assert.ok(!fs.existsSync(path.join(dir, "types")) && !fs.existsSync(path.join(dir, "longshot-lock.json")));
  assert.equal(fs.readFileSync(path.join(dir, "tsconfig.json"), "utf8"), `{"include": ["src"]}`);
  assert.equal(await add({ spec: "system/discord >= 0.3.0", modDir: dir, print: lines() }), 0);
  assert.deepEqual(JSON.parse(fs.readFileSync(path.join(dir, "mod.json"), "utf8")).dependencies, ["system/discord >= 0.3.0"]);
  // (its declarations: @longshot/api's, from the system mod's dist/mod.d.ts, modapi/generate.py)
  assert.match(fs.readFileSync(path.join(ROOT, "assets", "modding", "packages", "api", "longshot.d.ts"), "utf8"),
    /declare module "mod:system\/discord" \{\n[^]*export function setActivity\(/);
});

test("add: a mod's own .longshot-mod.json names its registry", async () => {
  const dir = makeMod({ ".longshot-mod.json": JSON.stringify({ registry: makeRegistry() }) });
  assert.equal(await add({ spec: "mooki/item-names", modDir: dir, print: lines() }), 0);
});

test("setTopLevelArray and includeTypes", () => {
  assert.equal(setTopLevelArray(`{\n  "id": "a/b"\n}\n`, "dependencies", ["x/y"]), `{\n  "id": "a/b",\n  "dependencies": ["x/y"]\n}\n`);
  assert.equal(setTopLevelArray(`{"id": "a/b", "dependencies": ["q/r"], "x": 1}`, "dependencies", ["x/y"]),
    `{"id": "a/b", "dependencies": ["x/y"], "x": 1}`);
  assert.equal(includeTypes(`{"include": ["src", "types"]}`), null);
  assert.equal(includeTypes(`{"include": []}`), `{"include": ["types"]}`);
});

// ---- publish ----

test("publish --dry-run: the package and its record; without it the upload is refused", async () => {
  const dir = makeMod({ "main.js": `import player from "longshot/player";\nplayer.state();\n`, "README.md": "hi\n" },
    { permissions: ["state.read"] });
  const print = lines();
  assert.equal(await publish({ modDir: dir, dryRun: true, print }), 0, print.text());
  const out = path.join(dir, ".longshot", "publish");
  const pkg = fs.readFileSync(path.join(out, "mooki.test-mod_1.0.0.lsmod"));
  const rec = JSON.parse(fs.readFileSync(path.join(out, "mooki.test-mod_1.0.0.release.json"), "utf8"));
  assert.equal(rec.sha256, sha(pkg));
  assert.equal(rec.size, pkg.length);
  assert.deepEqual(rec.files, ["main.js", "mod.json", "README.md"].sort());
  assert.equal(rec.review, "automatic");
  assert.equal(rec.signature, null);
  assert.match(print.text(), /dry run: nothing uploaded/);
  const print2 = lines();
  assert.equal(await publish({ modDir: dir, print: print2 }), 1);
  assert.match(print2.text(), /not uploaded: .*the mod portal does not exist yet/);
  assert.ok(!packFiles(dir).some((f) => f.name.startsWith(".longshot")));
});

test("publish: refused for a local/ id, a lint problem, or a version the registry has; a new medium permission waits for a person", async () => {
  const local = makeMod({}, { id: "local/thing" });
  assert.equal(await publish({ modDir: local, dryRun: true, print: lines() }), 1);
  const broken = makeMod({}, { permissions: ["state.write"] });
  const p = lines();
  assert.equal(await publish({ modDir: broken, dryRun: true, print: p }), 1);
  assert.match(p.text(), /multiplayer/);
  const reg = makeRegistry();
  const same = makeMod({}, { permissions: [] });
  const p2 = lines();
  assert.equal(await publish({ modDir: same, dryRun: true, registry: reg, print: p2 }), 1);
  assert.match(p2.text(), /1\.0\.0 is not newer than 1\.0\.0/);
  const next = makeMod({ "main.js": `import player from "longshot/player";\nplayer.set({ life: 1 });\n` },
    { version: "1.1.0", permissions: ["state.write"], multiplayer: "all" });
  const p3 = lines();
  assert.equal(await publish({ modDir: next, dryRun: true, registry: reg, print: p3 }), 0, p3.text());
  const rec = JSON.parse(fs.readFileSync(path.join(next, ".longshot", "publish", "mooki.test-mod_1.1.0.release.json"), "utf8"));
  assert.equal(rec.review, "person");
  assert.deepEqual(rec.permissionsAdded, ["state.write"]);
  assert.deepEqual(rec.permissionsRemoved, ["state.read"]);
});

test("reviewOf: the portal's table (spec 15.4)", () => {
  assert.equal(reviewOf({ permissions: ["state.read"] }, ["main.js"], null).review, "automatic");
  assert.equal(reviewOf({ permissions: [] }, ["romfs/a.txt"], null).review, "person");
  assert.equal(reviewOf({ permissions: ["hooks.unsafe"] }, [], null).review, "person");
  assert.equal(reviewOf({ permissions: ["net:*"] }, [], null).review, "person");
  assert.equal(reviewOf({ permissions: ["net:wss://a.example.org"] }, [], { permissions: [] }).review, "automatic");
  assert.equal(reviewOf({ permissions: ["state.write"] }, [], { permissions: ["state.write"] }).review, "automatic");
  // native code (the unsafe tier's strongest step, docs/modding/native.md): its permission or its native/ folder
  const native = reviewOf({ permissions: ["native"] }, ["native/mod.c"], { permissions: ["native"] });
  assert.equal(native.review, "person");
  assert.ok(native.why.some((w) => /unsafe \(native, native\/\)/.test(w)), native.why.join("\n"));
  assert.equal(reviewOf({ permissions: [] }, ["native/mod.c"], null).review, "person");
});

// ---- dev ----

test("dev --once: the copy in mods/<owner>/<name>, only what changed written, what went removed", async () => {
  const dir = makeMod({ "main.js": "export {};\n", "assets/a.txt": "a", "assets/b.txt": "b", "test/x.test.js": "" });
  const mods = tmp();
  const dest = path.join(mods, "mooki", "test-mod");
  const p = lines();
  assert.equal(await dev({ modDir: dir, mods, once: true, print: p }), 0, p.text());
  assert.ok(fs.existsSync(path.join(dest, MARK)));
  assert.equal(fs.readFileSync(path.join(dest, "assets", "a.txt"), "utf8"), "a");
  assert.ok(!fs.existsSync(path.join(dest, "test")));
  assert.match(p.text(), /copied to .*: assets\/a\.txt, assets\/b\.txt, main\.js, mod\.json/);
  // (hot reload is every player's, dev mode or not: docs/modding/dev.md)
  assert.doesNotMatch(p.text(), /in dev mode/);
  assert.match(p.text(), /the game reloads it within a second: hot reload is on unless HOS_MODS_WATCH=0\)/);
  // nothing changed: nothing written (no reload)
  const p2 = lines();
  await dev({ modDir: dir, mods, once: true, print: p2 });
  assert.match(p2.text(), /nothing changed .* so no reload/);
  // --reload: touched
  const p3 = lines();
  await dev({ modDir: dir, mods, once: true, reload: true, print: p3 });
  assert.match(p3.text(), /mod\.json \(touched\)/);
  // one file changed, one gone
  fs.writeFileSync(path.join(dir, "main.js"), "export const x = 1;\n");
  fs.rmSync(path.join(dir, "assets", "b.txt"));
  const r = syncMod(dir, dest, "mooki/test-mod");
  assert.deepEqual(r, { written: ["main.js"], removed: ["assets/b.txt"] });
  assert.ok(!fs.readdirSync(path.join(dest, "assets")).some((n) => n.includes("longshot-dev-tmp")));
});

test("dev: another mod's folder, or a folder of no mod, is never replaced", () => {
  const dir = makeMod({});
  const mods = tmp();
  const dest = path.join(mods, "mooki", "test-mod");
  fs.mkdirSync(dest, { recursive: true });
  fs.writeFileSync(path.join(dest, "mod.json"), JSON.stringify({ id: "ana/other" }));
  assert.throws(() => syncMod(dir, dest, "mooki/test-mod"), /holds ana\/other/);
  fs.rmSync(path.join(dest, "mod.json"));
  fs.writeFileSync(path.join(dest, "keep.txt"), "mine");
  assert.throws(() => syncMod(dir, dest, "mooki/test-mod"), /not a copy of/);
  assert.equal(fs.readFileSync(path.join(dest, "keep.txt"), "utf8"), "mine");
});

test("dev: where the game is, and what takes a restart", async () => {
  const dir = makeMod({});
  const p = lines();
  assert.equal(await dev({ modDir: dir, once: true, print: p }), 2);
  assert.match(p.text(), /where is the game\?/);
  const game = tmp();
  fs.writeFileSync(path.join(game, "longshot_version.txt"), "x\n");
  fs.writeFileSync(path.join(dir, ".longshot-mod.json"), JSON.stringify({ game }));
  assert.equal(await dev({ modDir: dir, once: true, print: lines() }), 0);
  assert.ok(fs.existsSync(path.join(game, "mods", "mooki", "test-mod", "mod.json")));
  assert.deepEqual(restartFields({ permissions: ["a"], name: "x" }, { permissions: ["a", "b"], name: "y" }), ["permissions"]);
});
