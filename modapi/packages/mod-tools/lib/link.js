// The link check of `longshot-mod check` (spec 7.2, 13): a mod's modules compiled as the game compiles them (oxc,
// lib/compile.js) and linked, not run, as the game links them, so an import that names no file of the mod, an API
// module this version does not have, or a name a module does not export (a type imported without `import type`) fails
// here, not in the game. The API's modules are linked by their export lists (lib/schema.json).

import fs from "node:fs";
import path from "node:path";
import vm from "node:vm";
import { pathToFileURL, fileURLToPath } from "node:url";
import { schema } from "./fake-game.js";
import { compileSource, helperSource, isTypeScript, resolveSourceImport } from "./compile.js";
import { importKind, parseJson, pathProblem, textOf } from "./fake-files.js";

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
        get: (t, k) => (k === "context" ? "mod" : k === "self" ? "local/check" : stub),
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

/**
 * Links a mod's module (entryRel: its path in the mod's folder, "src/main.ts") and what it imports as the game would,
 * without running them. files (optional): rel -> source text, for modules not on disk (a test's). Throws what fails;
 * false when the check could not be made (another mod's exports, or no vm modules), true when it linked.
 */
export async function linkCheck(modDir, compiler, entryRel, files = null) {
  if (typeof vm.SourceTextModule !== "function")
    return false;   // (needs --experimental-vm-modules, which bin/longshot-mod.js passes)
  modDir = path.resolve(modDir);
  const context = vm.createContext(Object.create(null), { codeGeneration: { strings: false, wasm: false } });
  const modules = new Map();
  let crossMod = false;
  const read = (rel) => (files ? files.get(rel) : fs.readFileSync(path.join(modDir, ...rel.split("/")), "utf8"));
  const load = (rel) => {
    if (!modules.has(rel)) {
      const text = read(rel);
      const code = isTypeScript(rel) ? compileSource(compiler, text, rel).code : text;
      modules.set(rel, new vm.SourceTextModule(code, {
        context, identifier: pathToFileURL(path.join(modDir, ...rel.split("/"))).href,
      }));
    }
    return modules.get(rel);
  };
  const resolve = (target) => {
    if (!files)
      return resolveSourceImport(path.join(modDir, ...target.split("/")))
        ?.slice(modDir.length + 1).split(path.sep).join("/") ?? null;
    if (files.has(target))
      return target;
    const m = /^(.*)\.(m?)js$/.exec(target);
    for (const c of m ? [`${m[1]}.${m[2]}ts`, ...(m[2] ? [] : [`${m[1]}.tsx`])] : [])
      if (files.has(c))
        return c;
    return null;
  };
  const linker = async (specifier, referencing, extra) => {
    const from = path.relative(modDir, fileURLToPath(referencing.identifier)).split(path.sep).join("/");
    let json;
    try {
      json = importKind(specifier, extra?.attributes);
    } catch (err) {
      throw new Error(`${from}: ${err.message}`);
    }
    if (specifier === "longshot" || specifier.startsWith("longshot/")) {
      const names = apiExports(specifier);
      if (!names && schema.modules.some((x) => x.name === specifier && x.js)) {
        crossMod = true;   // (a module the host ships as JavaScript whose names could not be read here: not checked)
        return new vm.SyntheticModule([], () => {}, { context });
      }
      if (!names)
        throw new Error(`${from} imports "${specifier}": API ${schema.version} has no such module, or keeps it `
          + "for a later version");
      return new vm.SyntheticModule([...names, "default"], () => {}, { context, identifier: `longshot:${specifier}` });
    }
    const helper = helperSource(specifier);   // (a runtime helper the game provides: `using`'s)
    if (helper !== null)
      return new vm.SourceTextModule(helper, { context, identifier: specifier });
    if (specifier.startsWith("mod:")) {
      crossMod = true;
      return new vm.SyntheticModule([], () => {}, { context });
    }
    if (!specifier.startsWith("./") && !specifier.startsWith("../"))
      throw new Error(`${from} imports "${specifier}": a mod imports the API's modules ("longshot/game"), its own `
        + "files by relative path and other mods as \"mod:owner/name\"; nothing else resolves in the game (spec 7.2)");
    const target = path.posix.normalize(path.posix.join(path.posix.dirname(from), specifier));
    if (target.startsWith("../"))
      throw new Error(`${from} imports "${specifier}", outside the mod's folder`);
    if (json) {   // (a JSON module: the file there and JSON, by the game's rules; its one export is default)
      const problem = pathProblem(target);
      let text = problem ? null : files ? files.get(target) ?? null : null;
      if (!problem && !files)
        try {
          text = textOf(fs.readFileSync(path.join(modDir, ...target.split("/"))));
        } catch {
          text = undefined;
        }
      if (problem || text === undefined || (files && !files.has(target)))
        throw new Error(`${from} imports "${specifier}", and ${problem ? problem : `the mod has no ${target}`}`);
      const j = text === null ? { why: "not UTF-8 text" } : parseJson(text);
      if (j.why)
        throw new Error(`${from} imports "${specifier}": ${target}: ${j.why}`);
      return new vm.SyntheticModule(["default"], () => {}, { context, identifier: pathToFileURL(path.join(modDir, ...target.split("/"))).href });
    }
    const found = resolve(target);
    if (!found)
      throw new Error(`${from} imports "${specifier}", and the mod has no ${target}`
        + (/\.m?js$/.test(target) ? ` (nor its .ts${target.endsWith(".mjs") ? "" : " or .tsx"})` : ""));
    return load(found);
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
