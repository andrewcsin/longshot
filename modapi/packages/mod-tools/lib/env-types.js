// longshot-mod types (and build, and check, which write it first): longshot-env.d.ts from mod.json's "requires" and
// "settings". The API's types give a field a game build can lack as Opt<F, T> (T | null); a feature named in
// RequiredFeatures, which this file augments, is one the mod never runs without (the game keeps it off a build that lacks
// it), so its fields are T. ModSettings, augmented too, names each declared setting with its value's type, so
// longshot/settings' get and set and longshot/ui's useSetting take only its ids, and give and take its values' types.

import fs from "node:fs";
import path from "node:path";
import { readManifest, schema } from "./fake-game.js";
import { readSettings, tsType } from "./settings.js";

const FEATURES = new Set(schema.features.map((f) => f.name));

/** The text of longshot-env.d.ts for these required features and declared settings (lib/settings.js readSettings's). */
export function envTypes(requires, settings = []) {
  const names = [...new Set(requires)].filter((f) => FEATURES.has(f)).sort();
  const rows = settings.map((s) => `    ${JSON.stringify(s.id)}: ${tsType(s)};\n`).join("");
  return "// Written by longshot-mod (build, check or types) from mod.json's \"requires\" and \"settings\": do not edit; it\n"
    + `// is written again each build. The features the mod cannot run without (API ${schema.version}): the types drop\n`
    + "// their null. Its settings: each id with its value's type.\n"
    + "export {};\n"
    + "declare module \"longshot\" {\n"
    + "  interface RequiredFeatures {\n"
    + names.map((f) => `    ${JSON.stringify(f)}: true;\n`).join("")
    + "  }\n"
    + (rows ? "  interface ModSettings {\n" + rows + "  }\n" : "")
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
  const { settings } = readSettings(manifest.settings);   // (refused ones: readManifest said why)
  fs.writeFileSync(file, envTypes(requires, settings));
  return { file, warnings };
}
