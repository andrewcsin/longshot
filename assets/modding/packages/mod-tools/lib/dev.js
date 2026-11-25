// longshot-mod dev: the author's loop with the game (spec 13, "The loop"; 7.6; docs/modding/tools.md). It watches the
// mod's folder, and at each change checks that its modules compile and link as the game's (oxc-transform, lib/link.js),
// checks its types (with the mod's tsc, unless --no-types) and copies what a package of it would hold (lib/pack.js
// packFiles: mod.json, src/, assets) into the game's mods folder, as mods/<owner>/<name>/. Nothing is built: the game
// compiles the TypeScript as it loads it.
//
// The reload is the game's own, for every player (HOS_MODS_WATCH=0 turns it off): the game watches the mods folder with
// the system's change notices and reloads a folder mod once its files have been still for 0.3 s (host/modapi/watch.c;
// docs/modding/dev.md). So the copy is the signal: only the files that differ are written (each to a dot file first,
// which the game's watch leaves out, then renamed over the old one), files gone from the mod are removed, and a round
// that changed nothing writes nothing and reloads nothing. --reload touches mod.json's copy when nothing else changed,
// which makes the game reload it all the same (the watch compares size and time). The control bridge's mod.reload is not built yet (spec 13).
//
// The game does not read mod.json again at a reload: a change of its permissions, settings or entry is said here as one
// that takes a restart. Lines of the game's log that name the mod are printed as they come (logs/longshot_log.txt in the
// game folder), so its log.info lines and faults show in the terminal.
//
// Where the game is: --game <runtime folder> (its mods/ folder, whose mods `longshot mod run` loads as development mods,
// LONGSHOT_DEV_MODS; --mods <folder> names another), else LONGSHOT_GAME, else .longshot-mod.json's "game" in the mod's
// folder.

import fs from "node:fs";
import path from "node:path";
import { readManifest } from "./manifest.js";
import { findTsc, isTypeScript, isTypeScriptMod, loadCompiler, runTsc, toolLine } from "./compile.js";
import { writeEnvTypes } from "./env-types.js";
import { linkCheck } from "./link.js";
import { packFiles } from "./pack.js";
import { readLocalConfig } from "./registry.js";

export const MARK = ".longshot-dev";   // (in the copy: made by dev; a dot file, which the game's walk leaves out)
const QUIET_MS = 200;

/** {game, mods, why}: the game folder and its mods folder, or why there is none. */
export function findTarget(modDir, { game, mods } = {}) {
  if (mods)
    return { game: game ? path.resolve(game) : null, mods: path.resolve(mods) };
  const given = game ?? process.env.LONGSHOT_GAME ?? (() => {
    const c = readLocalConfig(modDir);
    return typeof c.game === "string" ? path.resolve(modDir, c.game) : undefined;
  })();
  if (!given)
    return { why: "where is the game? --game <its folder> (a runtime, with the longshot executable), or LONGSHOT_GAME, "
      + "or \"game\" in .longshot-mod.json beside mod.json" };
  const g = path.resolve(given);
  if (!fs.existsSync(g) || !fs.statSync(g).isDirectory())
    return { why: `${g}: no such folder` };
  if (path.basename(g) === "mods" && fs.existsSync(path.join(path.dirname(g), "longshot_version.txt")))
    return { game: path.dirname(g), mods: g };
  return { game: g, mods: path.join(g, "mods") };
}

/** The copy's folder for a mod: mods/<owner>/<name>, its id's own path (docs/modding/manifest.md, "Where the folder goes"). */
export const copyFolder = (modsDir, id) => path.join(modsDir, ...id.split("/"));

const sameFile = (a, b) => {
  try {
    const sa = fs.statSync(a);
    const sb = fs.statSync(b);
    return sa.size === sb.size && fs.readFileSync(a).equals(fs.readFileSync(b));
  } catch {
    return false;
  }
};

function listCopy(dir) {
  const out = [];
  const walk = (d, rel) => {
    for (const e of fs.readdirSync(d, { withFileTypes: true })) {
      const r = rel ? `${rel}/${e.name}` : e.name;
      if (e.isDirectory())
        walk(path.join(d, e.name), r);
      else
        out.push(r);
    }
  };
  if (fs.existsSync(dir))
    walk(dir, "");
  return out;
}

/**
 * The mod's package files copied into `dest`: only those that differ, each through a dot file and a rename; files no
 * longer in the mod removed (never dot files: the mark and what the game keeps there). Refuses a folder dev did not
 * make that holds another mod or files.
 * @returns {{written: string[], removed: string[]}}
 */
export function syncMod(modDir, dest, id) {
  const mark = path.join(dest, MARK);
  if (fs.existsSync(dest) && !fs.existsSync(mark)) {
    let other = null;
    try {
      other = JSON.parse(fs.readFileSync(path.join(dest, "mod.json"), "utf8")).id;
    } catch { /* (none, or not one) */ }
    // (a copy of the same mod made by hand is taken over; another mod's folder, or files of no mod, are not)
    if (other !== null && other !== id)
      throw new Error(`${dest} holds ${other}, not ${id}: not replaced (move it away first)`);
    if (other === null && listCopy(dest).length)
      throw new Error(`${dest} holds files that are not a copy of ${id}: not replaced (move it away first)`);
  }
  fs.mkdirSync(dest, { recursive: true });
  if (!fs.existsSync(mark))
    fs.writeFileSync(mark, `made by longshot-mod dev from ${modDir}: this folder is replaced at each round\n`);
  const want = packFiles(modDir);
  const names = new Set(want.map((f) => f.name));
  const written = [];
  const removed = [];
  for (const { name, file } of want) {
    const to = path.join(dest, ...name.split("/"));
    if (sameFile(file, to))
      continue;
    fs.mkdirSync(path.dirname(to), { recursive: true });
    const tmp = path.join(path.dirname(to), `.${path.basename(to)}.longshot-dev-tmp`);
    fs.copyFileSync(file, tmp);
    fs.renameSync(tmp, to);
    written.push(name);
  }
  for (const rel of listCopy(dest)) {
    if (names.has(rel) || rel.split("/").some((p) => p.startsWith(".")))
      continue;
    fs.rmSync(path.join(dest, ...rel.split("/")));
    removed.push(rel);
  }
  // empty folders left by removed files
  for (const rel of removed) {
    let d = path.dirname(path.join(dest, ...rel.split("/")));
    while (d.startsWith(dest) && d !== dest && fs.existsSync(d) && fs.readdirSync(d).length === 0) {
      fs.rmdirSync(d);
      d = path.dirname(d);
    }
  }
  return { written, removed };
}

// What a reload does not take: mod.json is read at the game's start only
const RESTART_FIELDS = ["id", "entry", "runtime", "permissions", "optionalPermissions", "settings", "net", "exports",
  "dependencies", "claims", "multiplayer", "requires", "api"];

export function restartFields(before, after) {
  return RESTART_FIELDS.filter((k) => JSON.stringify(before?.[k]) !== JSON.stringify(after?.[k]));
}

// (each tool's line printed when it is not the one the round before took: once, as a rule)
function sayTool(tool, key, print, last) {
  const line = toolLine(tool);
  if (last?.[key] !== line)
    print(line);
  if (last)
    last[key] = line;
}

function typeCheck(modDir, print, last) {
  const tsc = findTsc(modDir);
  if (!tsc || !fs.existsSync(path.join(modDir, "tsconfig.json")))
    return true;   // (no tsc: nothing to check types with; the game runs the mod all the same)
  sayTool(tsc, "tsc", print, last);
  const r = runTsc(tsc, ["--noEmit", "-p", modDir], { cwd: modDir });
  if (r.status !== 0) {
    print(`${(r.stdout + r.stderr).trim()}`);
    print("not copied: tsc --noEmit found type errors (above)");
    return false;
  }
  return true;
}

/**
 * One round: compile and link, check types, copy. @returns {Promise<{ok: boolean, written: string[], removed: string[]}>}
 */
export async function devRound({ modDir, dest, types = true, reload = false, print, last }) {
  let manifest;
  try {
    manifest = readManifest(modDir).manifest;
  } catch (err) {
    print(`not copied: ${err.message}`);
    return { ok: false, written: [], removed: [] };
  }
  if (isTypeScriptMod(modDir) || isTypeScript(manifest.entry ?? "")) {
    let compiler = null;
    try {
      compiler = await loadCompiler(modDir);
    } catch (err) {
      if (err?.name !== "NoCompilerError")
        throw err;
      print(`warning: not compiled here (the game compiles it): ${err.message}`);
    }
    if (compiler)
      sayTool(compiler, "oxc", print, last);
    for (const rel of compiler ? [manifest.entry, manifest.content].filter((x) => typeof x === "string") : []) {
      try {
        await linkCheck(modDir, compiler, rel);
      } catch (err) {
        print(err.message);
        print("not copied: the game would not load it (above)");
        return { ok: false, written: [], removed: [] };
      }
    }
    writeEnvTypes(modDir);   // (longshot-env.d.ts, for the types)
    if (types && !typeCheck(modDir, print, last))
      return { ok: false, written: [], removed: [] };
  }
  const r = syncMod(modDir, dest, manifest.id);
  if (!r.written.length && !r.removed.length && reload) {
    const m = path.join(dest, "mod.json");
    const now = new Date();
    fs.utimesSync(m, now, now);
    r.written.push("mod.json (touched)");
  }
  if (r.written.length || r.removed.length) {
    print(`${manifest.id}: copied to ${dest}: ${[...r.written, ...r.removed.map((n) => `-${n}`)].join(", ")}`
      + " (the game reloads it within a second: hot reload is on unless HOS_MODS_WATCH=0)");
    const changed = last.manifest ? restartFields(last.manifest, manifest) : [];
    if (changed.length)
      print(`  mod.json's ${changed.join(", ")} changed: the game reads mod.json at its start only, so this takes a `
        + "restart of the game (a reload keeps the old)");
  } else
    print(`${manifest.id}: nothing changed in ${dest}, so no reload`);
  last.manifest = manifest;
  return { ok: true, ...r };
}

/** Lines of the game's log that name the mod, printed as they are added. @returns {() => void} the stop */
function tailLog(game, id, print) {
  const files = [path.join(game, "logs", "longshot_log.txt"), path.join(game, "longshot_log.txt")];
  let file = files.find((f) => fs.existsSync(f)) ?? files[0];
  let at = fs.existsSync(file) ? fs.statSync(file).size : 0;
  let rest = "";
  const timer = setInterval(() => {
    const f = files.find((x) => fs.existsSync(x));
    if (!f)
      return;
    if (f !== file) {
      file = f;
      at = 0;
    }
    const size = fs.statSync(file).size;
    if (size < at)
      at = 0;   // (a new log: the game started again)
    if (size === at)
      return;
    const fd = fs.openSync(file, "r");
    const buf = Buffer.alloc(Math.min(size - at, 1 << 20));
    fs.readSync(fd, buf, 0, buf.length, at);
    fs.closeSync(fd);
    at += buf.length;
    const lines = (rest + buf.toString("utf8")).split("\n");
    rest = lines.pop();
    for (const l of lines)
      if (l.includes(id))
        print(`game: ${l.trimEnd()}`);
  }, 250);
  return () => clearInterval(timer);
}

/** The paths of the mod's folder whose changes start a round: not what longshot-mod writes, tests or the tools' files. */
export function watched(rel, typescript = true) {
  const parts = rel.split(/[\\/]/);
  if (parts.some((p) => p.startsWith(".") || p === "node_modules"))
    return false;
  if (typescript && (parts[0] === "longshot-env.d.ts" || parts[0] === "mod.d.ts"))
    return false;   // (written by longshot-mod itself)
  return !["test", "tests", "types", "package-lock.json", "longshot-lock.json"].includes(parts[0]) && !/\.lsmod$/i.test(rel);
}

/**
 * longshot-mod dev [folder] [--game DIR | --mods DIR] [--once] [--no-types] [--reload] [--no-log]
 * @returns {Promise<number>} the exit code (--once: the round's; otherwise when stopped)
 */
export async function dev({ modDir = ".", game, mods, once = false, types = true, reload = false, log = true,
  print = (l) => console.log(l), signal } = {}) {
  modDir = path.resolve(modDir);
  const target = findTarget(modDir, { game, mods });
  if (!target.mods) {
    print(`longshot-mod dev: ${target.why}`);
    return 2;
  }
  let manifest;
  try {
    manifest = readManifest(modDir).manifest;
  } catch (err) {
    print(`longshot-mod dev: ${err.message}`);
    return 1;
  }
  const dest = copyFolder(target.mods, manifest.id);
  const inside = path.relative(modDir, dest);
  if (!inside.startsWith("..") && !path.isAbsolute(inside)) {
    print(`longshot-mod dev: the game's mods folder ${target.mods} is inside the mod's own folder`);
    return 2;
  }
  if (target.game && !fs.existsSync(path.join(target.game, "longshot_version.txt")))
    print(`warning: ${target.game} has no longshot_version.txt: is it a game folder?`);
  for (const f of fs.existsSync(target.mods) ? fs.readdirSync(target.mods) : [])
    if (f.toLowerCase() === `${manifest.id.replace("/", ".")}_${manifest.version}.lsmod`)
      print(`(${f} is there too: the folder wins over a package of the same id, as development wants)`);
  const last = { manifest: null };
  let round;
  try {
    round = await devRound({ modDir, dest, types, reload, print, last });
  } catch (err) {
    print(`longshot-mod dev: ${err.message}`);
    return 1;
  }
  if (once)
    return round.ok ? 0 : 1;
  print(`watching ${modDir} (Ctrl+C to stop). The game reloads a folder mod when its files change; a mod `
    + "new to the game is found at its next start, and is off until it is turned on in the Mods tab.");
  const stopLog = log && target.game ? tailLog(target.game, manifest.id, print) : () => {};
  const ts = isTypeScriptMod(modDir);
  let timer = null;
  let running = false;
  let again = false;
  const go = async () => {
    if (running) {
      again = true;
      return;
    }
    running = true;
    try {
      await devRound({ modDir, dest, types, reload: false, print, last });
    } catch (err) {
      print(`not copied: ${err.message}`);
    }
    running = false;
    if (again) {
      again = false;
      go();
    }
  };
  const changed = (rel) => {
    if (rel && !watched(String(rel), ts))
      return;
    clearTimeout(timer);
    timer = setTimeout(go, QUIET_MS);
  };
  let watcher;
  try {
    watcher = fs.watch(modDir, { recursive: true }, (_, rel) => changed(rel));
  } catch {
    // (no recursive watch here: a walk every half second, as the game's own)
    let seen = snapshot(modDir, ts);
    const t = setInterval(() => {
      const now = snapshot(modDir, ts);
      if (now !== seen) {
        seen = now;
        changed(null);
      }
    }, 500);
    watcher = { close: () => clearInterval(t) };
  }
  await new Promise((resolve) => {
    const stop = () => resolve();
    process.once("SIGINT", stop);
    signal?.addEventListener("abort", stop, { once: true });
  });
  watcher.close();
  stopLog();
  clearTimeout(timer);
  return 0;
}

function snapshot(modDir, ts) {
  const parts = [];
  const walk = (d, rel) => {
    for (const e of fs.readdirSync(d, { withFileTypes: true })) {
      const r = rel ? `${rel}/${e.name}` : e.name;
      if (!watched(r, ts))
        continue;
      const p = path.join(d, e.name);
      if (e.isDirectory())
        walk(p, r);
      else {
        const st = fs.statSync(p);
        parts.push(`${r}:${st.size}:${st.mtimeMs}`);
      }
    }
  };
  walk(modDir, "");
  return parts.join("\n");
}
