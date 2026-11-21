// `longshot mod <command>`: the game's own commands for mod authors (docs/modding/tools.md). The game exe runs this file
// in QuickJS-ng (host/modtool/: <game>/sdk/tools/lib/game-cli.js), and the npm package's longshot-mod forwards these
// commands to it (bin/longshot-mod.js); in a checkout (or with LONGSHOT_MOD_NODE=1) Node runs it directly. Only node:*
// modules of the game's listed subset (host/modtool/shim.js) and host.js are imported, here and by what it imports.
//
// Those that need the game, here; those that work on a mod's folder (check, lint, pack, types, dev, test --game, add,
// publish, anim, skeleton), lib/mod-commands.js's.
//
//   where [--json]       the game folder, its version, mods, saves, logs, SDK, Dev profile and the running game
//   doctor               the same as checks, each with what to do
//   new <name>           a mod in mods/<owner>/<name>/ from the SDK's template (--owner, --title, --json)
//   run                  the game in its Dev profile, dev mode, the control bridge on a private socket, the sandbox on
//   attach               the game `run` started: is it there, which socket (--json)
//   status [--json]      the running game and its mods, and a permission prompt that waits
//   reload [id]          a folder mod loaded again (default: the mod of the folder here)
//   log [id] [--follow] [--lines N]   a mod's last lines, then the new ones
//   stop                 the running game closed
import fs from "node:fs";
import path from "node:path";
import { fileURLToPath } from "node:url";
import host from "./host.js";
import { connectBridge } from "./control-client.js";
import { MOD_COMMANDS, USAGE as MOD_USAGE, UsageError } from "./mod-commands.js";
import { controlOf, devProfile, devSocket, exeOf, findGame, isGameFolder, launcherBuilds, launcherHome, onPath, playerUser,
  readJson, readStamp, sdkOf } from "./game-find.js";

const USAGE = `usage: longshot mod <command> [options]

  where [--json]                    Where the game, its mods, saves, logs, SDK and the running game are.
  doctor                            What is there and what is missing, each with what to do.
  new <name> [--owner NAME] [--title TEXT] [--json]
                                    A new mod in the game's mods/<owner>/<name>/ (owner: local unless given):
                                    mod.json, src/main.ts, a test, tsconfig.json with the SDK's types in .longshot/,
                                    AGENTS.md (and CLAUDE.md) for a coding agent, a README.
  run [--no-seed] [--wait SECONDS] [--json]
                                    Start the game in its Dev profile: its own mods list and trust file (dev/), a
                                    user folder of its own (dev/user/) seeded with a copy of the player's newest save,
                                    dev mode, the sandbox on and the control bridge on a private socket. The player's
                                    own list and saves are left as they are. Waits until the game answers.
  attach [--json]                   Whether the game run started is there, and its socket.
  status [--json]                   The running game and its mods (state, faults), and a permission prompt that waits.
  reload [id] [--mod DIR]           Load a folder mod again (the game does it by itself when a file changes).
  log [id] [--mod DIR] [--lines N] [--follow]
                                    A mod's last lines (its log, its faults), then with --follow the new ones as they
                                    come, until the game closes.
  stop                              Close the running game.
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
  line("docs", w.sdk && path.join(w.sdk.docs, "modding"));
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
  say(`${w.tools.node ? "ok     " : "note   "} Node (for longshot-mod test, the fake game)${w.tools.node ? "" : ": not needed to run a mod"}`);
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
  const o = parse(rest, ["--no-seed", "--json"], ["--game", "--wait", "--mod"]);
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
  Object.assign(env, { HOS_CONTROL: sock.path, HOS_SANDBOX: "1", HOS_MODS_LIST: dev.list });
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
  const result = { pid: status?.pid ?? pid, socket: sock.path, dev: status?.dev ?? null, list: dev.list, trust: dev.trust,
    user: dev.user, seeded, output: out, answering: !!status };
  if (o["--json"]) json(result);
  else if (status) {
    say(`the game runs: pid ${result.pid}, control bridge ${sock.path}, ${status.dev ? "dev mode" : "not dev mode (an older game?)"}`);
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

function cmdStop(rest) {
  const o = parse(rest, [], ["--game", "--mod"]);
  return withBridge(o, async (b) => {
    await b.request("quit");
    say("the game closes");
    return 0;
  });
}

const OWN = { where: cmdWhere, doctor: cmdDoctor, new: cmdNew, run: cmdRun, attach: cmdAttach, status: cmdStatus,
  reload: cmdReload, log: cmdLog, stop: cmdStop };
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
