// longshot-mod build: a TypeScript mod's src/ to the JavaScript the game loads, in dist/ (spec 7.2, 13).
//
// Every src/**/*.ts and .mts (not .d.ts) becomes dist/**/*.js and .mjs, one ES module per file, with relative imports
// as written: a source imports `./format.js`, the name of the built file. A .js or .mjs in src/ is copied as it is.
// Nothing is bundled, within the mod or across mods. dist/ belongs to the build: it is replaced each time.
//
// After compiling, the built modules are linked (not run) as the game would link them, so an import that names no
// built file, an API module this version does not have, or a name a module does not export (a type imported without
// `import type`), fails here, not in the game. The API's modules are linked by their export lists (lib/schema.json).
//
// It also writes longshot-env.d.ts from mod.json's "requires" (lib/env-types.js, `longshot-mod types`), so the types
// a build is checked with always know which features the mod requires.

import fs from "node:fs";
import path from "node:path";
import vm from "node:vm";
import { pathToFileURL, fileURLToPath } from "node:url";
import { readManifest, schema } from "./fake-game.js";
import { writeEnvTypes } from "./env-types.js";
import { compilerFor, header, isTypeScript, isTypeScriptMod, listFiles, sourceOfBuilt } from "./compile.js";

const builtName = (rel) => rel.replace(/\.ts$/, ".js").replace(/\.mts$/, ".mjs");

/**
 * Compiles a TypeScript mod in memory.
 * @returns {{compiler: string, warnings: string[], files: Map<string, string>}} files: dist-relative path ("/") ->
 *   the built text
 */
export function compileMod(modDir) {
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
  const files = new Map();
  for (const file of listFiles(srcDir)) {
    const rel = path.relative(srcDir, file).split(path.sep).join("/");
    if (/\.test\.m?[jt]s$/.test(rel) || /\.d\.m?ts$/.test(rel))
      continue;   // (tests and declarations are not the mod's code)
    const sourceRel = `src/${rel}`;
    if (isTypeScript(file)) {
      const code = compiler.compile(fs.readFileSync(file, "utf8"), file);
      files.set(builtName(rel), header(sourceRel, compiler.name) + code + (code.endsWith("\n") ? "" : "\n"));
    } else if (/\.m?js$/.test(rel)) {
      files.set(rel, fs.readFileSync(file, "utf8"));
    }
  }
  return { compiler: compiler.name, warnings: [...warnings, ...compiler.warnings], files };
}

/** A module's export names, as the game's bindings make them (one namespace's members, its nested namespaces, and for
 *  "longshot" the error classes): null when the API has no such module, or it is reserved. */
export function apiExports(specifier) {
  const m = schema.modules.find((x) => x.name === specifier);
  if (!m || m.reserved)
    return null;
  const names = specifier === "longshot" ? schema.errors.map((e) => e.name) : [];
  for (const n of schema.namespaces) {
    if (n.name === m.namespace)
      names.push(...n.constants.map((c) => c.name), ...n.functions.map((f) => f.name), ...n.events.map((e) => e.name));
    else if (n.parent === m.namespace)
      names.push(n.member);
  }
  return names;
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
    if (/\.m?ts$/.test(specifier))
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
export async function build({ modDir = ".", check = false, print = (l) => console.log(l) } = {}) {
  modDir = path.resolve(modDir);
  const { manifest } = readManifest(modDir);
  if (!check)
    writeEnvTypes(modDir);   // (longshot-env.d.ts: what `requires` tells the types; --check writes nothing)
  const { compiler, warnings, files } = compileMod(modDir);
  for (const w of warnings)
    print(`warning: ${w}`);
  const entryRel = path.relative(path.join(modDir, "dist"), path.join(modDir, manifest.entry)).split(path.sep).join("/");
  await linkCheck(modDir, files, entryRel);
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
  fs.rmSync(distDir, { recursive: true, force: true });
  fs.renameSync(tmp, distDir);
  print(`${manifest.id}: built ${files.size} file${files.size === 1 ? "" : "s"} into dist/ with ${compiler}`);
  return 0;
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
    if (!files.has(rel))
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
