// The link check of `longshot-mod check` (spec 7.2, 13): a mod's modules compiled as the game compiles them (oxc,
// lib/compile.js) and linked, not run, as the game links them, so an import that names no file of the mod, an API
// module this version does not have, or a name a module does not export (a type imported without `import type`) fails
// here, not in the game. The API's modules are linked by their export lists (lib/schema.json).
//
// The linking is the host's (lib/host.js linkModules): node:vm's SourceTextModule in Node, the game's own QuickJS-ng under
// the game exe (host/modtool/natives.c link). Here is what a mod's import resolves to, the same for both: each module a
// record, {id, code} (a module's JavaScript) or {id, names} (one that exports these names and runs nothing).

import fs from "node:fs";
import path from "node:path";
import { fileURLToPath } from "node:url";
import host from "./host.js";
import { schema } from "./manifest.js";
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
      const factory = host.runScript(fs.readFileSync(file, "utf8"), file);   // (in a realm of its own)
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
 * false when the check could not be made (another mod's exports, or no linking here), true when it linked.
 */
export async function linkCheck(modDir, compiler, entryRel, files = null) {
  if (!host.linkModules)
    return false;   // (Node without --experimental-vm-modules, which bin/longshot-mod.js passes)
  modDir = path.resolve(modDir);
  let crossMod = false, anon = 0;
  const read = (rel) => (files ? files.get(rel) : fs.readFileSync(path.join(modDir, ...rel.split("/")), "utf8"));
  // (a module of the mod: its id is its path in the mod's folder)
  const source = (rel) => {
    const text = read(rel);
    return { id: rel, code: isTypeScript(rel) ? compileSource(compiler, text, rel).code : text };
  };
  const resolveFile = (target) => {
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
  const resolve = (specifier, from, attributes) => {
    let json;
    try {
      json = importKind(specifier, attributes);
    } catch (err) {
      throw new Error(`${from}: ${err.message}`);
    }
    if (specifier === "longshot" || specifier.startsWith("longshot/")) {
      const names = apiExports(specifier);
      if (!names && schema.modules.some((x) => x.name === specifier && x.js)) {
        crossMod = true;   // (a module the host ships as JavaScript whose names could not be read here: not checked)
        return { id: `\0unknown:${++anon}`, names: [] };
      }
      if (!names)
        throw new Error(`${from} imports "${specifier}": API ${schema.version} has no such module, or keeps it `
          + "for a later version");
      return { id: `longshot:${specifier}`, names: [...names, "default"] };
    }
    const helper = helperSource(specifier);   // (a runtime helper the game provides: `using`'s)
    if (helper !== null)
      return { id: specifier, code: helper };
    if (specifier.startsWith("mod:")) {
      crossMod = true;
      return { id: `\0unknown:${++anon}`, names: [] };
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
      return { id: `json:${target}`, names: ["default"] };
    }
    const found = resolveFile(target);
    if (!found)
      throw new Error(`${from} imports "${specifier}", and the mod has no ${target}`
        + (/\.m?js$/.test(target) ? ` (nor its .ts${target.endsWith(".mjs") ? "" : " or .tsx"})` : ""));
    return source(found);
  };
  try {
    await host.linkModules(source(entryRel), resolve);
  } catch (err) {
    if (crossMod)
      return false;   // (another mod's exports are not known here: the check is the game's)
    throw err;
  }
  return true;
}
