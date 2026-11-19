// longshot-mod check: the mod's manifest as the fake game reads it, its entry, and its types: `tsc --noEmit` with the
// mod's own typescript and tsconfig.json (spec 13: type checking is plain tsc). A TypeScript mod without typescript
// cannot be type-checked, which is a failure; a plain JavaScript mod without it is checked without types. Before tsc,
// it writes longshot-env.d.ts from mod.json's "requires" (lib/env-types.js), as `longshot-mod types` does.

import fs from "node:fs";
import path from "node:path";
import { spawnSync } from "node:child_process";
import { createRequire } from "node:module";
import { readManifest } from "./fake-game.js";
import { writeEnvTypes } from "./env-types.js";
import { isTypeScriptMod, sourceOfBuilt } from "./compile.js";
import { modDeclarations } from "./declarations.js";

function findTsc(modDir) {
  try {
    const require = createRequire(path.join(modDir, "package.json"));
    const pkg = require.resolve("typescript/package.json");
    const tsc = path.join(path.dirname(pkg), "bin", "tsc");
    return fs.existsSync(tsc) ? tsc : null;
  } catch {
    return null;
  }
}

/** @returns {number} the exit code */
export function check({ modDir = ".", print = (l) => console.log(l) } = {}) {
  modDir = path.resolve(modDir);
  const { manifest, warnings } = readManifest(modDir);
  for (const w of warnings)
    print(`warning: ${w}`);
  let failed = false;
  const typescript = isTypeScriptMod(modDir);
  const entry = path.join(modDir, manifest.entry);
  if (typescript ? !sourceOfBuilt(modDir, entry) : !fs.existsSync(entry)) {
    print(`not ok - mod.json's "entry" is "${manifest.entry}", ` + (typescript
      ? "which no source in src/ builds: a TypeScript mod's entry is the built file, \"dist/main.js\" for src/main.ts"
      : "and there is no such file"));
    failed = true;
  } else {
    print(`ok - ${manifest.id}: mod.json, and its entry ${manifest.entry}${typescript ? " (built from src/)" : ""}`);
  }
  const tsc = findTsc(modDir);
  if (!tsc) {
    if (typescript) {
      print("not ok - types not checked: the mod has no \"typescript\" package. In the mod's folder: npm install "
        + "(or npm install --save-dev typescript)");
      return 1;
    }
    print("ok - (no typescript in the mod: a plain JavaScript mod, types not checked)");
    return failed ? 1 : 0;
  }
  if (!fs.existsSync(path.join(modDir, "tsconfig.json"))) {
    print("not ok - no tsconfig.json: tsc does not know what to check (docs/modding/scripting.md has one to copy)");
    return 1;
  }
  // a library's "exports": functions its entry exports (with the type checker, as the build's declarations are made)
  const decl = modDeclarations(modDir, manifest);
  for (const p of decl.problems)
    print(`not ok - ${p}`);
  if (decl.problems.length)
    failed = true;
  else if (decl.text)
    print(`ok - mod.json's "exports": ${manifest.exports.join(", ")}, each a function the entry exports`);
  writeEnvTypes(modDir);   // (longshot-env.d.ts from "requires", which the types are checked with)
  const r = spawnSync(process.execPath, [tsc, "--noEmit", "-p", modDir], { stdio: "inherit" });
  if (r.status !== 0) {
    print("not ok - tsc --noEmit found errors (above)");
    return 1;
  }
  print("ok - tsc --noEmit: no type errors");
  return failed ? 1 : 0;
}
