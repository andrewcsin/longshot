// A mod's mod.json as the tools read it (spec 5.2): the API's schema (lib/schema.json), the checks of the manifest, and
// which permissions and folders are a system mod's. The fake game (lib/fake-game.js) and the commands that need no fake
// game (lint, pack, check, types, dev, add, publish) both read the manifest here, so the commands run where the fake game
// cannot: under the game exe's `longshot mod` (QuickJS-ng, host/modtool/), which has no node:vm. Plain fs and path.

import fs from "node:fs";
import path from "node:path";
import { fileURLToPath } from "node:url";
import { isModuleFile } from "./compile.js";
import { readSettings } from "./settings.js";
import { readSaveFlags } from "./storage.js";
import { isOriginPermission, manifestProblems } from "./together.js";
import { ipcProblem } from "./fake-ipc.js";

const HERE = path.dirname(fileURLToPath(import.meta.url));

/** lib/schema.json: the API this fake game implements. */
export const schema = JSON.parse(fs.readFileSync(path.join(HERE, "schema.json"), "utf8"));

/** A mod's id: "owner/name" in lower case. */
export const ID = /^[a-z0-9][a-z0-9._-]*\/[a-z0-9][a-z0-9._-]*$/;

const FEATURES = new Set(schema.features.map((f) => f.name));
const PERMISSIONS = new Set(schema.permissions.map((p) => p.name));
/** The permissions only a system mod may hold (docs/modding/system-mods.md): mods.inspect, mods.control. */
export const SYSTEM_PERMISSIONS = new Set(schema.permissions.filter((p) => p.system).map((p) => p.name));

/** Whether p is a permission of this API (a net:<origin> one by its pattern). */
export function isPermission(p) {
  return (PERMISSIONS.has(p) && p !== "net:<origin>") || isOriginPermission(p);
}

/**
 * Whether a mod's folder is one of Longshot's system mods here: assets/modding/system/<name>/ of a checkout, its id
 * "system/<name>". The game trusts one by the build's hash of its installed files (host/modapi/system.c); the fake game,
 * which has no build, by where its folder is, so a test of a mod the player installs never gets a system mod's trust.
 */
export function isSystemFolder(modDir, id) {
  const dir = path.resolve(modDir);
  return typeof id === "string" && id === "system/" + path.basename(dir) && path.basename(path.dirname(dir)) === "system"
    && path.basename(path.dirname(path.dirname(dir))) === "modding";
}
/**
 * The folder of a system mod of the checkout these tools are in (assets/modding/system/<name>), or null: what a mod's
 * dependency on "system/<name>" runs in the fake game, as the game runs the one its build ships.
 */
export function systemModFolder(name) {
  const dir = path.resolve(HERE, "..", "..", "..", "system", name);
  return /^[a-z0-9][a-z0-9._-]*$/.test(name) && fs.existsSync(path.join(dir, "mod.json")) ? dir : null;
}

/** Whether a mod written for API `api` runs here: the same major, and while it is 0 the same minor too. */
export function apiFits(api) {
  const [major, minor] = api.split(".").map(Number);
  const [ourMajor, ourMinor] = schema.version.split(".").map(Number);
  return major === ourMajor && (major === 0 ? minor === ourMinor : minor <= ourMinor);
}

/**
 * Reads and checks a mod's mod.json (spec 5.2) as far as scripts need it.
 * @returns {{manifest: object, warnings: string[]}}
 */
export function readManifest(modDir) {
  const file = path.join(modDir, "mod.json");
  let manifest;
  try {
    manifest = JSON.parse(fs.readFileSync(file, "utf8"));
  } catch (err) {
    throw new Error(`${file}: ${err.code === "ENOENT" ? "not found (run longshot-mod in the mod's folder)" : err.message}`);
  }
  const problems = [];
  const warnings = [];
  if (typeof manifest.id !== "string" || !ID.test(manifest.id))
    problems.push(`"id" must be "owner/name" in lower case, such as "mooki/heart-tracker"`);
  else if (manifest.id.startsWith("system/") && !isSystemFolder(modDir, manifest.id))
    problems.push(`"id": system/ is Longshot's own built-in mods (assets/modding/system/<name> of Longshot's repository)`);
  const system = isSystemFolder(modDir, manifest.id);
  if (manifest.runtime !== "js")
    problems.push(`"runtime" must be "js" for a mod with a script`);
  if (manifest.content !== undefined && (typeof manifest.content !== "string" || !isModuleFile(manifest.content)))
    problems.push(`"content" must name the mod's content module, such as "src/content.ts" (spec 6.2)`);
  else if (manifest.content !== undefined && !(manifest.permissions ?? []).includes("content.add")
           && !(manifest.permissions ?? []).includes("content.patch"))   // (content.patch: a module of typed patches alone)
    problems.push(`a content module needs "content.add" (or "content.patch", for typed patches alone) in "permissions"`);
  if ((manifest.entry !== undefined || manifest.content === undefined)
      && (typeof manifest.entry !== "string" || !isModuleFile(manifest.entry)))
    problems.push(`"entry" must name the mod's module, its source such as "src/main.ts" (or a .tsx, .js or .mjs file)`);
  // (checked before a line of the mod is read, as the game's resolver does: a mismatch is said as one, never as an
  //  import that fails to link)
  if (typeof manifest.api !== "string" || !/^\d+\.\d+$/.test(manifest.api))
    problems.push(`"api" must be the API version the mod was written for, such as "${schema.version}"`);
  else if (!apiFits(manifest.api))
    problems.push(`"api": "${manifest.api}" is not this fake game's API ${schema.version}: while the API is 0.x a `
      + "minor version may break, so the game keeps such a mod off (reason \"api\"; spec 14.1)");
  const perms = manifest.permissions ?? [];
  if (!Array.isArray(perms) || perms.some((p) => typeof p !== "string"))
    problems.push(`"permissions" must be a list of strings`);
  else
    for (const p of perms)
      if (!isPermission(p))
        warnings.push(`permission "${p}" is not in API ${schema.version}; the fake game grants nothing for it`);
  // (as the game's loader refuses such a mod before it starts, whatever else its manifest says)
  for (const p of [...(Array.isArray(perms) ? perms : []), ...(Array.isArray(manifest.optionalPermissions)
    ? manifest.optionalPermissions : [])])
    if (SYSTEM_PERMISSIONS.has(p) && !system)
      problems.push(`"permissions": ${p} is a permission only Longshot's built-in mods may hold; the game does not start a `
        + "mod that asks for it");
  for (const f of manifest.requires ?? [])
    if (!FEATURES.has(f))
      warnings.push(`"requires" names "${f}", which API ${schema.version} does not have: the game would keep the mod off`);
  // (the declared settings, by the rules of the game's manifest reader and the launcher's: lib/settings.js)
  const settings = readSettings(manifest.settings);
  if (settings.problem)
    problems.push(settings.problem);
  const saveFlags = readSaveFlags(manifest.saveFlags, Array.isArray(perms) ? perms.concat(manifest.optionalPermissions ?? [])
    : manifest.optionalPermissions ?? []);
  if (saveFlags.problem)
    problems.push(saveFlags.problem);
  problems.push(...manifestProblems(manifest));
  // (longshot/ipc's endpoints and a setting's legacyOption: Longshot's own built-in mods only, as host/mod_manifest.c)
  if (manifest.ipc !== undefined) {
    if (!system)
      problems.push(`"ipc": local IPC is for Longshot's own built-in mods, for now`);
    else if (!Array.isArray(manifest.ipc) || !manifest.ipc.length || manifest.ipc.length > 32)
      problems.push(`"ipc": 1 to 32 endpoint patterns`);
    else
      for (const pat of manifest.ipc) {
        const why = ipcProblem(pat, true);
        if (why)
          problems.push(`"ipc": ${JSON.stringify(pat)}: ${why}`);
      }
    if (!(Array.isArray(perms) && perms.includes("ipc")))
      problems.push(`"ipc" needs the permission "ipc"`);
  } else if ([...(Array.isArray(perms) ? perms : []), ...(manifest.optionalPermissions ?? [])].includes("ipc")) {
    problems.push(`"permissions": the permission "ipc" needs the endpoints in "ipc"`);
  }
  if (!system && Array.isArray(manifest.settings) && manifest.settings.some((x) => x && x.legacyOption !== undefined))
    problems.push(`"settings": "legacyOption" is for Longshot's own built-in mods`);
  if (problems.length)
    throw new Error(`${file}:\n  ${problems.join("\n  ")}`);
  return { manifest, warnings };
}
