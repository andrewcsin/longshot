// TypeScript mods as the examples are written (all of assets/modding/examples), run with no build step: TSX compiled for
// longshot/ui's JSX runtime, a content module in TypeScript, imports naming ./x.js finding ./x.ts, enums (which oxc
// compiles), a compile error named file:line:col as the game names it, the link check knowing every export of the API's
// modules, and the fake RomFS one object for the unsafe tier and the content stage. On mods made in a temporary folder
// (no game):
//   node --experimental-vm-modules --test assets/modding/packages/mod-tools/test/
// (tests/test_mod_tools.py runs it.) The tests that compile skip, saying so, where oxc-transform is not installed
// (lib/compile.js: mod-tools' dependency, the mod's node_modules, or LONGSHOT_OXC_TRANSFORM).

import { test } from "node:test";
import assert from "node:assert/strict";
import fs from "node:fs";
import os from "node:os";
import path from "node:path";
import { linkCheck } from "../lib/link.js";
import { compileSource, findTsc, loadCompiler, OXC_OPTIONS } from "../lib/compile.js";
import { pack, packFiles } from "../lib/pack.js";
import { modDeclarations, moduleBody, sameDeclarations } from "../lib/declarations.js";
import { FakeGame } from "../lib/fake-game.js";

const tmp = () => fs.mkdtempSync(path.join(os.tmpdir(), "longshot-mod-ts-test-"));

function makeMod(files, manifest = {}) {
  const dir = tmp();
  const m = { id: "mooki/ts-mod", name: "TS Mod", version: "1.0.0", license: "MIT", api: "0.1", runtime: "js",
    entry: "src/main.ts", game: { builds: ["*"] }, permissions: [], ...manifest };
  fs.writeFileSync(path.join(dir, "mod.json"), JSON.stringify(m, null, 2) + "\n");
  for (const [name, text] of Object.entries(files)) {
    fs.mkdirSync(path.dirname(path.join(dir, name)), { recursive: true });
    fs.writeFileSync(path.join(dir, name), text);
  }
  return dir;
}

// (the compiler, or the test's skip when oxc-transform is not installed)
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

test("a .tsx runs from its source, its JSX for longshot/ui's runtime, with no jsx option in its tsconfig", async (t) => {
  const dir = makeMod({
    "src/main.tsx": 'import { Hud, Text, mount } from "longshot/ui";\n'
      + "const Hello = ({ who }: { who: string }) => <Hud><Text>{`hello ${who}`}</Text></Hud>;\n"
      + 'mount(<Hello who="Link" />);\n',
    "tsconfig.json": JSON.stringify({ compilerOptions: { target: "ES2023", strict: true } }),
  }, { entry: "src/main.tsx", permissions: ["ui.hud"] });
  const c = await compiler(t, dir);
  if (!c)
    return;
  const { code } = compileSource(c, fs.readFileSync(path.join(dir, "src", "main.tsx"), "utf8"), "src/main.tsx");
  assert.match(code, /from "longshot\/ui\/jsx-runtime"/);
  assert.ok(!code.includes("<Hud>"), "no JSX is left for the game");
  const game = new FakeGame({ modDir: dir });   // (the fake game runs src/main.tsx, compiled as it loads, as the game does)
  await game.frames(1);
  assert.equal(game.ui.text(), "hello Link");
  game.stop();
});

test("a content module in TypeScript: src/content.ts runs before the entry", async (t) => {
  const dir = makeMod({
    "src/content.ts": 'import { item } from "longshot/content";\n'
      + 'const id: string = item({ id: "Rupee7", from: "Obj_Rupee_Blue", getMessage: { en: "Seven!" } });\n'
      + 'export default id;\n',
    "src/main.ts": 'import log from "longshot/log";\nlog.info("entry");\n',
  }, { content: "src/content.ts", permissions: ["content.add"], multiplayer: "all" });
  if (!(await compiler(t, dir)))
    return;
  const game = new FakeGame({ modDir: dir });
  await game.start();
  assert.equal(game.content.error, null);
  assert.deepEqual(Object.keys(game.content.names), ["Rupee7"]);
  game.stop();
});

test("./x.js finds ./x.ts; an enum and a namespace compile; the fake game runs the sources as they are now", async (t) => {
  const dir = makeMod({
    "src/format.ts": "export enum Kind { A = 1, B }\nexport namespace N { export const two = 2; }\n"
      + "export const show = (k: Kind): string => `kind ${k}`;\n",
    "src/main.ts": 'import log from "longshot/log";\nimport { Kind, N, show } from "./format.js";\n'
      + "log.info(show(Kind.B) + \" \" + N.two);\n",
  });
  if (!(await compiler(t, dir)))
    return;
  let game = new FakeGame({ modDir: dir });
  await game.start();
  assert.deepEqual(game.logs.map((l) => l.text), ["kind 2 2"]);
  game.stop();
  fs.writeFileSync(path.join(dir, "src", "main.ts"), 'import log from "longshot/log";\nlog.info("changed");\n');
  game = new FakeGame({ modDir: dir });
  await game.start();
  assert.deepEqual(game.logs.map((l) => l.text), ["changed"]);
  game.stop();
});

test("a module that does not parse is refused, named file:line:col as the game names it", async (t) => {
  const dir = makeMod({ "src/main.ts": "const a = 1;\nconst b = ;\n" });
  const c = await compiler(t, dir);
  if (!c)
    return;
  assert.throws(() => compileSource(c, "const a = 1;\nconst b = ;\n", "src/main.ts"), /^CompileError: src\/main\.ts:2:11: /);
  await assert.rejects(new FakeGame({ modDir: dir }).start(), /src\/main\.ts:2:11: /);
});

test("the game's options: ES2023, a module, longshot/ui's automatic JSX runtime, a source map", () => {
  assert.deepEqual(OXC_OPTIONS("src/a.tsx"), { lang: "tsx", sourceType: "module", target: "es2023",
    jsx: { runtime: "automatic", importSource: "longshot/ui" }, sourcemap: true });
  assert.equal(OXC_OPTIONS("src/a.ts").lang, "ts");
  assert.equal(OXC_OPTIONS("src/a.mts").lang, "ts");
});

// (an import a TypeScript module never uses is a type's to oxc, as to tsc: it is dropped, so each is used here)
test("the link check knows a namespace's filters as exports: game.textShown of longshot/game", async (t) => {
  const dir = makeMod({});
  const c = await compiler(t, dir);
  if (!c)
    return;
  const files = new Map([["src/main.ts", 'import { textShown, update } from "longshot/game";\nexport { textShown, update };\n']]);
  assert.equal(await linkCheck(dir, c, "src/main.ts", files), true);
  await assert.rejects(linkCheck(dir, c, "src/main.ts", new Map([["src/main.ts", 'import { noSuch } from "longshot/game";\nnoSuch();\n']])),
    /does not provide an export named 'noSuch'/);
  await assert.rejects(linkCheck(dir, c, "src/main.ts", new Map([["src/main.ts", 'import { x } from "./gone.js";\nx();\n']])),
    /src\/main\.ts imports "\.\/gone\.js", and the mod has no src\/gone\.js \(nor its \.ts or \.tsx\)/);
});

test("pack packs src/ (not its tests and declarations), and no dist/", () => {
  const dir = makeMod({ "src/main.ts": "export {};\n", "src/main.test.ts": "", "src/types.d.ts": "", "test/a.test.ts": "",
    "assets/a.png": "x", "tsconfig.json": "{}", "package.json": "{}", "mod.d.ts": "declare module \"mod:mooki/ts-mod\" {}\n" });
  assert.deepEqual(packFiles(dir).map((f) => f.name), ["assets/a.png", "mod.d.ts", "mod.json", "src/main.ts"]);
  assert.equal(typeof pack, "function");
});

test("game.romfs is the unsafe tier's (add, remove) and holds the content stage's file names", () => {
  const dir = makeMod({ "main.js": "" }, { entry: "main.js" });
  const game = new FakeGame({ modDir: dir, romfs: { actors: ["Obj_Rupee_Blue"] } });
  assert.equal(typeof game.romfs.add, "function");
  game.romfs.add("Event/example.txt", "a file").remove("Event/example.txt");
  assert.deepEqual(game.romfs.actors, ["Obj_Rupee_Blue"]);
  assert.deepEqual(game.romfs.mals, ["Mals/USen.Product.100.sarc.zs"]);
  game.stop();
});

test("tsc is found from LONGSHOT_TSC when the mod has none", () => {
  const dir = makeMod({});
  const fake = path.join(dir, "fake-tsc.mjs");
  fs.writeFileSync(fake, 'console.log("Version 9.8.7");\n');
  const before = process.env.LONGSHOT_TSC;
  process.env.LONGSHOT_TSC = fake;
  try {
    const tsc = findTsc(dir);
    assert.equal(tsc?.name, "typescript 9.8.7");
    assert.equal(tsc.from, "LONGSHOT_TSC");
  } finally {
    if (before === undefined)
      delete process.env.LONGSHOT_TSC;
    else
      process.env.LONGSHOT_TSC = before;
  }
});

test("a library's declarations, read from tsc's: re-exports, overloads, a function in a const, a package's types", () => {
  const files = new Map([
    ["main.d.ts", 'import type { Value } from "longshot";\nexport { add as a } from "./x.js";\n/** Bee. */\n'
      + "export declare const b: <T extends Value>(v: T, ...rest: string[]) => T[];\n"
      + "export declare function c(n?: number): Promise<string>;\nexport declare function c(n: string): Promise<string>;\n"
      + "declare function dd(x?: number): boolean;\nexport { dd as d };\nexport declare const k = 5;\n"
      + "export interface Shape {\n    x: number;\n}\nexport * from \"./more.js\";\n"],
    ["x.d.ts", "/**\n * Adds.\n * @param p the thing\n */\nexport declare function add(p: {\n    x: number;\n    y: number;\n}): number;\n"],
    ["more.d.ts", "export declare function more(): void;\n"],
  ]);
  const { body, problems } = moduleBody(files, "main.d.ts", ["a", "b", "c", "d", "more", "k", "Shape", "nope"]);
  assert.equal(body, '  import type { Value } from "longshot";\n'
    + "  /** Adds. */\n"
    + "  export function a(p: { x: number; y: number; }): Promise<Awaited<number>>;\n"
    + "  /** Bee. */\n"
    + "  export function b<T extends Value>(v: T, ...rest: string[]): Promise<Awaited<T[]>>;\n"
    + "  export function c(n?: number): Promise<Awaited<Promise<string>>>;\n"
    + "  export function c(n: string): Promise<Awaited<Promise<string>>>;\n"
    + "  export function d(x?: number): Promise<Awaited<boolean>>;\n"
    + "  export function more(): Promise<Awaited<void>>;\n");
  assert.deepEqual(problems, [
    "mod.json's \"exports\" names k, which is not a function (another mod calls an export)",
    "mod.json's \"exports\" names Shape, which is not a function (another mod calls an export)",
    "mod.json's \"exports\" names nope, which the entry module (main.d.ts) does not export",
  ]);
});

test("a library's guarded export (mods-together's guard()) is a function in its declarations, its types the API's", (t) => {
  const dir = makeMod({
    "src/main.ts": 'import { guard } from "longshot/mods";\nimport items from "longshot/items";\n\n'
      + 'export const grant = guard("items.grant", (item: string) => items.grant(item));\n',
    "tsconfig.json": JSON.stringify({ compilerOptions: { target: "ES2023", lib: ["ES2023"], module: "NodeNext",
      moduleResolution: "NodeNext", types: ["@longshot/api"], strict: true, noEmit: true }, include: ["src"] }),
  }, { id: "mooki/guarded", exports: ["grant"], permissions: ["items.grant"], multiplayer: "all" });
  if (!findTsc(dir))
    return t.skip("no tsc here");
  // (the API's types where npm install puts them: the mod's node_modules)
  const api = path.resolve(path.dirname(new URL(import.meta.url).pathname), "..", "..", "api");
  fs.cpSync(api, path.join(dir, "node_modules", "@longshot", "api"), { recursive: true });
  const decl = modDeclarations(dir, JSON.parse(fs.readFileSync(path.join(dir, "mod.json"), "utf8")));
  assert.deepEqual(decl.problems, []);
  assert.match(decl.text, /export function grant\(item: string\): Promise<Awaited<import\("longshot"\)\.GrantState>>;/);
});

test("a library example's committed mod.d.ts is what longshot-mod types writes from its exports now", (t) => {
  // (the examples, assets/modding/examples, and the system mods, game/mods)
  const modding = path.resolve(path.dirname(new URL(import.meta.url).pathname), "..", "..", "..");
  const libs = [];
  for (const top of [path.join(modding, "examples"), path.join(modding, "..", "..", "game", "mods")])
    for (const f of fs.readdirSync(top, { recursive: true }))
      if (path.basename(String(f)) === "mod.json" && !String(f).includes("node_modules")
        && !String(f).includes("variants")) {
        const dir = path.join(top, path.dirname(String(f)));
        const manifest = JSON.parse(fs.readFileSync(path.join(dir, "mod.json"), "utf8"));
        if (Array.isArray(manifest.exports) && manifest.exports.length)
          libs.push({ dir, manifest });
      }
  assert.ok(libs.some((l) => l.manifest.id === "local/example-lib"), "lib-and-dependent's lib is found");
  assert.ok(libs.some((l) => path.basename(l.dir) === "discord"), "the Discord system mod's exports are found");
  for (const { dir, manifest } of libs) {
    const file = path.join(dir, "mod.d.ts");
    assert.ok(fs.existsSync(file), `${dir}: a library commits its mod.d.ts (longshot-mod types)`);
    if (!findTsc(dir))
      return t.skip("no tsc here: the declarations were not made again");
    const decl = modDeclarations(dir, manifest);
    assert.deepEqual(decl.problems, []);
    assert.ok(sameDeclarations(fs.readFileSync(file, "utf8"), decl.text),
      `${file} is not what longshot-mod types writes now:\n${decl.text}`);
  }
});
