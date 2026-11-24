// The folders each `longshot mod` command may touch under the game exe. lib/game-cli.js's main works them out from the
// command's own arguments and confines the command to them (host.confine) before it runs, so before any of the mod's
// code does (its tests run in the tools' own context). From then on the game's file calls refuse a path outside them,
// or one that reaches outside through `..` or a link, with an Error whose code is ERR_ACCESS_DENIED and whose reason
// says which (game/crates/script/src/modtool/fence.rs). Always allowed besides: the SDK's own files (read only) and the
// run's scratch folder (os.tmpdir() under the game). In Node nothing is confined (host-node.js's confine does nothing).
//
// By default a command has its mod's folder: the folder it names, else the one it runs in. Besides, what it names on
// purpose or needs: `new` its new mod's folder in the game's mods/; `data --out` its file; `dev` its copy in the game's
// mods/; `run` and `allow` the Dev profile; the game folder to read for those that need the game; the folders a tsc,
// a node or a git was found in, for the commands that look for them. The game a command finds here is the one it uses
// (game-find.js's pinGame): finding it reads folders above the mod's, which the confined command may not.
import fs from "node:fs";
import path from "node:path";
import { fileURLToPath } from "node:url";
import host from "./host.js";
import { devProfile, devSocket, findGame, isGameFolder, launcherHome, onPath, pinGame, playerUser, readJson }
  from "./game-find.js";

/** The options of every command that take a value (game-cli.js's and mod-commands.js's) */
const VALUED = new Set(["--game", "--mod", "--owner", "--title", "--wait", "--lines", "--id", "-f", "--timeout",
  "--frames", "--units", "--out", "--lists", "--language", "--registry", "--fps", "--name", "--model", "--save",
  "--filter"]);

/** A mod's id's part, as `new` takes it (game-cli.js's ID_PART) */
const ID_PART = /^[a-z0-9][a-z0-9._-]{0,63}$/;

/** The arguments as options and plain ones (each command checks its own: this only reads them) */
function optionsOf(rest) {
  const o = { _: [] };
  for (let i = 0; i < rest.length; i++) {
    const a = rest[i];
    if (VALUED.has(a) && i + 1 < rest.length) o[a] = rest[++i];
    else if (a.startsWith("-")) o[a] = true;
    else o._.push(a);
  }
  return o;
}

/** The game a command uses, as game-cli.js's theGame and mod-commands.js's thisGame find it: --game, else this game,
    else the one findGame finds for the mod's folder (pinned, so the command finds the same) */
function gameOf(given, modDir) {
  if (typeof given === "string") return path.resolve(given);
  const own = host.gameDir();
  if (own && isGameFolder(own)) return own;
  const found = findGame({ modDir, env: process.env });
  pinGame(found);
  return found?.folder ?? null;
}

/** The folders a program on the PATH was found in: its own, and where its link leads (for a typescript package's tsc,
    the package and the @typescript/ beside it, which holds TypeScript 7's native program) */
function programsAt(names) {
  const out = [];
  const files = names.map((n) => onPath(n));
  if (names.includes("tsc") && process.env.LONGSHOT_TSC) files.push(path.resolve(process.env.LONGSHOT_TSC));
  for (const f of files.filter(Boolean)) {
    out.push(path.dirname(f));
    try {
      const real = fs.realpathSync(f), pkg = path.dirname(path.dirname(real));
      if (path.basename(pkg) === "typescript") out.push(pkg, path.join(path.dirname(pkg), "@typescript"));
      else out.push(path.dirname(real));
    } catch { /* (gone since) */ }
  }
  return out;
}

/** The Longshot checkouts the tools may read (their sites.toml, dev.py): LONGSHOT_CHECKOUT's, LONGSHOT_DIR's and the
    one these tools are in */
function checkouts() {
  const out = [process.env.LONGSHOT_CHECKOUT, process.env.LONGSHOT_DIR].filter(Boolean).map((d) => path.resolve(d));
  try {
    // (lib/ is assets/modding/packages/mod-tools/lib in a checkout)
    const own = path.resolve(path.dirname(fileURLToPath(import.meta.url)), "..", "..", "..", "..", "..");
    if (fs.existsSync(path.join(own, "scripts", "dev.py"))) out.push(own);
  } catch { /* (not a file: URL) */ }
  return out;
}

/** The game folder's mods/<owner>/<name>/ of a mod's id, or null when the id is not one */
function copyOf(game, id) {
  const parts = typeof id === "string" ? id.split("/") : [];
  return game && parts.length === 2 && parts.every((p) => ID_PART.test(p)) ? path.join(game, "mods", ...parts) : null;
}

/** The folders a command needs: {write, read} (absolute paths). `command` and `rest` as main gets them */
export function foldersOf(command, rest) {
  const o = optionsOf(rest);
  const write = [], read = [];
  const str = (v) => (typeof v === "string" ? path.resolve(v) : null);
  const add = (list, ...paths) => list.push(...paths.filter(Boolean));
  const modOf = () => path.resolve(o._.at(-1) ?? ".");
  switch (command) {
    case "where":
    case "doctor": {
      const mod = o["--mod"] ?? ".", game = gameOf(o["--game"], mod);
      add(read, path.resolve(mod), game, game && playerUser(game).folder, launcherHome());
      add(read, ...programsAt(["node", "tsc", "git"]));
      break;
    }
    case "new": {
      const game = gameOf(o["--game"], o["--mod"] ?? "."), name = o._[0], owner = o["--owner"] ?? "local";
      add(read, game, launcherHome());
      if (game && ID_PART.test(name ?? "") && typeof owner === "string" && ID_PART.test(owner))
        add(write, path.join(game, "mods", owner, name));
      break;
    }
    case "run": {
      const mod = o["--mod"] ?? ".", game = gameOf(o["--game"], mod);
      add(read, path.resolve(mod), game, game && playerUser(game).folder);
      if (game) add(write, devProfile(game).dir, path.join(game, "logs"), devSocket(game, process.env).dir);
      break;
    }
    case "allow": {
      const mod = o["--mod"] ?? ".", game = gameOf(o["--game"], mod);
      add(read, path.resolve(mod), game);
      if (game) add(write, devProfile(game).dir);
      break;
    }
    case "data": {
      add(read, gameOf(o["--game"], "."));
      const out = str(o["--out"]);
      if (out) add(write, out, `${out}.new`);
      break;
    }
    case "format":
      add(write, modOf());
      break;
    case "attach": case "status": case "reload": case "restart": case "log": case "eval": case "shot": case "press":
    case "stick": case "sequence": case "teleport": case "wait": case "raw": case "stop": {
      const mod = o["--mod"] ?? ".";
      add(read, path.resolve(mod), gameOf(o["--game"], mod));
      if (command === "eval") add(read, str(o["-f"]));
      if (command === "sequence" && o._[0]) add(read, path.resolve(o._[0]));
      break;
    }
    case "check":
    case "lint":
      add(write, modOf());
      add(read, ...programsAt(["tsc", "node"]));
      break;
    case "pack":
      add(write, modOf(), str(o["--out"]));
      break;
    case "types":
      add(write, modOf());
      add(read, str(o["--game"]), ...programsAt(["tsc", "node"]));
      break;
    case "dev": {
      const mod = modOf(), game = gameOf(o["--game"], mod);
      add(write, mod, copyOf(game, readJson(path.join(mod, "mod.json"))?.id));
      add(read, game, ...programsAt(["tsc", "node"]));
      break;
    }
    case "test": {
      if (rest.includes("--live")) {   // (the running game's: mod-commands.js's liveTest)
        const mod = modOf();
        add(write, mod);
        add(read, gameOf(o["--game"], mod));
        break;
      }
      // (--game takes a game folder, or nothing: this game; mod-commands.js's cmdTest)
      const at = rest.indexOf("--game"), args = [...rest];
      let game = null;
      if (at >= 0) {
        const next = args[at + 1];
        const named = next !== undefined && !next.startsWith("-") && isGameFolder(path.resolve(next));
        args.splice(at, named ? 2 : 1);
        game = named ? path.resolve(next) : gameOf(undefined, ".");
      }
      const mod = path.resolve(optionsOf(args)._.at(-1) ?? ".");
      add(write, mod);
      add(read, game);
      break;
    }
    case "add":
      add(write, path.resolve(o._[1] ?? "."));
      add(read, str(o["--registry"]));
      break;
    case "publish":
      add(write, modOf(), str(o["--out"]));
      add(read, str(o["--registry"]));
      break;
    case "anim": {
      const file = o._[0];
      if (typeof file === "string") {
        add(read, path.resolve(file));
        add(write, str(o["--out"]) ?? path.resolve(file.replace(/\.(gltf|glb)$/i, "") + ".anim.bfres"));
      }
      break;
    }
    case "skeleton": {
      add(read, gameOf(o["--game"], "."));
      const model = o["--model"];
      add(write, str(o["--out"]) ?? (typeof model === "string" ? path.resolve(`${model}.skeleton.gltf`) : null));
      break;
    }
    default:
      add(write, path.resolve("."));
  }
  add(read, ...checkouts());
  // (the file system's root is never a folder a command is given: the game refuses it, and nothing would be confined)
  const keep = (list) => [...new Set(list)].filter((p) => path.dirname(p) !== p);
  return { write: keep(write), read: keep(read) };
}

/** The command confined to its folders (under the game exe; nothing in Node). Its plan when it cannot be made (a folder
    that cannot be read): the folder it runs in, the default */
export function confineCommand(command, rest) {
  if (!host.inGame) return;
  let folders;
  try {
    folders = foldersOf(command, rest);
  } catch {
    folders = { write: [path.resolve(".")], read: [] };
  }
  host.confine(folders);
}
