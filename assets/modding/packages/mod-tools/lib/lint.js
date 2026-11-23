// longshot-mod lint: what the game, the launcher and the portal would say of a mod, before it goes anywhere (spec 13,
// 15.4; docs/modding/tools.md). It runs nothing of the mod:
//
//  - the manifest, by the rules the game's reader holds (lib/fake-game.js readManifest, host/mod_manifest.c), every
//    problem at once and each with what to change; and the portal's own (a licence, a version, an id that is not
//    reserved). The multiplayer rule first among them: a mod with state.write or items.grant that leaves "multiplayer"
//    at its default ("local") is refused by the game's loader, and the mod stays off (damage-tuner had it so);
//  - the permissions the source uses (its imports of longshot/* and the members it calls: lib/scan.js) against the ones
//    mod.json declares: one used and not declared is an error (the call throws PermissionError in the game), one
//    declared and never seen used is a warning (the player is asked for it for nothing);
//  - mod:<id> imports against "dependencies", and net origins written in the source against "net";
//  - the mod's own data: a JSON import (its `with { type: "json" }`, the file there, JSON, in the package) and each
//    longshot/files call with a literal path (the path's rules, the file or folder there, in the package, UTF-8 or JSON
//    for text and json), as the game would refuse them (lib/fake-files.js);
//  - files of the game's own formats outside romfs/, which a package must not carry (spec 12.5, 15.4), and in romfs/,
//    which the portal holds for a person's approval;
//  - longshot mod data's output (the player's own game's names and texts: lib/game-data-mark.js) anywhere in the folder;
//  - budget hints (spec 7.5): a script past the 2 MB a package's bundled script may be, every-frame callbacks, an
//    actors.list() with no filter, a loop that cannot end.
//
// "not ok" lines fail it (exit 1); "warning" and "hint" lines do not.

import fs from "node:fs";
import path from "node:path";
import { readGltf, sampleGltf, writeAnimFile } from "./assets.js";
import { readManifest, schema } from "./manifest.js";
import { isTypeScriptMod, listFiles } from "./compile.js";
import { packFiles } from "./pack.js";
import { gameDataFiles, gameDataProblem } from "./game-data-mark.js";
import { originDecl, originOf, parseDependency } from "./together.js";
import { scanFile, sourceFiles } from "./scan.js";
import { FILE_MAX, look, parseJson, pathProblem, textOf } from "./fake-files.js";

export const SCRIPT_BYTES = 2 * 1024 * 1024;   // a package's bundled script, at most (spec 13, decided 2026-11-16)
const ID = /^[a-z0-9]([a-z0-9]|[._-](?=[a-z0-9])){0,63}\/[a-z0-9]([a-z0-9]|[._-](?=[a-z0-9])){0,63}$/;
const VERSION = /^(0|[1-9]\d{0,4})\.(0|[1-9]\d{0,4})\.(0|[1-9]\d{0,4})$/;
// Permissions the source cannot be seen to use: asked for at run time, or held for the engine (lint does not warn)
const UNSEEN = new Set(["romfs.read", "save.flags", "content.read", "content.patch", "romfs.provide", "gfx.world",
  "gfx.textures", "gfx.shader", "audio", "session", "memory.read", "memory.write", "hooks.unsafe", "exefs", "net.lan",
  "native", "discord.status"]);   // (native: the mod's native/ code holds it, whatever its script calls; docs/modding/native.md.
// discord.status: system/discord's exports check it, a call into another mod)
// (as host/mod_manifest.c refuses them with "multiplayer": "local": what everyone in a room shares)
const SHARED_WRITES = ["state.write", "items.grant", "content.add", "actors.spawn", "actors.remove"];

// The game's own formats, by their first bytes and by name: a package of a mod outside romfs/ never holds one
const MAGICS = [
  ["SARC", "a SARC archive"], ["Yaz0", "a Yaz0-compressed file"], ["BNTX", "a BNTX texture"], ["FRES", "a BFRES model"],
  ["BY\u0000", "a BYML file"], ["YB\u0000", "a BYML file"], ["MsgStdBn", "an MSBT text file"], ["AAMP", "an AAMP file"],
  ["NSO0", "an NSO executable"], ["NRO0", "an NRO executable"], ["(µ/ý", "a Zstandard frame"],
  ["Gfx2", "a GTX texture"], ["FFNT", "a BFFNT font"], ["FLYT", "a BFLYT layout"], ["FLAN", "a BFLAN animation"],
  ["BWAV", "a BWAV sound"], ["BARS", "a BARS sound archive"], ["EFTB", "an effect archive"], ["PTCL", "an effect archive"],
];
const GAME_EXT = /\.(zs|sarc|szs|pack|bfres|bntx|byml|bgyml|msbt|aamp|bars|bwav|bfstm|bflyt|bflan|bffnt|bfsha|nso|nro|npdm|bin|rsizetable)$/i;

/** Whether an .anim.bfres is the author's own: longshot-mod anim's output of the glTF beside it (the same name, .gltf or
 *  .glb), made again here byte for byte (its default 30 frames a second, looping or not, named by its file). Then it holds
 *  only the author's curves, nothing of the game's. The glTF it was made of, or null */
export function authoredAnim(name, file) {
  if (!/\.anim\.bfres$/i.test(name))
    return null;
  const stem = file.replace(/\.anim\.bfres$/i, "");
  for (const ext of [".gltf", ".glb"]) {
    const src = stem + ext;
    if (!fs.existsSync(src))
      continue;
    try {
      const have = fs.readFileSync(file);
      const anims = sampleGltf(readGltf(src), { fps: 30, file: src });
      const base = path.basename(stem);
      for (const loop of [false, true])
        if (writeAnimFile(anims, { name: base, loop }).equals(have))
          return path.basename(src);
    } catch {
      return null;
    }
  }
  return null;
}

/** Why a read of the mod's file rel (kind "text", "bytes", "json", or "folder" for list) fails in the game or in its
 *  package, or null. packed: the names longshot-mod pack puts in the package */
function dataProblem(modDir, rel, kind, packed) {
  if (rel === ".." || rel.startsWith("../"))
    return "outside the mod's folder";
  const problem = pathProblem(rel, kind === "folder");
  if (problem)
    return problem;
  if (kind === "folder")
    return !rel || look(modDir, rel).kind === "folder" ? null : `${rel}: no such folder in the mod's folder`;
  const l = look(modDir, rel);
  if (l.kind !== "file")
    return l.kind === "folder" ? `${rel} is a folder, not a file` : l.why;
  if (l.size > FILE_MAX)
    return `${rel} is ${l.size} bytes, more than the ${FILE_MAX} a read of a mod's file takes`;
  if (!packed.has(rel))
    return `${rel}: longshot-mod pack leaves it out (tests, node_modules, the npm and TypeScript files), so the read `
      + "fails in the package: move it to a folder of its own, data/";
  if (kind === "bytes")
    return null;
  const text = textOf(fs.readFileSync(path.join(modDir, ...rel.split("/"))));
  if (text === null)
    return `${rel} is not UTF-8 text`;
  return kind === "json" ? parseJson(text).why ? `${rel}: ${parseJson(text).why}` : null : null;
}
function gameFormat(name, file) {
  let head;
  try {
    const fd = fs.openSync(file, "r");
    head = Buffer.alloc(8);
    fs.readSync(fd, head, 0, 8, 0);
    fs.closeSync(fd);
  } catch {
    return null;
  }
  const text = head.toString("latin1");
  for (const [magic, what] of MAGICS)
    if (text.startsWith(magic))
      return what;
  return GAME_EXT.test(name) ? `a file of the game's kind (${path.extname(name)})` : null;
}

/** lint's findings for a mod's folder: {errors, warnings, hints, oks} (each a list of lines), and the manifest if read. */
export function lintMod(modDir) {
  modDir = path.resolve(modDir);
  const errors = [];
  const warnings = [];
  const hints = [];
  const oks = [];
  let manifest;
  try {
    manifest = JSON.parse(fs.readFileSync(path.join(modDir, "mod.json"), "utf8"));
  } catch (err) {
    errors.push(`mod.json: ${err.code === "ENOENT" ? "not found (run longshot-mod lint in the mod's folder)" : err.message}`);
    return { errors, warnings, hints, oks, manifest: null };
  }
  if (!manifest || typeof manifest !== "object" || Array.isArray(manifest)) {
    errors.push("mod.json: not an object");
    return { errors, warnings, hints, oks, manifest: null };
  }

  // ---- the manifest, as the game reads it ----
  let readable = true;
  try {
    const r = readManifest(modDir);
    warnings.push(...r.warnings.map((w) => `mod.json: ${w}`));
  } catch (err) {
    readable = false;
    for (const line of String(err.message).split("\n").slice(1).map((l) => l.trim()).filter(Boolean)) {
      if (/^"multiplayer": a mod with /.test(line)) {
        const which = SHARED_WRITES.find((p) => line.includes(p));
        errors.push(`mod.json: "permissions" has ${which} and "multiplayer" is ${manifest.multiplayer === undefined
          ? "left at its default, \"local\"" : "\"local\""}: the game's loader refuses such a mod (it stays off, and the `
          + `Mods tab says its manifest is broken). A mod that changes the game everyone in a room shares cannot be one `
          + `player's own: say "multiplayer": "all" (every player needs it) or "host" (the host's runs it)`);
      } else
        errors.push(`mod.json: ${line}`);
    }
  }
  if (typeof manifest.id === "string" && ID.test(manifest.id) && manifest.id.startsWith("longshot/"))
    errors.push(`mod.json: "id": longshot/... is reserved for Longshot's own content`);
  else if (typeof manifest.id === "string" && !ID.test(manifest.id))
    errors.push(`mod.json: "id": "${manifest.id}" is not owner/name (lower case, each half 1 to 64 of a-z 0-9 . _ -)`);
  if (typeof manifest.version !== "string" || !VERSION.test(manifest.version))
    errors.push(`mod.json: "version" must be three whole numbers, such as "1.0.0" (no pre-release tags)`);
  if (typeof manifest.license !== "string" || !manifest.license.trim())
    warnings.push(`mod.json: no "license": the portal takes no release without one (an OSI-listed licence; a mod built `
      + `into the game, a GPL-compatible one)`);
  if (typeof manifest.id === "string" && manifest.id.startsWith("local/"))
    hints.push(`mod.json: the owner "local" is for mods never published: the portal takes a release under your own `
      + `account's name`);
  if (readable)
    oks.push(`mod.json: read as the game reads it (${manifest.id} ${manifest.version})`);

  const declared = new Set([...(Array.isArray(manifest.permissions) ? manifest.permissions : []),
    ...(Array.isArray(manifest.optionalPermissions) ? manifest.optionalPermissions : [])]
    .filter((p) => typeof p === "string"));
  const hasNet = [...declared].some((p) => p.startsWith("net:") || p === "net.lan")
    || (Array.isArray(manifest.net) && manifest.net.length > 0);
  const netOrigins = new Set([...(Array.isArray(manifest.net) ? manifest.net : []),
    ...[...declared].filter((p) => p.startsWith("net:")).map((p) => p.slice(4))]
    .map((o) => (o === "*" ? "*" : originDecl(o))).filter(Boolean));

  // ---- the source: permissions used, mods imported, budgets ----
  const typescript = isTypeScriptMod(modDir);
  if (typeof manifest.entry === "string") {
    const entry = path.join(modDir, manifest.entry);
    if (!fs.existsSync(entry))
      errors.push(`mod.json: "entry" is "${manifest.entry}", and there is no such file` + (typescript
        ? " (a TypeScript mod's entry is its source: src/main.ts)" : ""));
  }
  const files = manifest.runtime === "js" ? sourceFiles(modDir, listFiles, isTypeScriptMod) : [];
  const packed = new Set(packFiles(modDir).map((f) => f.name));   // (what a package holds: a read of anything else fails there)
  const used = new Map();   // permission -> [where]
  const handleUsed = new Set();   // (a handle's method called: scan.js handleUses)
  const deps = new Map((Array.isArray(manifest.dependencies) ? manifest.dependencies : [])
    .map(parseDependency).filter(Boolean).map((d) => [d.id, d.kind]));
  let frameUses = 0;
  for (const file of files) {
    const rel = path.relative(modDir, file).split(path.sep).join("/");
    let scan;
    try {
      scan = scanFile(file);
    } catch (err) {
      warnings.push(`${rel}: not read (${err.message})`);
      continue;
    }
    for (const u of scan.uses) {
      if (u.permission === "none")
        continue;
      if (!used.has(u.permission))
        used.set(u.permission, []);
      used.get(u.permission).push(`${rel}:${u.line} ${u.path}`);
    }
    for (const imp of scan.imports) {
      if (!imp.typeOnly && (imp.json || imp.spec.endsWith(".json")) && /^\.\.?\//.test(imp.spec)) {
        const target = path.posix.normalize(path.posix.join(path.posix.dirname(rel), imp.spec));
        const problem = imp.json ? dataProblem(modDir, target, "json", packed) : null;
        if (!imp.json)
          errors.push(`${rel}:${imp.line}: imports "${imp.spec}" without with { type: "json" }, which the game refuses: `
            + `import t from "${imp.spec}" with { type: "json" }`);
        else if (problem)
          errors.push(`${rel}:${imp.line}: imports "${imp.spec}": ${problem}`);
      }
      if (imp.spec.startsWith("longshot") && !imp.typeOnly && !schema.modules.some((m) => m.name === imp.spec))
        errors.push(`${rel}:${imp.line}: imports "${imp.spec}", which API ${schema.version} does not have`);
      if (imp.spec.startsWith("mod:") && !imp.typeOnly) {
        const id = imp.spec.slice(4);
        const kind = deps.get(id);
        if (!kind)
          errors.push(`${rel}:${imp.line}: imports "${imp.spec}", which "dependencies" does not name: the game does `
            + `not link it (longshot-mod add ${id})`);
        else if (kind === "incompatible")
          errors.push(`${rel}:${imp.line}: imports "${imp.spec}", which "dependencies" names as incompatible (!)`);
        else if (kind !== "required" && kind !== "unordered")
          warnings.push(`${rel}:${imp.line}: a static import of "${imp.spec}", an optional dependency: the mod does not `
            + `start without it. load("${id}") of longshot/mods takes an optional one`);
      }
    }
    for (const u of scan.fileUses ?? []) {
      const fn = u.fn.slice("files.".length);
      if (fn === "exists" || fn === "size")
        continue;   // (asking is the point: a file that is not there is an answer)
      const problem = dataProblem(modDir, u.path, fn === "list" ? "folder" : fn.startsWith("json") ? "json"
        : fn.startsWith("text") ? "text" : "bytes", packed);
      if (problem)
        errors.push(`${rel}:${u.line}: files.${fn}(${JSON.stringify(u.path)}): ${problem}`);
    }
    for (const p of scan.handleUses ?? [])
      handleUsed.add(p);
    frameUses += scan.frameUses;
    for (const line of scan.unfilteredLists)
      hints.push(`${rel}:${line}: actors.list() with no filter makes an object of every actor: a query `
        + `({ typePrefix: "Enemy_", near: { position, within: 25 }, limit: 32 }) is applied in C, before anything reaches the script (spec 7.5)`);
    for (const line of scan.endless)
      hints.push(`${rel}:${line}: a loop with no end condition: a callback has 5 ms of CPU time, then it is `
        + `interrupted and counted as a fault (3 in a minute stop the mod)`);
    for (const { url, line } of scan.urls) {
      const o = originOf(url);
      if (!o) {
        if (/^(ws|http):/i.test(url))
          warnings.push(`${rel}:${line}: "${url}": the game reaches only https:// and wss:// (spec 9.4)`);
        continue;
      }
      if (hasNet && !netOrigins.has("*") && !netOrigins.has(o.origin))
        warnings.push(`${rel}:${line}: "${url}": its origin ${o.origin} is not in "net"`);
    }
  }
  if (frameUses)
    hints.push(`the mod runs code on every frame (${frameUses} frame or useFrame use${frameUses > 1 ? "s" : ""}): one `
      + `mod's script has 2 ms a frame before it is warned (8 ms, a fault); update, a timer (every) or useGame do less`);
  for (const [perm, where] of [...used].sort()) {
    const ok = perm === "net" ? hasNet : declared.has(perm);
    if (!ok)
      errors.push(`the code uses ${perm === "net" ? "the network (a net:<origin> permission and a \"net\" entry)" : perm}, `
        + `which mod.json does not declare: ${where.slice(0, 3).join(", ")}${where.length > 3 ? `, and ${where.length - 3} more` : ""}`
        + ` (the call throws PermissionError in the game). Add it to "permissions", or to "optionalPermissions" and `
        + `request() it` + (SHARED_WRITES.includes(perm) && (manifest.multiplayer ?? "local") === "local"
        ? `; with ${perm} the mod also needs "multiplayer": "all" or "host"` : ""));
  }
  if (files.length)
    for (const perm of declared) {
      if (UNSEEN.has(perm) || perm.startsWith("net:") || perm.startsWith("memory.") || used.has(perm) || handleUsed.has(perm))
        continue;
      if (Array.isArray(manifest.optionalPermissions) && manifest.optionalPermissions.includes(perm))
        continue;
      warnings.push(`mod.json declares ${perm}, which the code does not seem to use: the player is asked for it `
        + `before the mod starts (lint follows imports of longshot/* and the members called on them)`);
    }
  if (files.length && !errors.some((e) => e.startsWith("the code uses")))
    oks.push(`the permissions the code uses are declared (${[...used.keys()].sort().join(", ") || "none"})`);

  // ---- what a package of it would hold ----
  let scriptBytes = 0;
  for (const { name, file } of packFiles(modDir)) {
    let size = 0;
    try {
      size = fs.statSync(file).size;
    } catch {
      continue;
    }
    if (/\.m?js$/.test(name))
      scriptBytes += size;
    const kind = gameFormat(name, file);
    if (!kind)
      continue;
    const made = authoredAnim(name, file);
    if (made) {   // (an animation of the author's: docs/modding/assets.md)
      oks.push(`${name}: the mod's own animation, longshot-mod anim's of ${made} beside it`);
      continue;
    }
    if (name.split("/")[0] === "romfs")
      warnings.push(`${name}: ${kind} in romfs/: the portal holds a release with replacement game files for a person's `
        + `approval, every release; a file copied or edited from the game must never be shared (spec 12.5, 15.4)`);
    else
      errors.push(`${name}: ${kind}, outside romfs/: a package carries scripts, typed patches, text and authored `
        + `assets, never the game's own files or anything made from them (spec 12.5)`
        + (/\.anim\.bfres$/i.test(name) ? `; an animation of your own is kept with the glTF longshot-mod anim made it of, `
          + `beside it under the same name, so lint can make it again and see it is yours` : ""));
  }
  for (const name of gameDataFiles(modDir))   // (anywhere in the folder, packed or not: a mod's folder is often a repository)
    errors.push(gameDataProblem(name));
  if (scriptBytes > SCRIPT_BYTES)
    errors.push(`the package's scripts are ${(scriptBytes / 1048576).toFixed(1)} MB: a mod's bundled script is at most `
      + `2 MB (spec 13)`);
  else if (scriptBytes > SCRIPT_BYTES / 2)
    hints.push(`the package's scripts are ${(scriptBytes / 1048576).toFixed(1)} MB, past half the 2 MB a mod may bundle`);
  return { errors, warnings, hints, oks, manifest };
}

/** longshot-mod lint [folder]: @returns {number} the exit code */
export function lint({ modDir = ".", print = (l) => console.log(l) } = {}) {
  const r = lintMod(modDir);
  for (const l of r.oks)
    print(`ok - ${l}`);
  for (const l of r.errors)
    print(`not ok - ${l}`);
  for (const l of r.warnings)
    print(`warning: ${l}`);
  for (const l of r.hints)
    print(`hint: ${l}`);
  print(r.errors.length ? `lint: ${r.errors.length} problem${r.errors.length > 1 ? "s" : ""}` : "lint: no problems");
  return r.errors.length ? 1 : 0;
}
