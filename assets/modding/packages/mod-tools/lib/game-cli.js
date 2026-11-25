// `longshot mod <command>`: the game's own commands for mod authors (docs/modding/tools.md). The game exe runs this file
// in QuickJS-ng (the game binary's mod tool, game/crates/script/src/modtool: <game>/sdk/tools/lib/game-cli.js), and
// the npm package's longshot-mod forwards these commands to it (bin/longshot-mod.js); in a checkout (or with
// LONGSHOT_MOD_NODE=1) Node runs it directly. Only node:* modules of the game's listed subset (the tool's shim.js),
// host.js and vm.js are imported, here and by what it imports.
//
// Those that need the game, here; those that work on a mod's folder (check, lint, pack, types, dev, test, add, publish,
// anim, skeleton), lib/mod-commands.js's.
//
//   where [--json]       the game folder, its version, mods, saves, logs, SDK, Dev profile and the running game
//   doctor               the same as checks, each with what to do
//   new <name>           a mod in mods/<owner>/<name>/ from the SDK's template (--owner, --title, --json)
//   run                  the game in its Dev profile, dev mode, the control bridge on a private socket, the sandbox on
//   attach               the game `run` started: is it there, which socket (--json)
//   status [--json]      the running game and its mods, and a permission prompt that waits
//   reload [id]          a folder mod loaded again (default: the mod of the folder here)
//   restart [id]         a folder mod started again from its entry (--manifest: the game itself, to read mod.json)
//   log [id] [--follow] [--lines N]   a mod's last lines, then the new ones
//   eval <code|-f file>  code run in the mod's own runtime (the bridge's mod_eval, behind its gates)
//   shot, press, stick, sequence, teleport, wait, raw   the control bridge's own commands
//   allow <id>           the mod on in the Dev profile's list, granted its safe permissions (a person, at a terminal)
//   stop                 the running game closed
//   data [--json] [--out FILE]   the player's own game's names as JSON, on their PC alone (lib/game-data.js)
import fs from "node:fs";
import path from "node:path";
import { fileURLToPath } from "node:url";
import host from "./host.js";
import { connectBridge, needCommand } from "./control-client.js";
import { MOD_COMMANDS, USAGE as MOD_USAGE, UsageError } from "./mod-commands.js";
import { schema } from "./manifest.js";
import { DataError, dataCommand, LISTS as DATA_LISTS } from "./game-data.js";
import { controlOf, devMods, devProfile, devSocket, exeOf, findGame, isGameFolder, launcherBuilds, launcherHome, onPath,
  playerUser, readJson, readStamp, sdkOf } from "./game-find.js";
import { confineCommand } from "./fence.js";

const USAGE = `usage: longshot mod <command> [options]

  where [--json]                    Where the game, its mods, saves, logs, SDK and the running game are.
  format [folder] [--check]         The mod's .ts, .tsx, .js... formatted (oxc's formatter, 120 wide or the mod's
                                    .oxfmtrc.json). --check: write nothing, exit 1 naming each file not formatted.
  doctor                            What is there and what is missing, each with what to do.
  new <name> [--owner NAME] [--title TEXT] [--json]
                                    A new mod in the game's mods/<owner>/<name>/ (owner: local unless given):
                                    mod.json, src/main.ts, a test, tsconfig.json with the SDK's types in .longshot/,
                                    AGENTS.md (and CLAUDE.md) for a coding agent, a README.
  run [--no-seed] [--eval] [--wait SECONDS] [--json]
                                    Start the game in its Dev profile: its own mods list and trust file (dev/), a
                                    user folder of its own (dev/user/) seeded with a copy of the player's newest save,
                                    dev mode, the sandbox on and the control bridge on a private socket. The player's
                                    own list and saves are left as they are. Waits until the game answers. --eval:
                                    HOS_CONTROL_EVAL=1 too, which longshot mod eval needs.
  attach [--json]                   Whether the game run started is there, and its socket.
  status [--json]                   The running game and its mods (state, faults), and a permission prompt that waits.
  reload [id] [--mod DIR]           Load a folder mod again (the game does it by itself when a file changes).
  restart [id] [--mod DIR] [--manifest] [--json]
                                    Start a folder mod again from its entry, in a new runtime (a reload keeps its
                                    dev.keep values; this does not). --manifest: start the game itself again, which
                                    reads mod.json (it is read at the game's start alone).
  log [id] [--mod DIR] [--lines N] [--follow]
                                    A mod's last lines (its log, its faults), then with --follow the new ones as they
                                    come, until the game closes.
  eval <code> | -f FILE [--id ID] [--mod DIR] [--timeout S] [--json]
                                    Run code in the mod's own runtime, with its grants and budgets: a module whose
                                    imports are the mod's (import * as main from "./src/main.ts"); its default export
                                    is printed as JSON, then its log lines and its error. Only in dev mode with
                                    HOS_CONTROL_EVAL=1 (longshot mod run --eval), for a folder mod in mods/ that is no
                                    system mod and holds no unsafe permission.
  shot [PATH] [--json]              A screenshot (PNG) of the next frame: PATH, else the bridge's shots/ folder.
  press <BUTTONS> [--frames N] [--exclusive]
                                    Hold buttons ("A", "A+B", "ZL+LUP") for N frames (8).
  stick <L|R> <X> <Y> [--frames N]  Hold a stick at X, Y (-1 to 1) for N frames (8).
  sequence <FILE> [--units frames|hos]
                                    Presses from a file: JSON steps ([{"buttons": "A", "at": 0, "frames": 8}, ...]) or
                                    HOS_INPUT_SCRIPT's text ("0:A,30:B/12").
  teleport [DESTINATION]            Teleport (OoT) to a destination's index or map; with none, the destinations.
  wait <STATE|EVENT> [ARG] [--timeout S]
                                    Until the game is in a state (boot, intro, menu, loading, play), or an event
                                    (in_play, loading_start, loading_end, change, map [NAME], frames N).
  raw <JSON> [--timeout S]          One request of the bridge's protocol ({"cmd": "status"}); the reply printed.
  allow <id> [--mod DIR]            For a person at a terminal, with the game closed: the mod on in the Dev profile's
                                    list (dev/profile.json), granted the permissions its mod.json lists that are not of
                                    the unsafe tier, after they type its id back. Never the trust file: an unsafe
                                    permission and a code mod's acceptance stay the game's own questions.
  stop                              Close the running game.
  data [--json] [--out FILE] [--lists LIST,...] [--language CODE]
                                    Your own game's names, read from its romfs/ as it ships (no mods): actors, maps,
                                    items, flags, songs, sounds, message labels and texts, models, textures, tables.
                                    Without --json or --out, each list's count. --out: the JSON written to FILE (whole,
                                    or not at all). --language: the texts' (USen, en, fr-CA...; default the game's).
                                    Made from your game: it stays on this PC, never in a mod, a repository or a chat.
${MOD_USAGE}

  id: a mod's id (owner/name); default the mod.json of --mod DIR, else of the folder here.
  --game DIR: the game folder (default: the game this command is, else LONGSHOT_GAME, the mod's folder, the
  launcher's default build).`;

function parse(rest, flags, valued) {
  const o = { _: [] };
  for (let i = 0; i < rest.length; i++) {
    const a = rest[i];
    if (valued.includes(a)) {
      if (i + 1 >= rest.length) throw new UsageError(`${a} takes a value`);
      o[a] = rest[++i];
    } else if (flags.includes(a)) {
      o[a] = true;
    } else if (a.startsWith("-")) {
      throw new UsageError(`unknown option ${a}`);
    } else {
      o._.push(a);
    }
  }
  return o;
}

const say = (s) => process.stdout.write(s + "\n");
const warn = (s) => process.stderr.write(s + "\n");
const json = (v) => say(JSON.stringify(v, null, 2));

/** The game folder: the exe's own under the game, else findGame's */
function theGame(o) {
  if (o["--game"]) return { folder: path.resolve(o["--game"]), how: "--game" };
  const own = host.gameDir();
  if (own && isGameFolder(own)) return { folder: own, how: "this game" };
  return findGame({ modDir: o["--mod"] ?? ".", env: process.env });
}
function needGame(o) {
  const g = theGame(o);
  if (!g || !isGameFolder(g.folder))
    throw new UsageError("no game found: give --game <the game folder> (or set LONGSHOT_GAME), or run the game's own "
      + "bin/longshot mod ...");
  return g;
}

function where(g) {
  const folder = g.folder, stamp = readStamp(folder), sdk = sdkOf(folder, process.env), dev = devProfile(folder);
  const control = controlOf(folder, host.pidAlive);
  const home = launcherHome(process.env), build = launcherBuilds(process.env).find((b) => path.resolve(b.folder) === path.resolve(folder));
  const user = playerUser(folder, process.env);
  return {
    game: folder,
    how: g.how,
    exe: exeOf(folder),
    version: stamp.version ?? host.version() ?? null,
    source: stamp.source ?? null,
    modsApi: stamp.mods_api ?? null,
    sdk: sdk ? { dir: sdk.dir, version: sdk.json?.version ?? null, docs: sdk.docs, examples: sdk.examples,
      types: path.dirname(sdk.types[0][0]), templates: sdk.templates, checkout: sdk.checkout } : null,
    mods: path.join(folder, "mods"),
    user: user.folder,
    userFrom: user.how,
    dev: { list: dev.list, trust: dev.trust, user: dev.user, socket: devSocket(folder, process.env).path },
    logs: path.join(folder, "logs"),
    log: path.join(folder, "logs", "longshot_log.txt"),
    running: control,
    launcher: { home, build: build ? { id: build.id, name: build.name } : null },
    tools: { node: onPath("node"), tsc: process.env.LONGSHOT_TSC || onPath("tsc"), git: onPath("git") },
  };
}

function cmdWhere(rest) {
  const o = parse(rest, ["--json"], ["--game", "--mod"]);
  const w = where(needGame(o));
  if (o["--json"]) return json(w), 0;
  const line = (k, v) => say(`${k.padEnd(10)} ${v ?? "(none)"}`);
  line("game", `${w.game} (${w.how})`);
  line("version", w.version && `${w.version}${w.modsApi ? `, mods API ${w.modsApi}` : ""}`);
  line("exe", w.exe);
  line("sdk", w.sdk?.dir);
  line("docs", w.sdk && w.sdk.docs);
  line("mods", w.mods);
  line("saves", `${w.user} (${w.userFrom})`);
  line("dev", `${path.dirname(w.dev.list)} (list, trust file, user folder of longshot mod run)`);
  line("logs", w.logs);
  line("running", w.running ? `${w.running.alive ? "yes" : "no (a stale file)"}: pid ${w.running.pid}, ${w.running.socket}`
    + `${w.running.dev ? ", dev mode" : ""}` : "no");
  line("launcher", w.launcher.build ? `${w.launcher.home} (build ${w.launcher.build.name || w.launcher.build.id})` : w.launcher.home);
  line("tools", Object.entries(w.tools).map(([k, v]) => `${k} ${v ? "yes" : "no"}`).join(", "));
  return 0;
}

function cmdDoctor(rest) {
  const o = parse(rest, [], ["--game", "--mod"]);
  const w = where(needGame(o));
  let bad = 0;
  const check = (ok, text, fix) => {
    say(`${ok ? "ok     " : "missing"} ${text}${ok || !fix ? "" : `: ${fix}`}`);
    if (!ok) bad++;
  };
  check(fs.existsSync(w.exe), `the game (${w.exe})`, "build it with the Longshot Launcher");
  check(!!w.sdk, "the SDK (sdk/: docs, types, examples, these tools)", "build the game again with a Longshot that ships it");
  check(!!w.sdk && fs.existsSync(w.sdk.docs), "the modding docs", "build the game again");
  check(fs.existsSync(w.mods), `the mods folder (${w.mods})`, "longshot mod new makes it");
  check(!!w.running?.alive, "a running game with the control bridge", "longshot mod run");
  say(`${w.tools.node ? "ok     " : "note   "} Node (for shaders and sites port)${w.tools.node ? "" : ": not needed to run or test a mod"}`);
  say(`${w.tools.tsc ? "ok     " : "note   "} tsc (type checks)${w.tools.tsc ? "" : ": optional; LONGSHOT_TSC or the mod's own TypeScript"}`);
  say(`${w.tools.git ? "ok     " : "note   "} git (keep the mod under version control)`);
  return bad ? 1 : 0;
}

const ID_PART = /^[a-z0-9][a-z0-9._-]{0,63}$/;
function fill(text, vars) { return text.replace(/\{\{(\w+)\}\}/g, (m, k) => (k in vars ? vars[k] : m)); }
function copyTemplate(from, to, vars) {
  fs.mkdirSync(to, { recursive: true });
  for (const e of fs.readdirSync(from, { withFileTypes: true })) {
    const src = path.join(from, e.name);
    const name = e.name === "gitignore.tmpl" ? ".gitignore" : e.name;
    if (e.isDirectory()) copyTemplate(src, path.join(to, name), vars);
    else fs.writeFileSync(path.join(to, name), fill(fs.readFileSync(src, "utf8"), vars));
  }
}

function cmdNew(rest) {
  const o = parse(rest, ["--json"], ["--game", "--owner", "--title", "--mod"]);
  if (o._.length !== 1) throw new UsageError("new: one name (a-z, 0-9, . _ -), as in longshot mod new heart-log");
  const name = o._[0], owner = o["--owner"] ?? "local";
  if (!ID_PART.test(name)) throw new UsageError(`new: "${name}" is not a mod's name (a-z, 0-9, . _ -, at most 64)`);
  if (!ID_PART.test(owner) || owner === "system" || owner === "longshot")
    throw new UsageError(`new: "${owner}" is not an owner a mod may have (a-z, 0-9, . _ -; not system or longshot)`);
  const g = needGame(o), sdk = sdkOf(g.folder, process.env);
  if (!sdk) throw new UsageError("new: this game has no SDK (sdk/): build it again with a Longshot that ships one");
  const dir = path.join(g.folder, "mods", owner, name);
  if (fs.existsSync(dir)) {
    warn(`longshot mod new: ${dir} is there already: nothing was written`);
    return 1;
  }
  const stamp = readStamp(g.folder);
  const api = stamp.mods_api || sdk.json?.api || "0.1";
  const title = o["--title"] ?? name.split(/[-._]/).filter(Boolean).map((w) => w[0].toUpperCase() + w.slice(1)).join(" ");
  copyTemplate(path.join(sdk.templates, "new-mod"), dir, { id: `${owner}/${name}`, name, owner, title, api });
  for (const [from, to] of sdk.types) {
    const dest = path.join(dir, ".longshot", "types", to);
    fs.mkdirSync(path.dirname(dest), { recursive: true });
    fs.copyFileSync(from, dest);
  }
  const build = launcherBuilds(process.env).find((b) => path.resolve(b.folder) === path.resolve(g.folder));
  fs.writeFileSync(path.join(dir, ".longshot-mod.json"), JSON.stringify({ game: g.folder, build: build?.id ?? null,
    version: stamp.version ?? null }, null, 2) + "\n");
  const files = [];
  const walk = (d, rel) => {
    for (const e of fs.readdirSync(d, { withFileTypes: true })) {
      const r = rel ? `${rel}/${e.name}` : e.name;
      if (e.isDirectory()) walk(path.join(d, e.name), r);
      else files.push(r);
    }
  };
  walk(dir, "");
  if (o["--json"]) return json({ id: `${owner}/${name}`, dir, files: files.sort() }), 0;
  say(`made ${owner}/${name} in ${dir}:`);
  for (const f of files.sort()) say(`  ${f}`);
  say("next: longshot mod run (the game asks the player to turn the new mod on and accept its code: they answer it in "
    + "the game), then change src/main.ts; AGENTS.md has the loop");
  return 0;
}

/** The player's saves folder under their user folder (save/, or user/save/ for a newer Linux game), relative */
function savesIn(user) {
  for (const rel of ["save", path.join("user", "save")])
    if (fs.existsSync(path.join(user, rel))) return rel;
  return null;
}

function newestSaveTree(src) {   // (the user ids' folders of save/: the one written last, with its files)
  let best = null, when = -1;
  for (const e of fs.readdirSync(src, { withFileTypes: true })) {
    if (!e.isDirectory()) continue;
    let newest = 0;
    const walk = (d) => {
      for (const f of fs.readdirSync(d, { withFileTypes: true })) {
        const p = path.join(d, f.name);
        if (f.isDirectory()) walk(p);
        else newest = Math.max(newest, fs.statSync(p).mtimeMs);
      }
    };
    walk(path.join(src, e.name));
    if (newest > when) best = e.name, when = newest;
  }
  return best;
}

function seedDevUser(game, dev) {
  if (fs.existsSync(dev.user)) return "kept";
  fs.mkdirSync(dev.user, { recursive: true });
  const player = playerUser(game, process.env).folder, rel = savesIn(player);
  if (!rel) return "empty: the player has no save yet";
  const newest = newestSaveTree(path.join(player, rel));
  if (newest) fs.cpSync(path.join(player, rel, newest), path.join(dev.user, rel, newest), { recursive: true });
  for (const f of ["longshot_options.ini", "mouse_sens.txt"])   // (the player's settings, so the game looks and plays as theirs)
    if (fs.existsSync(path.join(player, f))) fs.copyFileSync(path.join(player, f), path.join(dev.user, f));
  return `a copy of ${path.join(player, rel, newest ?? "")}`;
}

async function bridgeOf(g, quiet) {
  const c = controlOf(g.folder, host.pidAlive);
  const socket = c?.alive ? c.socket : devSocket(g.folder, process.env).path;
  try {
    return await connectBridge(socket);
  } catch (e) {
    if (!quiet) warn(`longshot mod: no running game answers (${e.message}): longshot mod run starts one`);
    return null;
  }
}

async function cmdRun(rest) {
  const o = parse(rest, ["--no-seed", "--eval", "--json"], ["--game", "--wait", "--mod"]);
  const g = needGame(o), exe = exeOf(g.folder);
  if (!fs.existsSync(exe)) {
    warn(`longshot mod run: no game at ${exe}: build it with the Longshot Launcher`);
    return 1;
  }
  const running = controlOf(g.folder, host.pidAlive);
  if (running?.alive) {
    warn(`longshot mod run: the game runs already (pid ${running.pid}, ${running.socket}): longshot mod stop first, or `
      + "longshot mod attach");
    return 1;
  }
  const dev = devProfile(g.folder), sock = devSocket(g.folder, process.env);
  fs.mkdirSync(dev.dir, { recursive: true });
  if (!fs.existsSync(dev.list)) fs.writeFileSync(dev.list, '{\n  "mods": []\n}\n');
  const seeded = o["--no-seed"] ? (fs.mkdirSync(dev.user, { recursive: true }), "not seeded (--no-seed)") : seedDevUser(g.folder, dev);
  if (sock.dir) fs.mkdirSync(sock.dir, { recursive: true });
  if (sock.dir && fs.existsSync(sock.path)) fs.rmSync(sock.path, { force: true });   // (a socket a killed run left)
  // (the launcher's start: launch.json's switches when the launcher wrote it, then the dev run's own)
  const launch = readJson(path.join(g.folder, "launch.json"));
  const env = { ...process.env, ...(launch?.env && typeof launch.env === "object" ? launch.env : {}) };
  for (const k of Object.keys(env)) if (k.startsWith("HOS_CONTROL")) delete env[k];
  Object.assign(env, { HOS_CONTROL: sock.path, HOS_SANDBOX: "1", LONGSHOT_PROFILE: dev.dir,
    LONGSHOT_DEV_MODS: devMods(g.folder).join(path.delimiter) },
    o["--eval"] ? { HOS_CONTROL_EVAL: "1" } : {});
  const args = ["--user", dev.user, "--mod-dev"];
  fs.mkdirSync(path.join(g.folder, "logs"), { recursive: true });
  const stale = path.join(g.folder, "logs", "control.json");
  if (fs.existsSync(stale)) fs.rmSync(stale, { force: true });
  const out = path.join(g.folder, "logs", "mod-run.txt");
  let pid;
  try {
    pid = host.spawnDetached(exe, args, { cwd: g.folder, env, log: out });
  } catch (e) {
    warn(`longshot mod run: ${exe} did not start: ${e.message}`);
    return 1;
  }
  const wait = Number(o["--wait"] ?? 120) * 1000, until = Date.now() + wait;
  let status = null;
  while (Date.now() < until) {
    await host.sleep(500);
    const b = await bridgeOf(g, true);
    if (b) {
      try {
        status = await b.request("status");
      } finally {
        b.close();
      }
      break;
    }
  }
  const result = { pid: status?.pid ?? pid, socket: sock.path, dev: status?.dev ?? null, eval: status?.eval ?? null,
    list: dev.list, trust: dev.trust,
    user: dev.user, seeded, output: out, answering: !!status };
  if (o["--json"]) json(result);
  else if (status) {
    say(`the game runs: pid ${result.pid}, control bridge ${sock.path}, ${status.dev ? "dev mode" : "not dev mode (an older game?)"}`
      + `${status.eval ? ", eval on" : ""}`);
    say(`  Dev profile: ${dev.dir} (user folder: ${seeded})`);
    say("  a new or changed mod's code, and a new permission, wait for the player's yes in the game: they answer it "
      + "with their own keys or controller");
  } else {
    warn(`longshot mod run: the game started (pid ${pid}) but its control bridge did not answer in ${wait / 1000} s: `
      + `see ${out} and ${path.join(g.folder, "logs", "longshot_log.txt")}`);
  }
  return status ? 0 : 1;
}

async function withBridge(o, fn) {
  const g = needGame(o), b = await bridgeOf(g, false);
  if (!b) return 1;
  try {
    return await fn(b, g);
  } catch (e) {
    warn(`longshot mod: ${e.message}`);
    return 1;
  } finally {
    b.close();
  }
}

function cmdAttach(rest) {
  const o = parse(rest, ["--json"], ["--game", "--mod"]);
  return withBridge(o, async (b, g) => {
    const s = await b.request("status");
    const c = controlOf(g.folder, host.pidAlive);
    const r = { pid: s.pid, socket: c?.socket ?? devSocket(g.folder, process.env).path, dev: s.dev, state: s.state,
      capabilities: s.capabilities ?? [] };
    if (o["--json"]) json(r);
    else say(`attached: pid ${r.pid}, ${r.socket}, ${r.state}${r.dev ? ", dev mode" : ""}`);
    return 0;
  });
}

function cmdStatus(rest) {
  const o = parse(rest, ["--json"], ["--game", "--mod"]);
  return withBridge(o, async (b) => {
    const s = await b.request("status");
    const m = (s.capabilities ?? []).includes("mods") ? await b.request("mods").catch(() => null) : null;
    if (o["--json"]) return json({ status: s, mods: m?.mods ?? null, prompt: m?.prompt ?? null }), 0;
    say(`game: pid ${s.pid}, ${s.state}, ${s.fps} fps, ${s.version}${s.dev ? ", dev mode" : ""}`);
    if (!m) say("mods: this game's control bridge does not list them");
    else for (const x of m.mods) {
      say(`  ${x.id.padEnd(32)} ${x.state}${x.faults ? `, ${x.faults} faults` : ""}${x.why ? `: ${x.why}` : ""}`
        + `${x.lastFault ? `\n    last fault: ${x.lastFault}` : ""}`);
    }
    if (m?.prompt) say(`waiting: the player's answer to ${m.prompt.mod}'s question (${m.prompt.kind}), in the game`);
    return 0;
  });
}

function modId(o) {
  if (o._[0]) return o._[0];
  const dir = o["--mod"] ?? ".";
  const m = readJson(path.join(dir, "mod.json"));
  if (typeof m?.id === "string") return m.id;
  throw new UsageError(`no mod's id: give one (owner/name), or run this in a mod's folder (no mod.json in ${path.resolve(dir)})`);
}

function cmdReload(rest) {
  const o = parse(rest, [], ["--game", "--mod"]);
  const id = modId(o);
  return withBridge(o, async (b) => {
    await b.request("mod_reload", { mod: id });
    say(`${id}: reload asked for (the game makes it at its next frame; longshot mod log shows it)`);
    return 0;
  });
}

function cmdLog(rest) {
  const o = parse(rest, ["--follow"], ["--game", "--mod", "--lines"]);
  const id = modId(o), lines = Number(o["--lines"] ?? 50);
  if (!Number.isInteger(lines) || lines < 0) throw new UsageError("--lines: a whole number");
  return withBridge(o, async (b) => {
    const show = (l) => say(`${String(l.frame).padStart(7)} ${l.level.padEnd(5)} ${l.text}`);
    if (o["--follow"]) await b.request("subscribe", { events: ["mod_log"], mod: id });
    const r = await b.request("mod_logs", { mod: id, lines });
    for (const l of r.lines) show(l);
    if (!o["--follow"]) return 0;
    for (;;) {
      const e = await b.event(1000);
      if (e === undefined) {
        say("(the game closed)");
        return 0;
      }
      if (e?.event === "mod_log") show(e);
      else if (e?.event === "mod_log_dropped") say(`(${e.lines} lines dropped)`);
    }
  });
}

/** A number option, whole and at least lo, or the default */
function numberOpt(o, key, dflt, lo = 0) {
  if (o[key] === undefined) return dflt;
  const n = Number(o[key]);
  if (!Number.isFinite(n) || n < lo) throw new UsageError(`${key}: a number, at least ${lo}`);
  return n;
}

function cmdRestart(rest) {
  const o = parse(rest, ["--manifest", "--json"], ["--game", "--mod", "--timeout"]);
  const id = modId(o), timeout = numberOpt(o, "--timeout", 30, 1);
  return withBridge(o, async (b) => {
    await needCommand(b, "mod_restart");
    const r = await b.request("mod_restart", { mod: id, timeout, ...(o["--manifest"] ? { manifest: true } : {}) },
      (timeout + 5) * 1000);
    if (o["--json"]) return json(r), 0;
    if (r.relaunching) say(`${id}: the game starts again, to read mod.json (longshot mod status shows it once it answers)`);
    else if (r.state === "waiting") say(`${id}: started again; it waits for the player's answer to its permissions, in the game`);
    else say(`${id}: started again from its entry: it runs`);
    return 0;
  });
}

function cmdEval(rest) {
  const o = parse(rest, ["--json"], ["--game", "--mod", "--id", "-f", "--timeout"]);
  const timeout = numberOpt(o, "--timeout", 30, 1);
  const code = o["-f"] !== undefined ? fs.readFileSync(o["-f"], "utf8") : o._.join(" ");
  if (!code.trim()) throw new UsageError('eval: the code (export default 1 + 1), or -f FILE');
  if (o["-f"] !== undefined && o._.length) throw new UsageError("eval: the code or -f FILE, not both");
  const id = o["--id"] ?? modId({ _: [], "--mod": o["--mod"] });
  return withBridge(o, async (b) => {
    await needCommand(b, "mod_eval");
    const r = await b.request("mod_eval", { mod: id, code, timeout }, (timeout + 5) * 1000);
    if (o["--json"]) return json(r), r.error ? 1 : 0;
    for (const l of r.lines ?? []) warn(`log ${String(l.level).padEnd(5)} ${l.text}`);
    if (r.linesCut) warn(`log (${r.linesCut} more lines not kept)`);
    if (r.error) {
      warn(`error: ${r.error.message}`);
      if (r.error.stack) warn(r.error.stack.replace(/^/gm, "  "));
      return 1;
    }
    say(JSON.stringify(r.value, null, 2));
    return 0;
  });
}

function cmdShot(rest) {
  const o = parse(rest, ["--json"], ["--game", "--mod", "--timeout"]);
  if (o._.length > 1) throw new UsageError("shot: one path at most");
  const timeout = numberOpt(o, "--timeout", 30, 1);
  const file = o._[0] ? path.resolve(o._[0]) : undefined;
  return withBridge(o, async (b) => {
    const r = await b.request("shot", { ...(file ? { path: file } : {}), timeout }, (timeout + 5) * 1000);
    if (o["--json"]) return json(r), 0;
    say(`${r.path}${r.width ? ` (${r.width}x${r.height})` : ""}, present ${r.present}`);
    return 0;
  });
}

/** press, stick and sequence: queued inputs, the reply once they are over */
async function inputs(o, cmd, args, frames) {
  return withBridge(o, async (b) => {
    const r = await b.request(cmd, args, (30 + frames / 10 + 5) * 1000);
    if (o["--json"]) return json(r), 0;
    say(`${cmd}: frames ${r.start} to ${r.end}`);
    return 0;
  });
}

function cmdPress(rest) {
  const o = parse(rest, ["--exclusive", "--json"], ["--game", "--mod", "--frames"]);
  if (o._.length !== 1) throw new UsageError('press: the buttons, as "A" or "A+B" (A B X Y L R ZL ZR PLUS MINUS LS RS UP '
    + "DOWN LEFT RIGHT, LUP LDOWN LLEFT LRIGHT, RUP ...)");
  const frames = numberOpt(o, "--frames", 8, 1);
  return inputs(o, "press", { buttons: o._[0], frames, ...(o["--exclusive"] ? { exclusive: true } : {}) }, frames);
}

function cmdStick(rest) {
  const o = parse(rest, ["--exclusive", "--json"], ["--game", "--mod", "--frames"]);
  const [which, x, y] = o._;
  if (o._.length !== 3 || !/^[LRlr]$/.test(which) || !Number.isFinite(Number(x)) || !Number.isFinite(Number(y)))
    throw new UsageError("stick: L or R, then x and y from -1 to 1 (stick L 0 1: forward)");
  const frames = numberOpt(o, "--frames", 8, 1);
  return inputs(o, "stick", { stick: which.toUpperCase(), x: Number(x), y: Number(y), frames,
    ...(o["--exclusive"] ? { exclusive: true } : {}) }, frames);
}

function cmdSequence(rest) {
  const o = parse(rest, ["--exclusive", "--json"], ["--game", "--mod", "--units"]);
  if (o._.length !== 1) throw new UsageError("sequence: a file of steps (JSON) or of HOS_INPUT_SCRIPT's text");
  const text = fs.readFileSync(o._[0], "utf8");
  let args;
  try {
    const v = JSON.parse(text);
    args = { steps: Array.isArray(v) ? v : v?.steps };
    if (!Array.isArray(args.steps)) throw new UsageError('sequence: JSON is a list of steps, or {"steps": [...]}');
  } catch (e) {
    if (e instanceof UsageError) throw e;
    args = { script: text.trim() };
  }
  if (o["--units"] !== undefined) args.units = o["--units"];
  if (o["--exclusive"]) args.exclusive = true;
  const frames = (args.steps ?? []).reduce((n, st) => Math.max(n, (st.at ?? 0) + (st.frames ?? 8)), 600);
  return inputs(o, "sequence", args, frames);
}

function cmdTeleport(rest) {
  const o = parse(rest, ["--json"], ["--game", "--mod", "--timeout"]);
  if (o._.length > 1) throw new UsageError("teleport: one destination (its index or a map), or none to list them");
  const timeout = numberOpt(o, "--timeout", 10, 1);
  const to = o._[0];
  return withBridge(o, async (b) => {
    const args = to === undefined ? {} : { to: /^\d+$/.test(to) ? Number(to) : to, timeout };
    const r = await b.request("teleport", args, (timeout + 5) * 1000);
    if (o["--json"]) return json(r), 0;
    if (r.destinations) {
      for (const d of r.destinations) say(`${String(d.index).padStart(3)}  ${d.child ?? "-"}  ${d.adult ?? "-"}`);
      return 0;
    }
    say(`teleport: ${r.sent === false ? "not sent" : "sent"}${r.map ? ` to ${r.map}` : ""}`);
    return 0;
  });
}

const STATES = ["boot", "intro", "menu", "loading", "play"];
function cmdWait(rest) {
  const o = parse(rest, ["--json"], ["--game", "--mod", "--timeout"]);
  const [what, arg] = o._;
  const timeout = numberOpt(o, "--timeout", 60, 0);
  let args;
  if (STATES.includes(what)) args = { event: "state", state: what };
  else if (["in_play", "loading_start", "loading_end", "change"].includes(what)) args = { event: what };
  else if (what === "map") args = { event: "map", ...(arg ? { map: arg } : {}) };
  else if (what === "frames" && Number.isInteger(Number(arg))) args = { event: "present", frames: Number(arg) };
  else throw new UsageError(`wait: a state (${STATES.join(", ")}) or an event (in_play, loading_start, loading_end, `
    + "change, map [NAME], frames N)");
  return withBridge(o, async (b) => {
    const r = await b.request("wait", { ...args, timeout }, (timeout + 5) * 1000);
    if (o["--json"]) return json(r), 0;
    say(`${what}: at frame ${r.frame}`);
    return 0;
  });
}

function cmdRaw(rest) {
  const o = parse(rest, [], ["--game", "--mod", "--timeout"]);
  if (o._.length !== 1) throw new UsageError("raw: one request, as JSON ('{\"cmd\": \"status\"}')");
  let req;
  try {
    req = JSON.parse(o._[0]);
  } catch (e) {
    throw new UsageError(`raw: not JSON: ${e.message}`);
  }
  if (!req || typeof req !== "object" || typeof req.cmd !== "string") throw new UsageError('raw: an object with "cmd"');
  const { cmd, id: _id, ...args } = req;
  const timeout = numberOpt(o, "--timeout", typeof args.timeout === "number" ? args.timeout + 5 : 60, 1);
  const g = needGame(o);
  return (async () => {
    const b = await bridgeOf(g, false);
    if (!b) return 1;
    try {
      json(await b.request(cmd, args, timeout * 1000));
      return 0;
    } catch (e) {
      json({ ok: false, error: e.code ?? "client", message: e.message });
      return 1;
    } finally {
      b.close();
    }
  })();
}

const RISK = new Map(schema.permissions.map((p) => [p.name, p]));
/** A permission allow may grant: the schema's, not of the unsafe tier and not a system mod's (net:<origin> is) */
function safePermission(p) {
  const info = RISK.get(p) ?? (p.startsWith("net:") && p !== "net:*" ? RISK.get("net:<origin>") : null);
  return !!info && info.risk !== "unsafe" && !info.system;
}

async function cmdAllow(rest) {
  const o = parse(rest, [], ["--game", "--mod"]);
  if (o._.length > 1) throw new UsageError("allow: one mod's id");
  const id = modId(o);
  const g = needGame(o), dev = devProfile(g.folder);
  if (!host.isTTY(0) || !host.isTTY(1)) {
    warn("longshot mod allow: refused: it asks a person at a terminal to type the mod's id back, and this is no terminal "
      + "(a coding agent's tool, a pipe). Nothing was written. Run it yourself in a terminal, or answer the game's own "
      + "question when it starts the mod");
    return 1;
  }
  const running = controlOf(g.folder, host.pidAlive);
  const answers = running?.alive ? true : await bridgeOf(g, true).then((b) => (b ? (b.close(), true) : false));
  if (answers) {
    warn("longshot mod allow: refused: the game runs (it writes its mods list itself): close it first (longshot mod stop). "
      + "Nothing was written");
    return 1;
  }
  const here = path.resolve(o["--mod"] ?? ".");
  const dir = readJson(path.join(here, "mod.json"))?.id === id ? here : path.join(g.folder, "mods", ...id.split("/"));
  const m = readJson(path.join(dir, "mod.json"));
  if (!m || m.id !== id) {
    warn(`longshot mod allow: no mod ${id} in ${path.join(g.folder, "mods")} (no mod.json with that id in ${dir}): nothing was written`);
    return 1;
  }
  const asked = [...(Array.isArray(m.permissions) ? m.permissions : []), ...(Array.isArray(m.optionalPermissions) ? m.optionalPermissions : [])]
    .filter((p) => typeof p === "string");
  const safe = [...new Set(asked.filter(safePermission))], left = [...new Set(asked.filter((p) => !safePermission(p)))];
  say(`allow ${id} in the Dev profile's list (${dev.list}): on, granted ${safe.length ? safe.join(", ") : "nothing (it asks for none)"}.`);
  if (left.length)
    say(`Not granted here: ${left.join(", ")} (of the unsafe tier, a system mod's or unknown): the game asks for those itself, `
      + "and the player's answer is kept in the trust file, which this never writes.");
  say("This lets the mod's code run in the Dev profile's games without the game's question. Type its id to allow it:");
  process.stdout.write("> ");
  const typed = host.readLine();
  if (typed === null || typed.trim() !== id) {
    warn("longshot mod allow: that is not the mod's id: nothing was written");
    return 1;
  }
  const list = fs.existsSync(dev.list) ? readJson(dev.list) : { mods: [] };
  if (!list || typeof list !== "object" || !Array.isArray(list.mods)) {
    warn(`longshot mod allow: ${dev.list} is not a mods list: nothing was written`);
    return 1;
  }
  let entry = list.mods.find((e) => e && e.id === id);
  if (!entry) list.mods.push(entry = { id });
  entry.on = true;
  const had = Array.isArray(entry.granted) ? entry.granted.filter((p) => typeof p === "string" && safePermission(p)) : [];
  entry.granted = [...new Set([...had, ...safe])];
  delete entry.accepted;   // (a code mod's acceptance is the trust file's alone; one here counts for nothing anyway)
  fs.mkdirSync(dev.dir, { recursive: true });
  fs.writeFileSync(dev.list, JSON.stringify(list, null, 2) + "\n");
  say(`${id}: on in ${dev.list}, granted ${entry.granted.join(", ") || "nothing"}; the trust file is untouched`);
  return 0;
}

function cmdStop(rest) {
  const o = parse(rest, [], ["--game", "--mod"]);
  return withBridge(o, async (b) => {
    await b.request("quit");
    say("the game closes");
    return 0;
  });
}

function cmdData(rest) {
  const o = parse(rest, ["--json"], ["--out", "--lists", "--language", "--game"]);
  if (o._.length)
    throw new UsageError(`data takes no argument (${o._[0]}): its options are --json, --out FILE, --lists `
      + `${DATA_LISTS.join(",")} and --language CODE`);
  const g = needGame(o);
  try {
    return dataCommand({ json: !!o["--json"], out: o["--out"], lists: o["--lists"], language: o["--language"] }, g,
      { say, version: readStamp(g.folder).version ?? host.version() ?? null });
  } catch (e) {   // (its last line says why: the launcher shows it)
    warn(`longshot mod data: ${e instanceof DataError ? e.message : e?.message ?? e}`);
    return e instanceof DataError ? e.code : 1;
  }
}

// longshot mod format: the mod's JavaScript and TypeScript formatted by the game's own formatter (game/crates/mod-format:
// oxc's, the engine of oxfmt), so formatting needs no Node. In Node (a checkout, LONGSHOT_MOD_NODE=1) there is none.
function cmdFormat(rest) {
  const o = parse(rest, ["--check"], []);
  if (o._.length > 1)
    throw new UsageError(`format takes one folder, not ${o._.length}`);
  if (typeof host.format !== "function") {
    warn("longshot mod format: the formatter is the game's own: run it with the game's longshot mod format (longshot-mod "
      + "format forwards to it)");
    return 77;
  }
  return host.format(path.resolve(o._[0] ?? "."), !!o["--check"]);
}

const OWN = { format: cmdFormat, where: cmdWhere, doctor: cmdDoctor, new: cmdNew, run: cmdRun, attach: cmdAttach, status: cmdStatus,
  reload: cmdReload, restart: cmdRestart, log: cmdLog, eval: cmdEval, shot: cmdShot, press: cmdPress, stick: cmdStick,
  sequence: cmdSequence, teleport: cmdTeleport, wait: cmdWait, raw: cmdRaw, allow: cmdAllow, stop: cmdStop, data: cmdData };
/** The commands that need the game (where, doctor, new, run...) */
export const GAME_COMMANDS = Object.keys(OWN);
const COMMANDS = { ...OWN, ...MOD_COMMANDS };
/** Every command this file answers (the npm package forwards them all to the game) */
export const COMMAND_NAMES = Object.keys(COMMANDS);

export async function main(argv) {
  const [command, ...rest] = argv;
  if (!command || command === "help" || command === "--help" || command === "-h") {
    say(USAGE);
    return command ? 0 : 2;
  }
  const fn = COMMANDS[command];
  if (!fn) {
    warn(`longshot mod: ${command} is not a command (${COMMAND_NAMES.join(", ")})\n\n` + USAGE);
    return 2;
  }
  // (under the game: the command confined to the folders it needs, before any of the mod's code runs: lib/fence.js)
  confineCommand(command, rest);
  try {
    return await fn(rest);
  } catch (e) {
    if (e instanceof UsageError) {
      warn(`longshot mod ${command}: ${e.message.replace(new RegExp(`^${command}: `), "")}`);
      return 2;
    }
    if (e?.name === "NoCompilerError") {
      warn(`longshot mod ${command}: ${e.message}`);
      return 77;
    }
    throw e;
  }
}

// (run directly by Node in a checkout: node lib/game-cli.js <command> ...)
if (!host.inGame && process.argv[1] && path.resolve(process.argv[1]) === fileURLToPath(import.meta.url))
  main(process.argv.slice(2)).then((code) => process.exit(code));
