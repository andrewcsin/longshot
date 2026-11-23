// longshot-mod check: the mod's manifest as the fake game reads it, its entry (and content module), a link check of its
// modules compiled as the game compiles them (lib/link.js: every import names a file of the mod or an API module this
// version has, and every name imported is exported), and its types: `tsc --noEmit` with the mod's tsc (TypeScript 7,
// lib/compile.js: its node_modules, else LONGSHOT_TSC, else the PATH) and tsconfig.json (spec 13: type checking is plain
// tsc). Nothing needs it to run (the game compiles TypeScript without checking types), and every mod should pass it.
// tsc is optional: without one, the types are not checked (a warning that says how to get one) and the rest is. Before tsc it writes longshot-env.d.ts from mod.json's "requires" (lib/env-types.js), as
// `longshot-mod types` does.

import fs from "node:fs";
import path from "node:path";
import { readManifest } from "./manifest.js";
import { writeEnvTypes } from "./env-types.js";
import { findTsc, isTypeScript, isTypeScriptMod, loadCompiler, runTsc, toolLine, tsconfigOf, tsconfigWarnings }
  from "./compile.js";
import { linkCheck } from "./link.js";
import { modDeclarations, sameDeclarations } from "./declarations.js";

/** @returns {Promise<number>} the exit code */
export async function check({ modDir = ".", print = (l) => console.log(l) } = {}) {
  modDir = path.resolve(modDir);
  const { manifest, warnings } = readManifest(modDir);
  for (const w of warnings)
    print(`warning: ${w}`);
  let failed = false;
  const typescript = isTypeScriptMod(modDir);
  const modules = [["entry", manifest.entry], ["content", manifest.content]].filter(([, rel]) => typeof rel === "string");
  for (const [key, rel] of modules) {
    if (!fs.existsSync(path.join(modDir, rel))) {
      print(`not ok - mod.json's "${key}" is "${rel}", and there is no such file`
        + (typescript ? " (a TypeScript mod's entry is its source: \"src/main.ts\")" : ""));
      failed = true;
    } else {
      print(`ok - ${manifest.id}: mod.json, and its ${key} ${rel}`);
    }
  }
  // (the mod's own images and glTF files, as the game and longshot-mod anim take them: docs/modding/assets.md)
  {
    const { pngProblem, gltfProblem } = await import("./assets.js");
    const walk = (dir, rel, depth) => {
      for (const e of depth < 8 ? fs.readdirSync(dir, { withFileTypes: true }) : []) {
        if (e.name.startsWith(".") || (!depth && ["node_modules", "test"].includes(e.name)))
          continue;
        const r = rel ? `${rel}/${e.name}` : e.name, full = path.join(dir, e.name);
        if (e.isDirectory()) {
          walk(full, r, depth + 1);
        } else if (/\.png$/i.test(e.name)) {
          const why = pngProblem(fs.readFileSync(full));
          print(why ? `not ok - ${r}: ${why}` : `ok - ${r}: an image the game takes`);
          failed ||= !!why;
        } else if (/\.(gltf|glb)$/i.test(e.name)) {
          const why = gltfProblem(full);
          print(why ? `not ok - ${r}: ${why}` : `ok - ${r}: its animations as longshot-mod anim takes them`);
          failed ||= !!why;
        }
      }
    };
    walk(modDir, "", 0);
  }
  if (!failed && (typescript || modules.some(([, rel]) => isTypeScript(rel)))) {
    // (the modules compiled with oxc-transform and linked as the game links them)
    let compiler = null;
    try {
      compiler = await loadCompiler(modDir);
      print(toolLine(compiler));
      for (const w of compiler.warnings)
        print(`warning: ${w}`);
    } catch (err) {
      if (err?.name !== "NoCompilerError")
        throw err;
      print(`not ok - ${err.message}`);
      failed = true;
    }
    for (const [key, rel] of compiler ? modules : []) {
      try {
        if (await linkCheck(modDir, compiler, rel))
          print(`ok - the ${key} module and what it imports compile and link as the game's (${compiler.name})`);
      } catch (err) {
        print(`not ok - ${err.message}`);
        failed = true;
      }
    }
  }
  const tsc = findTsc(modDir);
  if (!tsc) {
    // (tsc is optional: the game compiles without checking types, and a player's game has no tsc)
    if (typescript)
      print("warning: types not checked: no tsc for the mod (TypeScript 7). To check them: npm install --save-dev "
        + "typescript@7 in the mod's folder (or npm install, with a package.json that has it), or set LONGSHOT_TSC to a "
        + "tsc, or put one on the PATH. Everything else above was checked");
    else
      print("ok - (no tsc for the mod: a plain JavaScript mod, types not checked)");
    return failed ? 1 : 0;
  }
  print(toolLine(tsc));
  if (!fs.existsSync(path.join(modDir, "tsconfig.json"))) {
    print("not ok - no tsconfig.json: tsc does not know what to check (docs/modding/scripting.md has one to copy)");
    return 1;
  }
  for (const w of tsconfigWarnings(tsconfigOf(modDir, tsc)))
    print(`warning: ${w}`);
  // a library's "exports": functions its entry exports (with the type checker, as its declarations are made)
  const decl = modDeclarations(modDir, manifest);
  for (const p of decl.problems)
    print(`not ok - ${p}`);
  if (decl.problems.length)
    failed = true;
  else if (decl.text) {
    print(`ok - mod.json's "exports": ${manifest.exports.join(", ")}, each a function the entry exports`);
    // (its published declarations: mod.d.ts beside mod.json, as longshot-mod types writes them now)
    const file = path.join(modDir, "mod.d.ts");
    const have = fs.existsSync(file) ? fs.readFileSync(file, "utf8") : null;
    if (have === null || sameDeclarations(have, decl.text) === false) {
      print(`not ok - ${have === null ? "no mod.d.ts" : "mod.d.ts is not what longshot-mod types writes now"}: a library's `
        + "declarations are packed and published with it (run longshot-mod types)");
      failed = true;
    } else
      print("ok - mod.d.ts is the library's declarations as they are now");
  }
  writeEnvTypes(modDir);   // (longshot-env.d.ts from "requires", which the types are checked with)
  const r = runTsc(tsc, ["--noEmit", "-p", modDir], { cwd: modDir, stdio: "inherit" });
  if (r.status !== 0) {
    print("not ok - tsc --noEmit found errors (above)");
    return 1;
  }
  print(`ok - tsc --noEmit (${tsc.name}): no type errors`);
  return failed ? 1 : 0;
}
