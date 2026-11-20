// longshot-mod add <owner/name> [<op> <version>]: another mod as a dependency (spec 13, "Other mods' types"; 5.3).
//
// From the registry (lib/registry.js: a local index until the portal exists) it takes the newest published release
// that is for the mod's API and fits the version asked for, and then:
//
//  - mod.json's "dependencies" gets "<id> >= <that version>" (or the constraint given; "?" with --optional, "(?)" with
//    --hidden), in place of an entry for the same id; the rest of the file is left as written;
//  - package.json's "longshotDependencies" gets { "<id>": "<version>" }: the version the author's tools took, beside
//    npm's own dependencies (npm ignores the field; mod.json stays what the game reads);
//  - a library's published declarations (its mod.d.ts, the release's "types") go to types/<owner>/<name>.d.ts,
//    checked against the index's hash, so `import ... from "mod:<id>"` is typed; tsconfig.json's "include" gets
//    "types" when it has an include list without it;
//  - longshot-lock.json records the version, the package's and the declarations' hashes and the registry.
//
// A system mod (system/<name>) is Longshot's own, installed with every build: only mod.json's entry is written (no
// version unless one is asked for), nothing is fetched or locked, and its declarations are @longshot/api's already.
//
// types/ and longshot-lock.json are the author's, not the mod's: pack leaves them out.

import fs from "node:fs";
import path from "node:path";
import { schema, systemModFolder } from "./fake-game.js";
import { chooseRelease, openRegistry, parseDependencyFull, PortalNotThereError, registryLocation, sha256 } from "./registry.js";

export const LOCK_FILE = "longshot-lock.json";
export const TYPES_DIR = "types";

/** The JSON text of `doc` with one top-level array field set, the rest of the text as written where it can be. */
export function setTopLevelArray(text, key, values) {
  const json = `[${values.map((v) => JSON.stringify(v)).join(", ")}]`;
  const doc = JSON.parse(text);
  const re = new RegExp(`("${key}"\\s*:\\s*)\\[[^\\]]*\\]`);
  let out;
  if (key in doc && re.test(text))
    out = text.replace(re, (_, head) => head + json);
  else {
    const end = text.lastIndexOf("}");
    const before = text.slice(0, end).replace(/\s*$/, "");
    const indent = /\n([ \t]+)"/.exec(text)?.[1] ?? "  ";
    out = `${before}${before.endsWith("{") ? "" : ","}\n${indent}"${key}": ${json}\n${text.slice(end)}`;
  }
  try {
    const back = JSON.parse(out);
    if (JSON.stringify(back[key]) === JSON.stringify(values))
      return out;
  } catch { /* (written again whole, below) */ }
  return JSON.stringify({ ...doc, [key]: values }, null, 2) + "\n";
}

/** tsconfig.json's text with "types" in its "include", when it has a plain include list; null when it needs nothing. */
export function includeTypes(text) {
  const m = /("include"\s*:\s*\[)([^\]]*)\]/.exec(text);
  if (!m || /["']types(\/[^"']*)?["']/.test(m[2]))
    return null;
  const inner = m[2].replace(/\s*$/, "");
  return text.slice(0, m.index) + m[1] + inner + (inner.trim() ? ", " : "") + "\"types\"]" + text.slice(m.index + m[0].length);
}

/**
 * longshot-mod add <spec> [folder] [--registry DIR|FILE] [--optional|--hidden]
 * @returns {Promise<number>} the exit code
 */
export async function add({ spec, modDir = ".", registry, optional = false, hidden = false, print = (l) => console.log(l) } = {}) {
  modDir = path.resolve(modDir);
  const dep = parseDependencyFull(spec ?? "");
  if (!dep || dep.prefix === "!") {
    print(`longshot-mod add: "${spec}" is not a mod: owner/name, and a version if you want one ("mooki/item-names >= 2.0")`);
    return 2;
  }
  const manifestFile = path.join(modDir, "mod.json");
  let text;
  let manifest;
  try {
    text = fs.readFileSync(manifestFile, "utf8");
    manifest = JSON.parse(text);
  } catch (err) {
    print(`${manifestFile}: ${err.code === "ENOENT" ? "not found (run longshot-mod add in the mod's folder)" : err.message}`);
    return 1;
  }
  if (dep.id === manifest.id) {
    print(`longshot-mod add: ${dep.id} is this mod`);
    return 1;
  }
  // (a system mod, system/<name>: Longshot's own, installed with every build, never fetched. Its declarations are in
  //  @longshot/api already, so nothing is downloaded, locked or written beside the mod but mod.json's entry)
  if (dep.id.startsWith("system/")) {
    const folder = systemModFolder(dep.id.slice(7));
    let sys = null;
    try {
      sys = folder ? JSON.parse(fs.readFileSync(path.join(folder, "mod.json"), "utf8")) : null;
    } catch { /* (said below) */ }
    if (!sys)
      print(`(no ${dep.id} in this checkout: added as named; the game resolves it against the system mods its build ships)`);
    const prefix = dep.prefix || (hidden ? "(?)" : optional ? "?" : "");
    const entry = `${prefix ? prefix + " " : ""}${dep.id}${dep.op ? ` ${dep.op} ${dep.version.join(".")}` : ""}`;
    const list = (Array.isArray(manifest.dependencies) ? manifest.dependencies : [])
      .filter((d) => parseDependencyFull(d)?.id !== dep.id);
    list.push(entry);
    fs.writeFileSync(manifestFile, setTopLevelArray(text, "dependencies", list));
    print(`mod.json: "dependencies": "${entry}" (a system mod: it comes with Longshot, nothing to download; its types `
      + `are @longshot/api's "mod:${dep.id}"${sys && !(sys.exports ?? []).length ? ", and it exports nothing" : ""})`);
    return 0;
  }
  const where = registryLocation(modDir, registry);
  if (!where) {
    print(new PortalNotThereError(`longshot-mod add ${dep.id}`).message);
    return 1;
  }
  let reg;
  try {
    reg = await openRegistry(where);
  } catch (err) {
    print(`longshot-mod add: ${err.message}`);
    return 1;
  }
  const api = manifest.api ?? schema.version;
  const chosen = chooseRelease(reg.index, dep.id, { op: dep.op, want: dep.version, api });
  if (!chosen.release) {
    print(`longshot-mod add: ${chosen.why} (${reg.where})`);
    return 1;
  }
  const release = chosen.release;
  // the declarations first: nothing is written when they do not match the index
  let types = null;
  if (release.types) {
    let buf;
    try {
      buf = await reg.read(release.types);
    } catch (err) {
      print(`longshot-mod add: ${dep.id} ${release.version}'s declarations: ${err.message}`);
      return 1;
    }
    if (release.typesSha256 && sha256(buf) !== release.typesSha256) {
      print(`longshot-mod add: ${dep.id} ${release.version}'s declarations do not match the index's hash: not taken`);
      return 1;
    }
    if (!buf.toString("utf8").includes(`declare module "mod:${dep.id}"`)) {
      print(`longshot-mod add: ${dep.id} ${release.version}'s declarations do not declare "mod:${dep.id}": not taken`);
      return 1;
    }
    types = { buf, rel: `${TYPES_DIR}/${dep.id}.d.ts` };
  }

  const prefix = dep.prefix || (hidden ? "(?)" : optional ? "?" : "");
  const entry = `${prefix ? prefix + " " : ""}${dep.id} ${dep.op ? `${dep.op} ${dep.version.join(".")}` : `>= ${release.version}`}`;
  const list = (Array.isArray(manifest.dependencies) ? manifest.dependencies : [])
    .filter((d) => parseDependencyFull(d)?.id !== dep.id);
  const had = (Array.isArray(manifest.dependencies) ? manifest.dependencies : []).find((d) => parseDependencyFull(d)?.id === dep.id);
  list.push(entry);
  fs.writeFileSync(manifestFile, setTopLevelArray(text, "dependencies", list));
  print(`mod.json: "dependencies": ${had ? `"${had}" is now ` : ""}"${entry}"`);

  const pkgFile = path.join(modDir, "package.json");
  if (fs.existsSync(pkgFile)) {
    const pkg = JSON.parse(fs.readFileSync(pkgFile, "utf8"));
    pkg.longshotDependencies = { ...(pkg.longshotDependencies ?? {}), [dep.id]: release.version };
    fs.writeFileSync(pkgFile, JSON.stringify(pkg, null, 2) + "\n");
    print(`package.json: "longshotDependencies": "${dep.id}": "${release.version}"`);
  }

  if (types) {
    const file = path.join(modDir, ...types.rel.split("/"));
    fs.mkdirSync(path.dirname(file), { recursive: true });
    fs.writeFileSync(file, types.buf);
    print(`${types.rel}: the declarations of ${dep.id} ${release.version} ("mod:${dep.id}")`);
    const tsconfig = path.join(modDir, "tsconfig.json");
    if (fs.existsSync(tsconfig)) {
      const t = fs.readFileSync(tsconfig, "utf8");
      const next = includeTypes(t);
      if (next) {
        fs.writeFileSync(tsconfig, next);
        print(`tsconfig.json: "include" has "types" now`);
      } else if (!/"include"/.test(t))
        print(`tsconfig.json: no "include" list: make sure it takes ${types.rel}`);
    }
  } else if (!(release.manifest?.exports ?? []).length)
    print(`(${dep.id} exports nothing: it is a dependency for its load order or its content, not a library to import)`);

  const lockFile = path.join(modDir, LOCK_FILE);
  let lock = { format: 1, mods: {} };
  try {
    const v = JSON.parse(fs.readFileSync(lockFile, "utf8"));
    if (v && v.format === 1 && v.mods && typeof v.mods === "object")
      lock = v;
  } catch { /* (a new one) */ }
  lock.mods[dep.id] = {
    version: release.version, sha256: release.sha256, ...(release.size !== undefined ? { size: release.size } : {}),
    ...(types ? { types: types.rel, typesSha256: sha256(types.buf) } : {}), registry: reg.where,
  };
  lock.mods = Object.fromEntries(Object.entries(lock.mods).sort(([a], [b]) => (a < b ? -1 : 1)));
  fs.writeFileSync(lockFile, JSON.stringify(lock, null, 2) + "\n");
  print(`${LOCK_FILE}: ${dep.id} ${release.version}`);
  return 0;
}
