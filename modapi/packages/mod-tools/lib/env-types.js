// longshot-mod types (and build, and check, which write it first): longshot-env.d.ts from mod.json's "requires". The API's types give a field a game build can lack
// as Opt<F, T> (T | null); a feature named in RequiredFeatures, which this file augments, is one the mod never runs
// without (the game keeps it off a build that lacks it), so its fields are T.

import fs from "node:fs";
import path from "node:path";
import { readManifest, schema } from "./fake-game.js";

const FEATURES = new Set(schema.features.map((f) => f.name));

/** The text of longshot-env.d.ts for these required features. */
export function envTypes(requires) {
  const names = [...new Set(requires)].filter((f) => FEATURES.has(f)).sort();
  return "// Written by longshot-mod (build, check or types) from mod.json's \"requires\": do not edit; it is written\n"
    + `// again each build. The features the mod cannot run without (API ${schema.version}): the types drop their null.\n`
    + "export {};\n"
    + "declare module \"longshot\" {\n"
    + "  interface RequiredFeatures {\n"
    + names.map((f) => `    ${JSON.stringify(f)}: true;\n`).join("")
    + "  }\n"
    + "}\n";
}

/**
 * Writes <modDir>/longshot-env.d.ts.
 * @returns {{file: string, warnings: string[]}}
 */
export function writeEnvTypes(modDir) {
  const dir = path.resolve(modDir);
  const { manifest, warnings } = readManifest(dir);
  const requires = Array.isArray(manifest.requires) ? manifest.requires.filter((f) => typeof f === "string") : [];
  const file = path.join(dir, "longshot-env.d.ts");
  fs.writeFileSync(file, envTypes(requires));
  return { file, warnings };
}
