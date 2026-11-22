// `longshot mod dev`: the author's loop with the running game (docs/modding/tools.md), under the game exe and in Node
// alike. It watches the mod's folder by polling (a walk of its files' sizes and times every half second: the shim has no
// file watch), and at each change:
//   1. checks it as the game would load it: mod.json, its modules compiled and linked (lib/link.js), the types with tsc
//      when there is one (unless --no-types);
//   2. when the mod's folder is not the game's mods/<owner>/<name>/ (the mod lives elsewhere), copies what a package of
//      it holds there (lib/dev.js syncMod: only the files that differ);
//   3. asks the running game to load it again: the control bridge's mod_reload (host/modapi/control_mods.c), never a
//      touch of a file's time; when mod.json changed in what a reload does not take (lib/dev.js restartFields), its
//      mod_restart with manifest: the game starts again, as it was started, and reads it. With no game answering it says
//      so: `longshot mod run` starts one.
// The mod's log lines come from the bridge too (subscribe mod_log), as the game writes them: its log.info lines, its
// faults and its reloads. A mod made by `longshot mod new` lives in the game's mods/ already, so nothing is copied.
import fs from "node:fs";
import path from "node:path";
import host from "./host.js";
import { readManifest } from "./manifest.js";
import { findTsc, isTypeScript, isTypeScriptMod, loadCompiler, runTsc, toolLine } from "./compile.js";
import { writeEnvTypes } from "./env-types.js";
import { linkCheck } from "./link.js";
import { copyFolder, restartFields, syncMod, watched } from "./dev.js";
import { connectBridge } from "./control-client.js";
import { controlOf, devSocket, findGame, isGameFolder } from "./game-find.js";

const POLL_MS = 500, QUIET_MS = 300;

/** A walk of the files a round looks at: their paths, sizes and times, as one string */
export function snapshot(modDir, ts) {
  const parts = [];
  const walk = (d, rel, depth) => {
    for (const e of depth < 12 ? fs.readdirSync(d, { withFileTypes: true }) : []) {
      const r = rel ? `${rel}/${e.name}` : e.name;
      if (!watched(r, ts))
        continue;
      const p = path.join(d, e.name);
      if (e.isDirectory())
        walk(p, r, depth + 1);
      else {
        const st = fs.statSync(p);
        parts.push(`${r}:${st.size}:${st.mtimeMs}`);
      }
    }
  };
  walk(modDir, "", 0);
  return parts.sort().join("\n");
}

/** Whether a and b are the same folder (by their real paths) */
function sameFolder(a, b) {
  try {
    return fs.realpathSync(a) === fs.realpathSync(b);
  } catch {
    return path.resolve(a) === path.resolve(b);
  }
}

/** One round's checks: true when the game would load the mod (what failed printed) */
async function checkRound(modDir, manifest, { types, print, last }) {
  if (isTypeScriptMod(modDir) || isTypeScript(manifest.entry ?? "") || isTypeScript(manifest.content ?? "")) {
    let compiler = null;
    try {
      compiler = await loadCompiler(modDir);
    } catch (err) {
      if (err?.name !== "NoCompilerError")
        throw err;
      print(`warning: not compiled here (the game compiles it): ${err.message}`);
    }
    if (compiler && last.oxc !== toolLine(compiler))
      print(last.oxc = toolLine(compiler));
    for (const rel of compiler ? [manifest.entry, manifest.content].filter((x) => typeof x === "string") : []) {
      try {
        await linkCheck(modDir, compiler, rel);
      } catch (err) {
        print(`not ok - ${err.message}`);
        print("not reloaded: the game would not load it (above)");
        return false;
      }
    }
    writeEnvTypes(modDir);   // (longshot-env.d.ts, for the types)
  }
  const tsc = types && fs.existsSync(path.join(modDir, "tsconfig.json")) ? findTsc(modDir) : null;
  if (tsc) {
    if (last.tsc !== toolLine(tsc))
      print(last.tsc = toolLine(tsc));
    const r = runTsc(tsc, ["--noEmit", "-p", modDir], { cwd: modDir });
    if (r.status !== 0) {
      print(`${((r.stdout ?? "") + (r.stderr ?? "")).trim()}`);
      print("not reloaded: tsc --noEmit found type errors (above; --no-types reloads with them)");
      return false;
    }
  } else if (types && !last.noTsc && isTypeScriptMod(modDir)) {
    last.noTsc = true;
    print("(no tsc for the mod: types not checked; LONGSHOT_TSC or the mod's own TypeScript 7 checks them)");
  }
  return true;
}

/**
 * longshot mod dev [folder] [--game DIR] [--once] [--no-types] [--no-log] [--reload]
 * @returns {Promise<number>} the exit code (--once: the round's)
 */
export async function devLoop({ modDir = ".", game, once = false, types = true, log = true, reload = false,
  print = (l) => process.stdout.write(l + "\n"), rounds = Infinity } = {}) {
  modDir = path.resolve(modDir);
  let manifest;
  try {
    manifest = readManifest(modDir).manifest;
  } catch (err) {
    print(`longshot mod dev: ${err.message}`);
    return 1;
  }
  const own = host.gameDir();
  const folder = game ? path.resolve(game) : own && isGameFolder(own) ? own
    : findGame({ modDir, env: process.env })?.folder ?? null;
  if (!folder || !isGameFolder(folder)) {
    print("longshot mod dev: no game found: --game <the game folder>, LONGSHOT_GAME, or the mod in a game's mods/");
    return 2;
  }
  const dest = copyFolder(path.join(folder, "mods"), manifest.id);
  const inPlace = sameFolder(modDir, dest);
  if (!inPlace) {
    const inside = path.relative(modDir, dest);
    if (!inside.startsWith("..") && !path.isAbsolute(inside)) {
      print(`longshot mod dev: the game's mods folder ${path.join(folder, "mods")} is inside the mod's own folder`);
      return 2;
    }
  }
  print(`${manifest.id}: ${inPlace ? `in the game's mods folder (${dest})` : `copied into ${dest} at each change`}`);
  const last = { manifest };
  let bridge = null, triedAt = 0, said = false;
  const connect = async () => {
    if (bridge || Date.now() - triedAt < 2000)
      return bridge;
    triedAt = Date.now();
    const c = controlOf(folder, host.pidAlive);
    const socket = c?.alive ? c.socket : devSocket(folder, process.env).path;
    try {
      bridge = await connectBridge(socket);
      if (log && !once)
        await bridge.request("subscribe", { events: ["mod_log"], mod: manifest.id });
      print(`attached to the game (${socket})${log && !once ? ": its log lines of the mod follow" : ""}`);
      said = false;
    } catch {
      bridge = null;
      if (!said)
        print("no running game answers: longshot mod run starts one (each change is checked meanwhile)");
      said = true;
    }
    return bridge;
  };
  const round = async (changed) => {
    let m;
    try {
      m = readManifest(modDir).manifest;
    } catch (err) {
      print(`not reloaded: ${err.message}`);
      return false;
    }
    if (!(await checkRound(modDir, m, { types, print, last })))
      return false;
    let copied = null;
    if (!inPlace) {
      try {
        copied = syncMod(modDir, dest, m.id);
      } catch (err) {
        print(`not copied: ${err.message}`);
        return false;
      }
      if (copied.written.length || copied.removed.length)
        print(`${m.id}: copied to ${dest}: ${[...copied.written, ...copied.removed.map((n) => `-${n}`)].join(", ")}`);
    }
    const fields = restartFields(last.manifest, m);
    last.manifest = m;
    if (fields.length && (changed || reload)) {
      print(`  mod.json's ${fields.join(", ")} changed: the game reads mod.json at its start only, so the game starts `
        + "again (mod_restart)");
      const b = await connect();
      if (!b)
        return true;
      try {
        const r = await b.request("mod_restart", { mod: m.id, manifest: true });
        print(r.relaunching ? `ok - ${m.id}: checked, and the game starts again to read its mod.json`
          : `ok - ${m.id}: checked, and started again`);
      } catch (err) {
        print(`${m.id}: the game did not start again: ${err.message} (longshot mod stop, then longshot mod run)`);
      }
      bridge?.close();   // (the game goes: its new bridge is attached at the next round)
      bridge = null;
      triedAt = 0;
      return true;
    }
    const wanted = changed || reload || (copied && (copied.written.length || copied.removed.length));
    if (!wanted) {
      print(`ok - ${m.id}: checked`);
      return true;
    }
    const b = await connect();
    if (!b)
      return true;
    try {
      await b.request("mod_reload", { mod: m.id });
      print(`ok - ${m.id}: checked, and the game reloads it at its next frame`);
    } catch (err) {
      print(`${m.id}: the game did not reload it: ${err.message}`);
      if (err.code === undefined) {
        bridge?.close();
        bridge = null;
      }
    }
    return true;
  };
  const ts = isTypeScriptMod(modDir);
  let seen = snapshot(modDir, ts);
  if (!once)
    await connect();
  let ok;
  try {
    ok = await round(false);
  } catch (err) {
    print(`longshot mod dev: ${err.message}`);
    return 1;
  }
  if (once) {
    bridge?.close();
    return ok ? 0 : 1;
  }
  print(`watching ${modDir} (Ctrl+C to stop)`);
  let pendingSince = 0;
  for (let n = 0; n < rounds;) {
    // (the bridge's events while waiting: the mod's log lines)
    if (bridge) {
      const e = await bridge.event(POLL_MS);
      if (e === undefined) {
        print("(the game closed)");
        bridge.close();
        bridge = null;
        triedAt = Date.now();
      } else if (e?.event === "mod_log")
        print(`game: ${String(e.frame).padStart(7)} ${String(e.level).padEnd(5)} ${e.text}`);
      else if (e?.event === "mod_log_dropped")
        print(`game: (${e.lines} lines dropped)`);
    } else {
      await host.sleep(POLL_MS);
      if (log)
        await connect();
    }
    let now;
    try {
      now = snapshot(modDir, ts);
    } catch {
      continue;   // (a file moved mid-walk: the next walk)
    }
    if (now !== seen) {
      seen = now;
      pendingSince = Date.now();
    } else if (pendingSince && Date.now() - pendingSince >= QUIET_MS) {
      pendingSince = 0;
      n++;
      try {
        await round(true);
      } catch (err) {
        print(`not reloaded: ${err.message}`);
      }
    }
  }
  bridge?.close();
  return 0;
}
