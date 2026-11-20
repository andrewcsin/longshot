// longshot-mod build: a TypeScript mod's src/ to the JavaScript the game loads, in dist/ (spec 7.2, 13).
//
// Every src/**/*.ts, .tsx and .mts (not .d.ts, not a *.test.ts) becomes dist/**/*.js and .mjs (a .tsx's JSX for
// longshot/ui's runtime), one ES module per file, with relative imports as written: a source imports `./format.js`, the
// name of the built file. The compiler is the mod's tsc (lib/compile.js: its node_modules, else LONGSHOT_TSC, else the
// PATH) with the mod's tsconfig.json, into a temporary folder; without one, Node's type stripping (.ts only). A .js or
// .mjs in src/ is copied as it is. Nothing is bundled, within the mod or across mods. dist/ belongs to the build: it is
// replaced each time. The build compiles and does not check types (tsc's noCheck): `longshot-mod check` does.
//
// After compiling, the built modules are linked (not run) as the game would link them, so an import that names no
// built file, an API module this version does not have, or a name a module does not export (a type imported without
// `import type`), fails here, not in the game. The API's modules are linked by their export lists (lib/schema.json).
//
// It also writes longshot-env.d.ts from mod.json's "requires" (lib/env-types.js, `longshot-mod types`), so the types
// a build is checked with always know which features the mod requires.
//
// With --source-maps (or "sourceMap": true in the mod's tsconfig.json) each built file gets its map beside it,
// dist/**/<file>.js.map (its source relative to it: "../src/main.ts"), named by the file's last line; the game reads them
// for the stack lines of a fault or a logged error (spec 7.2, host/modapi/sourcemap.c), and so does the fake game.
//
// A library mod (mod.json's "exports") also gets dist/mod.d.ts, its published declarations: each export async, as a
// call across mods is (lib/declarations.js). The portal publishes that file with the release (spec 9.8). It needs tsc
// (its declarations); without it the build says so and writes none. `--check` does not compare it.
//
// --check builds afresh in a temporary folder and compares that with dist/, writing nothing.

import fs from "node:fs";
import path from "node:path";
import vm from "node:vm";
import { pathToFileURL, fileURLToPath } from "node:url";
import { readManifest, schema } from "./fake-game.js";
import { writeEnvTypes } from "./env-types.js";
import { modDeclarations } from "./declarations.js";
import { builtName, compilerFor, header, isTypeScript, isTypeScriptMod, listFiles, sourceOfBuilt, tsconfigOf,
  tsconfigWarnings, tscEmit } from "./compile.js";

/**
 * Compiles a TypeScript mod (with tsc into a temporary folder, or with Node's type stripping in memory) and reads back
 * what it makes.
 * @returns {{compiler: string, warnings: string[], files: Map<string, string>}} files: dist-relative path ("/") ->
 *   the built text
 */
export function compileMod(modDir, { sourceMaps } = {}) {
  modDir = path.resolve(modDir);
  const { manifest, warnings } = readManifest(modDir);
  const srcDir = path.join(modDir, "src");
  if (!isTypeScriptMod(modDir))
    throw new Error(`${modDir}: no src/**/*.ts to build. A plain JavaScript mod needs no build: the game loads its `
      + `entry (${manifest.entry}) as it is`);
  const entry = path.join(modDir, manifest.entry);
  if (!sourceOfBuilt(modDir, entry))
    throw new Error(`mod.json's "entry" is "${manifest.entry}", which the build does not make. A TypeScript mod's entry `
      + "is the built file: \"dist/main.js\" for src/main.ts");
  const compiler = compilerFor(modDir);
  const sources = listFiles(srcDir).map((file) => ({ file, rel: path.relative(srcDir, file).split(path.sep).join("/") }))
    .filter(({ rel }) => !/\.test\.m?[jt]sx?$/.test(rel) && !/\.d\.m?ts$/.test(rel));   // (tests and declarations are not the mod's code)
  const files = new Map();
  const extra = [];
  // what tsc wrote, or Node's type stripping makes: {code, map} per built path (map null without source maps)
  let compiled;
  if (compiler.kind === "tsc") {
    const options = tsconfigOf(modDir, compiler.tsc);
    extra.push(...tsconfigWarnings(options));
    sourceMaps ??= options.sourceMap === true;
    const out = tscEmit(modDir, compiler.tsc, { rootDir: srcDir, include: [path.join(srcDir, "**", "*")],
      exclude: ["ts", "tsx", "mts"].map((e) => path.join(srcDir, "**", `*.test.${e}`)), sourceMaps, options });
    if (out.status !== 0)
      throw new Error(`tsc could not build ${modDir}:\n${out.diagnostics}`);
    compiled = (rel) => {
      const built = builtName(rel);
      const code = out.files.get(built);
      if (code === undefined)
        throw new Error(`tsc wrote no dist/${built} for src/${rel}`);
      const map = sourceMaps ? out.files.get(`${built}.map`) : null;
      return { code: code.replace(/\n?\/\/# sourceMappingURL=\S*\s*$/, "\n"), map: map ? JSON.parse(map) : null };
    };
  } else {
    sourceMaps ??= tsconfigSourceMap(modDir);
    compiled = (rel, file) => {
      const text = fs.readFileSync(file, "utf8");
      return sourceMaps ? compiler.compileMap(text, file) : { code: compiler.compile(text, file), map: null };
    };
  }
  for (const { file, rel } of sources) {
    const sourceRel = `src/${rel}`;
    if (isTypeScript(file)) {
      const built = builtName(rel);
      const { code, map } = compiled(rel, file);
      const body = header(sourceRel, compiler.name) + code + (code.endsWith("\n") ? "" : "\n");
      if (!map) {
        files.set(built, body);
        continue;
      }
      const name = built.split("/").pop();
      // (the header is one line more than the compiler wrote: the map's lines start one later)
      const source = path.relative(path.dirname(path.join(modDir, "dist", built)), file).split(path.sep).join("/");
      const out = { version: 3, file: name, sources: [source], names: map.names ?? [], mappings: `;${map.mappings}` };
      files.set(built, body + `//# sourceMappingURL=${name}.map\n`);
      files.set(`${built}.map`, JSON.stringify(out) + "\n");
    } else if (/\.m?js$/.test(rel)) {
      files.set(rel, fs.readFileSync(file, "utf8"));
    }
  }
  return { compiler: compiler.name, warnings: [...warnings, ...compiler.warnings, ...extra], files };
}

/** A module's export names, as the game's bindings make them (one namespace's members, its nested namespaces, and for
 *  "longshot" the error classes): null when the API has no such module, or it is reserved. */
export function apiExports(specifier) {
  const m = schema.modules.find((x) => x.name === specifier);
  if (!m || m.reserved)
    return null;
  if (m.js)
    return jsModuleExports(m.source, specifier);
  const names = specifier === "longshot" ? schema.errors.map((e) => e.name) : [];
  for (const n of schema.namespaces) {
    if (n.name === m.namespace)
      names.push(...n.constants.map((c) => c.name), ...n.functions.map((f) => f.name), ...(n.filters ?? []).map((f) => f.name),
        ...n.events.map((e) => e.name));   // (filters too: game.textShown is an export of "longshot/game")
    else if (n.parent === m.namespace)
      names.push(n.member);
  }
  return names;
}

// A module the host ships as JavaScript (longshot/ui, longshot/mods...): its exports are what its source makes, so the
// source (the fake game's copy) is run once in a context of its own with a stand-in for the host's part, and its objects'
// names read. Cached per source
const jsExports = new Map();
const JS_LIB = { "modapi/ui/runtime.js": "ui-runtime.js", "modapi/together/runtime.js": "together-runtime.js" };
function jsModuleExports(source, specifier) {
  if (!jsExports.has(source)) {
    let made = null;
    try {
      const file = path.join(path.dirname(fileURLToPath(import.meta.url)), JS_LIB[source]);
      const context = vm.createContext(Object.create(null));
      const factory = new vm.Script(fs.readFileSync(file, "utf8"), { filename: file }).runInContext(context);
      const stub = () => ({});
      const native = new Proxy(Object.create(null), {
        get: (t, k) => (k === "context" ? "mod" : k === "self" ? "local/build" : stub),
      });
      made = factory(native, { longshot: {}, game: {} });
    } catch {
      made = null;   // (not known here: the import's names are the game's to check)
    }
    jsExports.set(source, made);
  }
  const made = jsExports.get(source);
  return made && made[specifier] ? Object.keys(made[specifier]) : null;
}

/** Links the built modules as the game would (the API's modules and relative imports), without running them. Throws
 *  what fails. */
export async function linkCheck(modDir, files, entryRel) {
  if (typeof vm.SourceTextModule !== "function")
    return false;   // (needs --experimental-vm-modules, which bin/longshot-mod.js passes)
  const distDir = path.join(modDir, "dist");
  const context = vm.createContext(Object.create(null), { codeGeneration: { strings: false, wasm: false } });
  const modules = new Map();
  let crossMod = false;
  const load = (rel) => {
    if (!modules.has(rel)) {
      const m = new vm.SourceTextModule(files.get(rel), {
        context, identifier: pathToFileURL(path.join(distDir, rel)).href,
      });
      modules.set(rel, m);
    }
    return modules.get(rel);
  };
  const linker = async (specifier, referencing) => {
    const from = path.relative(distDir, fileURLToPath(referencing.identifier)).split(path.sep).join("/");
    if (specifier === "longshot" || specifier.startsWith("longshot/")) {
      const names = apiExports(specifier);
      if (!names && schema.modules.some((x) => x.name === specifier && x.js)) {
        crossMod = true;   // (a module the host ships as JavaScript whose names could not be read here: not checked)
        return new vm.SyntheticModule([], () => {}, { context });
      }
      if (!names)
        throw new Error(`dist/${from} imports "${specifier}": API ${schema.version} has no such module, or keeps it `
          + "for a later version");
      return new vm.SyntheticModule([...names, "default"], () => {}, { context, identifier: `longshot:${specifier}` });
    }
    if (specifier.startsWith("mod:")) {
      crossMod = true;
      return new vm.SyntheticModule([], () => {}, { context });
    }
    if (!specifier.startsWith("./") && !specifier.startsWith("../"))
      throw new Error(`dist/${from} imports "${specifier}": a mod imports the API's modules ("longshot/game"), its own `
        + "files by relative path and other mods as \"mod:owner/name\"; nothing else resolves in the game (spec 7.2)");
    if (/\.(m?ts|tsx)$/.test(specifier))
      throw new Error(`dist/${from} imports "${specifier}": name the built file (${builtName(specifier)}), which is `
        + "what the game finds");
    const target = path.posix.normalize(path.posix.join(path.posix.dirname(from), specifier));
    if (target.startsWith("../"))
      throw new Error(`dist/${from} imports "${specifier}", outside dist/: the build only makes files in dist/`);
    if (!files.has(target))
      throw new Error(`dist/${from} imports "${specifier}", and the build makes no dist/${target}`);
    return load(target);
  };
  const entry = load(entryRel);
  try {
    await entry.link(linker);
  } catch (err) {
    if (crossMod)
      return false;   // (another mod's exports are not known here: the check is the game's)
    throw err;
  }
  return true;
}

/**
 * longshot-mod build [dir] [--check]: writes dist/ (or, with check, compares it with a fresh build).
 * @returns {Promise<number>} the exit code
 */
export async function build({ modDir = ".", check = false, sourceMaps, print = (l) => console.log(l) } = {}) {
  modDir = path.resolve(modDir);
  const { manifest } = readManifest(modDir);
  if (!check)
    writeEnvTypes(modDir);   // (longshot-env.d.ts: what `requires` tells the types; --check writes nothing)
  const { compiler, warnings, files } = compileMod(modDir, { sourceMaps });
  for (const w of warnings)
    print(`warning: ${w}`);
  const entryRel = path.relative(path.join(modDir, "dist"), path.join(modDir, manifest.entry)).split(path.sep).join("/");
  await linkCheck(modDir, files, entryRel);
  if (typeof manifest.content === "string") {   // (and the content module, a module of its own: "dist/content.js")
    const contentRel = path.relative(path.join(modDir, "dist"), path.join(modDir, manifest.content)).split(path.sep).join("/");
    if (!files.has(contentRel))
      throw new Error(`mod.json's "content" is "${manifest.content}", which the build does not make. A TypeScript mod's `
        + "content module is the built file: \"dist/content.js\" for src/content.ts");
    await linkCheck(modDir, files, contentRel);
  }
  const distDir = path.join(modDir, "dist");
  if (check)
    return compareDist(modDir, compiler, files, print);
  const tmp = path.join(modDir, `.dist-${process.pid}`);
  fs.rmSync(tmp, { recursive: true, force: true });
  for (const [rel, text] of files) {
    const out = path.join(tmp, ...rel.split("/"));
    fs.mkdirSync(path.dirname(out), { recursive: true });
    fs.writeFileSync(out, text, "utf8");
  }
  const decl = modDeclarations(modDir, manifest);
  for (const p of decl.problems)
    print(`not ok - ${p}`);
  if (decl.problems.length) {
    fs.rmSync(tmp, { recursive: true, force: true });
    return 1;
  }
  if (decl.skipped)
    print(`warning: ${decl.skipped}`);
  if (decl.text)
    fs.writeFileSync(path.join(tmp, "mod.d.ts"), decl.text, "utf8");
  fs.rmSync(distDir, { recursive: true, force: true });
  fs.renameSync(tmp, distDir);
  print(`${manifest.id}: built ${files.size} file${files.size === 1 ? "" : "s"} into dist/ with ${compiler}`
    + (decl.text ? ", and its declarations dist/mod.d.ts" : ""));
  return 0;
}

// Whether the mod's tsconfig.json asks for source maps ("compilerOptions": { "sourceMap": true }); a file that is not
// plain JSON with comments (an "extends" is not followed) asks for none
function tsconfigSourceMap(modDir) {
  try {
    const text = fs.readFileSync(path.join(modDir, "tsconfig.json"), "utf8")
      .replace(/("(?:[^"\\]|\\.)*")|\/\/[^\n]*|\/\*[\s\S]*?\*\//g, (m, str) => str ?? "")
      .replace(/,(\s*[}\]])/g, "$1");
    return JSON.parse(text)?.compilerOptions?.sourceMap === true;
  } catch {
    return false;
  }
}

// The committed dist/ of an example against a fresh build. Byte for byte when the same compiler made it (its header
// names it); another compiler, or another version, writes other bytes for the same code, so that is said, not failed.
function compareDist(modDir, compiler, files, print) {
  const distDir = path.join(modDir, "dist");
  const have = new Map();
  if (fs.existsSync(distDir))
    for (const f of listFiles(distDir))
      have.set(path.relative(distDir, f).split(path.sep).join("/"), fs.readFileSync(f, "utf8"));
  const problems = [];
  let otherCompiler = null;
  for (const [rel, text] of files) {
    if (!have.has(rel)) {
      problems.push(`dist/${rel} is missing`);
      continue;
    }
    const old = have.get(rel);
    const made = /^\/\/ Built from \S+ by longshot-mod build \(([^)]*)\)/.exec(old);
    if (made && made[1] !== compiler && rel.match(/\.m?js$/) && text.startsWith("// Built from ")) {
      otherCompiler = made[1];
      continue;
    }
    if (old !== text) {
      const a = old.split("\n");
      const b = text.split("\n");
      let i = 0;
      while (i < a.length && a[i] === b[i])
        i++;
      problems.push(`dist/${rel} differs from a fresh build at line ${i + 1}:\n    committed: ${JSON.stringify(a[i] ?? "")}`
        + `\n    built:     ${JSON.stringify(b[i] ?? "")}`);
    }
  }
  for (const rel of have.keys())
    if (!files.has(rel) && rel !== "mod.d.ts")   // (a library's declarations: written with the type checker, not compared)
      problems.push(`dist/${rel} is not made by the build (from no source)`);
  if (problems.length) {
    print(`not ok - dist/ is not what the build makes now (run longshot-mod build ${modDir}):\n  ${problems.join("\n  ")}`);
    return 1;
  }
  if (otherCompiler)
    print(`ok - dist/ has every built file; built with ${otherCompiler}, so not compared byte for byte with ${compiler}`);
  else
    print(`ok - dist/ is what ${compiler} builds from src/`);
  return 0;
}
