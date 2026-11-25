// Finding the game, and where everything of it is (docs/modding/tools.md, `longshot mod where`). Plain fs and path, so
// the same code runs under the game exe (QuickJS, host/modtool/) and in Node (the npm package's game discovery).
import fs from "node:fs";
import os from "node:os";
import path from "node:path";
import crypto from "node:crypto";
import { fileURLToPath } from "node:url";

/** this module's own file (import.meta.url is a file: URL in Node and under the game exe; a path in an older game) */
const HERE = import.meta.url.startsWith("file:") ? fileURLToPath(import.meta.url) : import.meta.url;

const win = process.platform === "win32";

export function readJson(file) {
  try {
    return JSON.parse(fs.readFileSync(file, "utf8"));
  } catch {
    return null;
  }
}

/** longshot_version.txt's key=value lines, {} when there is none */
export function readStamp(folder) {
  const out = {};
  let text = "";
  try {
    text = fs.readFileSync(path.join(folder, "longshot_version.txt"), "utf8");
  } catch {
    return out;
  }
  for (const line of text.split(/\r?\n/)) {
    const at = line.indexOf("=");
    if (at > 0) out[line.slice(0, at)] = line.slice(at + 1);
  }
  return out;
}

export function isGameFolder(folder) {
  return !!folder && (fs.existsSync(path.join(folder, "image.bin")) || fs.existsSync(path.join(folder, "longshot_version.txt")));
}

/** The game a folder plays, as the launcher picks it (Core/GameFolder.cs ExePath): the exe beside its renderer, else
    bin/'s */
export function exeOf(folder) {
  const exe = win ? "longshot.exe" : "longshot", renderer = win ? "longshot_vk.dll" : "longshot_vk.so";
  return fs.existsSync(path.join(folder, exe)) && fs.existsSync(path.join(folder, renderer))
    ? path.join(folder, exe) : path.join(folder, "bin", exe);
}

/** The launcher's home (Core/LauncherHome.cs Resolve) */
export function launcherHome(env = process.env) {
  if (env.LONGSHOT_LAUNCHER_HOME) return env.LONGSHOT_LAUNCHER_HOME;
  if (win) return path.join(env.LOCALAPPDATA || path.join(os.homedir(), "AppData", "Local"), "LongshotLauncher");
  return path.join(env.XDG_DATA_HOME || path.join(os.homedir(), ".local", "share"), "longshot", "launcher");
}

/** The launcher's builds (builds.json): [{id, name, folder, version, default}] */
export function launcherBuilds(env = process.env) {
  const j = readJson(path.join(launcherHome(env), "builds.json"));
  const list = Array.isArray(j?.builds) ? j.builds : [];
  return list.filter((b) => b && typeof b.folder === "string" && b.folder)
    .map((b) => ({ id: b.id ?? "", name: b.name ?? "", folder: b.folder, version: b.version ?? null, default: !!b.default }));
}

/** The folder above dir (dir too) that holds file, or null */
function upFrom(dir, test) {
  for (let at = path.resolve(dir); ; at = path.dirname(at)) {
    if (test(at)) return at;
    if (path.dirname(at) === at) return null;
  }
}

let pinned;   // (pinGame's: undefined until a command is confined)

/** The game findGame gives from now on (null: none), whatever it is asked: lib/fence.js pins the one it found when it
    confines a command, as finding it again would read folders above the mod's, which the command may not */
export function pinGame(found) {
  pinned = found ?? null;
}

/** The game: {folder, how} or null. In this order: --game, LONGSHOT_GAME, the game the mod's folder is inside, the
    mod's .longshot-mod.json (its game, or its launcher build found again by id when the launcher moved the folder),
    the launcher's default build, a game in ~/Games/Longshot (or the one pinGame pinned, after --game) */
export function findGame({ game, modDir = ".", env = process.env } = {}) {
  if (game) return { folder: path.resolve(game), how: "--game" };
  if (pinned !== undefined) return pinned;
  if (env.LONGSHOT_GAME) return { folder: path.resolve(env.LONGSHOT_GAME), how: "LONGSHOT_GAME" };
  const inside = upFrom(modDir, (at) => path.basename(path.dirname(path.dirname(at))) === "mods"
    && isGameFolder(path.dirname(path.dirname(path.dirname(at)))));
  if (inside) return { folder: path.dirname(path.dirname(path.dirname(inside))), how: "the mod is in its mods folder" };
  const marker = upFrom(modDir, (at) => fs.existsSync(path.join(at, ".longshot-mod.json")));
  if (marker) {
    const m = readJson(path.join(marker, ".longshot-mod.json")) ?? {};
    if (typeof m.game === "string" && isGameFolder(m.game)) return { folder: m.game, how: ".longshot-mod.json" };
    const again = m.build ? launcherBuilds(env).find((b) => b.id === m.build) : null;
    if (again && isGameFolder(again.folder)) return { folder: again.folder, how: ".longshot-mod.json's launcher build" };
  }
  const builds = launcherBuilds(env);
  const chosen = builds.find((b) => b.default) ?? (builds.length === 1 ? builds[0] : null);
  if (chosen && isGameFolder(chosen.folder)) return { folder: chosen.folder, how: "the launcher's default build" };
  const games = path.join(os.homedir(), "Games", "Longshot");
  try {
    for (const name of fs.readdirSync(games).sort()) {
      const f = path.join(games, name);
      if (isGameFolder(f)) return { folder: f, how: "~/Games/Longshot" };
    }
  } catch {
    // (none there)
  }
  return null;
}

/** The SDK the game ships (<game>/sdk/), or a checkout's assets/modding/ laid out as one (LONGSHOT_SDK, or these tools' own
    checkout): {dir, templates, types: [[from, to]], docs (the modding docs' folder), examples, checkout} */
export function sdkOf(gameFolder, env = process.env) {
  const shipped = env.LONGSHOT_SDK || (gameFolder ? path.join(gameFolder, "sdk") : null);
  if (shipped && fs.existsSync(path.join(shipped, "sdk.json"))) {
    const t = path.join(shipped, "types");
    return { dir: shipped, json: readJson(path.join(shipped, "sdk.json")), templates: path.join(shipped, "templates"),
      types: [[path.join(t, "longshot.d.ts"), "longshot.d.ts"], [path.join(t, "mod-tools", "index.d.ts"), "mod-tools/index.d.ts"],
        [path.join(t, "mod-tools", "game-test.d.ts"), "mod-tools/game-test.d.ts"]],
      docs: path.join(shipped, "docs", "modding"), examples: path.join(shipped, "examples"), checkout: false };
  }
  // (these tools in a checkout: assets/modding/packages/mod-tools/lib/ -> assets/modding/)
  const lib = path.dirname(HERE);
  const modapi = path.resolve(lib, "..", "..", "..");
  if (!fs.existsSync(path.join(modapi, "templates", "new-mod"))) return null;
  return { dir: modapi, json: null, templates: path.join(modapi, "templates"),
    types: [[path.join(modapi, "packages", "api", "longshot.d.ts"), "longshot.d.ts"],
      [path.join(lib, "index.d.ts"), "mod-tools/index.d.ts"], [path.join(lib, "game-test.d.ts"), "mod-tools/game-test.d.ts"]],
    docs: path.join(modapi, "docs"), examples: path.join(modapi, "examples"), checkout: true };
}

/** The player's user folder (saves, settings): the launcher's launch.json, else where the launcher puts it */
export function playerUser(gameFolder, env = process.env) {
  const launch = readJson(path.join(gameFolder, "launch.json"));
  if (typeof launch?.user === "string" && launch.user) return { folder: launch.user, how: "launch.json" };
  if (win) return { folder: path.join(env.APPDATA || path.join(os.homedir(), "AppData", "Roaming"), "Longshot"), how: "the launcher's" };
  if (fs.existsSync(path.join(gameFolder, "user"))) return { folder: path.join(gameFolder, "user"), how: "the game folder's" };
  return { folder: path.join(env.XDG_DATA_HOME || path.join(os.homedir(), ".local", "share"), "longshot"), how: "the launcher's" };
}

/** The Dev profile of `longshot mod run`, a profile of its own (LONGSHOT_PROFILE) in the game folder: its list
 *  (profile.json), trust file (trust.json) and user folder */
export function devProfile(gameFolder) {
  const dir = path.join(gameFolder, "dev");
  return { dir, list: path.join(dir, "profile.json"), trust: path.join(dir, "trust.json"), user: path.join(dir, "user") };
}

/** The mods a dev run loads (LONGSHOT_DEV_MODS): each folder of the game folder's mods/ (where `dev` copies a mod), but
 *  those whose names start with ".", "-" or "_" */
export function devMods(gameFolder) {
  const dir = path.join(gameFolder, "mods");
  let names = [];
  try {
    names = fs.readdirSync(dir, { withFileTypes: true }).filter((e) => e.isDirectory() && !/^[._-]/.test(e.name)).map((e) => e.name);
  } catch {
    return [];
  }
  return names.sort().map((n) => path.join(dir, n));
}

/** The control bridge's private socket (Linux) or pipe (Windows) of `run`, named after the game folder */
export function devSocket(gameFolder, env = process.env) {
  const tag = crypto.createHash("sha256").update(path.resolve(gameFolder)).digest("hex").slice(0, 10);
  if (win) return { path: `\\\\.\\pipe\\longshot-dev-${tag}`, dir: null };
  const base = env.XDG_RUNTIME_DIR || path.join(os.homedir(), ".cache", "longshot");
  const dir = path.join(base, `longshot-dev-${tag}`);
  return { path: path.join(dir, "control.sock"), dir };
}

/**
 * Whether a bridge's address is one of this user's own (audit N11: logs/control.json is the game's to write, and a confined
 * game may have been taken over): on Windows a local named pipe's name, \\.\pipe\<name> with no separator or climb in the
 * name (never a share's path, which would send the user's NTLM hash, nor one that leaves the pipe namespace); elsewhere a
 * socket under the per-user runtime folder ($XDG_RUNTIME_DIR, else devSocket's own base)
 */
export function bridgeAddressOk(socket, { env = process.env, win: onWin = win } = {}) {
  if (typeof socket !== "string" || !socket)
    return false;
  if (onWin) {
    const m = /^\\\\\.\\pipe\\([A-Za-z0-9_.-]{1,200})$/.exec(socket);
    return !!m && !/^\.+$/.test(m[1]);
  }
  if (!path.isAbsolute(socket))
    return false;
  const base = path.resolve(env.XDG_RUNTIME_DIR || path.join(os.homedir(), ".cache", "longshot"));
  const rel = path.relative(base, path.resolve(socket));
  return !!rel && rel !== ".." && !rel.startsWith(".." + path.sep) && !path.isAbsolute(rel);
}

/** The running game's discovery file (logs/control.json, host/control.c), with whether its process still runs; null when
    there is none, or when the address it names is not one of this user's own (bridgeAddressOk: the tools then use their
    own, devSocket's) */
export function controlOf(gameFolder, pidAlive, { env = process.env, win: onWin = win } = {}) {
  const file = path.join(gameFolder, "logs", "control.json");
  const j = readJson(file);
  if (!j || typeof j.socket !== "string" || !bridgeAddressOk(j.socket, { env, win: onWin })) return null;
  return { file, socket: j.socket, pid: j.pid ?? null, dev: !!j.dev, capabilities: j.capabilities ?? [],
    version: j.version ?? null, alive: pidAlive ? !!(j.pid && pidAlive(j.pid)) : null };
}

/** A program on the PATH, or null */
export function onPath(name, env = process.env) {
  const exts = win ? (env.PATHEXT || ".EXE;.CMD;.BAT").split(";") : [""];
  for (const dir of (env.PATH || env.Path || "").split(win ? ";" : ":")) {
    if (!dir) continue;
    for (const ext of exts) {
      const f = path.join(dir, name + ext.toLowerCase());
      if (fs.existsSync(f)) return f;
      const g = path.join(dir, name + ext);
      if (fs.existsSync(g)) return g;
    }
  }
  return null;
}
