#!/usr/bin/env node
// longshot-mod: the mod author's command (spec 13; docs/modding/scripting.md and docs/modding/tools.md). The game's own
// `longshot mod` has its commands (lib/game-cli.js, run in QuickJS by the game exe), test against the fake game among
// them, and this forwards them to the game; with no game (or in a checkout) they run here in Node. Shaders and sites
// port are Node's alone. There is no build: the game compiles a mod's TypeScript as it loads it (lib/compile.js), and so
// does the fake game.
import { spawnSync } from "node:child_process";
import fs from "node:fs";
import path from "node:path";
import { fileURLToPath } from "node:url";
import vm from "node:vm";

// The fake game runs a mod as ES modules in its own realm, which in Node needs node:vm's SourceTextModule. npm's bin
// shims cannot pass Node a flag on every system, so start again with it.
if (typeof vm.SourceTextModule !== "function") {
  const r = spawnSync(process.execPath,
    ["--experimental-vm-modules", "--disable-warning=ExperimentalWarning", fileURLToPath(import.meta.url),
      ...process.argv.slice(2)],
    { stdio: "inherit" });
  process.exit(r.status ?? 1);
}

const USAGE = `usage: longshot-mod <command> [options]

  The game's own commands (longshot mod <command>: docs/modding/tools.md), which this forwards to the game the mod
  belongs to (--game for dev and test, LONGSHOT_GAME, the mods folder the mod is in, .longshot-mod.json, the
  launcher's default build), so they run as the game runs them, with no Node needed there. In a Longshot checkout, or
  with LONGSHOT_MOD_NODE=1, or with no game found (or a game older than its fake game), they run here in Node:

  where, doctor, new <name>, run, attach, status, reload [id], restart [id], log [id] [--follow], stop
      Where everything is, a new mod in the game's mods folder, the game in its Dev profile with the control bridge,
      its mods' state, a reload, a restart, a mod's log.
  eval, shot, press, stick, sequence, teleport, wait, raw, allow
      Code in a running mod's own runtime, the bridge's picture and inputs, a raw request, and allow (for a person at
      a terminal).
  data [--json] [--out FILE]
      Your own game's names (actors, maps, items, flags, sounds, texts...) as JSON, on your PC alone.
  format [folder] [--check]
      The mod's JavaScript and TypeScript formatted by the game's own formatter (oxc's, oxfmt's engine).
  test [folder] [--filter TEXT] [--echo]
      Run the mod's tests (test/*.test.ts or .js) against the fake game: no game running, no dump, no build. Under
      the game it runs in the game's own engine (QuickJS) and compiler; here in Node, each TypeScript module compiled
      as it loads with oxc-transform (the game's compiler, oxc, as an npm package: @longshot/mod-tools brings it).
      Types are not checked: check does that. --filter: only tests whose name contains TEXT. --echo: also print the
      mod's log.
  check, lint, pack, types, dev, test --game, test --live, add, publish, anim, skeleton
      A mod's checks, its package, its types, the loop with the running game, its tests in the game, its dependencies,
      its release, animations. longshot mod help (or longshot-mod help-game) has their options.

  Node's own (here only):

  shaders [folder] [--check]
      Compile the mod's screen effects, every .glsl in its folder, into a .glsl.spv beside each with glslang
      (glslangValidator -V -g -S frag --target-env vulkan1.0; docs/modding/gfx.md). --check: compare each .spv with a
      fresh compile instead. Exit 77: no glslang.

  sites port [folder] --to IMAGE [--from IMAGE] [--write] [--json] [--longshot DIR]
      An unsafe mod's sites.toml found again in another game build: IMAGE is what a lift made of that build on this
      PC (<work>/sa/image, or <work>). --from: a build the sites are known in (offers longer signatures). --write:
      each site found gets that build in its "builds". Runs nx2/mod_sites_port.py of a Longshot checkout (Python).

  folder: the mod's folder, with mod.json (default: here). Exit 77: a TypeScript mod and no oxc-transform (it says
  what to install).`;

function parse(command, rest, flags, valued = []) {
  const out = { modDir: ".", _: [] };
  for (let i = 0; i < rest.length; i++) {
    const a = rest[i];
    if (valued.includes(a)) {
      if (i + 1 >= rest.length)
        throw new UsageError(`longshot-mod ${command}: ${a} takes a value`);
      out[a] = rest[++i];
    } else if (flags.includes(a))
      out[a] = true;
    else if (a.startsWith("-"))
      throw new UsageError(`longshot-mod ${command}: unknown option ${a}`);
    else {
      out._.push(a);
      out.modDir = a;
    }
  }
  return out;
}

class UsageError extends Error {}

// Every command of the game's own (lib/game-cli.js: where... stop, and check, lint, pack, types, dev, test --game/--live, add,
// publish, anim, skeleton) is forwarded to the game this mod belongs to, its exe's `mod <command>`, unless this runs in
// a Longshot checkout or LONGSHOT_MOD_NODE=1 says Node: then, or when no game has them, game-cli.js runs here in Node.
const GAME_COMMANDS = new Set(["where", "doctor", "new", "run", "attach", "status", "reload", "restart", "log", "eval",
  "shot", "press", "stick", "sequence", "teleport", "wait", "raw", "allow", "stop", "data", "format"]);
const MOVED = new Set(["check", "lint", "pack", "types", "dev", "test", "add", "publish", "anim", "skeleton"]);
// (the commands whose --game is the game to run in; types' and skeleton's is a folder of the game's files to read)
const GAME_IS_TARGET = new Set([...GAME_COMMANDS, "dev", "test"]);

const HERE = path.dirname(fileURLToPath(import.meta.url));

/** Whether these tools are a Longshot checkout's (assets/modding/packages/mod-tools of it), not an installed package */
function inCheckout() {
  const root = path.resolve(HERE, "..", "..", "..", "..", "..");
  return fs.existsSync(path.join(root, "scripts", "dev.py"))
    && fs.existsSync(path.join(root, "game", "crates", "script", "src", "modtool"));
}

/** The mod's folder a command names (its plain argument, else here) */
function modFolderOf(command, rest) {
  const valued = new Set(["--game", "--out", "--registry", "--save", "--filter", "--mod", "--lines", "--wait", "--owner",
    "--title", "--model", "--fps", "--name"]);
  const plain = [];
  for (let i = 0; i < rest.length; i++) {
    if (valued.has(rest[i])) i++;
    else if (!rest[i].startsWith("-")) plain.push(rest[i]);
  }
  if (command === "add") return plain[1] ?? ".";
  if (command === "anim" || GAME_COMMANDS.has(command)) return ".";
  return plain[plain.length - 1] ?? ".";
}

/** A warning when the game's mods API is not the mod's "api" (the game keeps such a mod off) */
function apiWarning(gameFolder, modDir) {
  let api = null, ours = null;
  try {
    api = JSON.parse(fs.readFileSync(path.join(modDir, "mod.json"), "utf8")).api;
  } catch {
    return;
  }
  try {
    ours = /^mods_api=(.*)$/m.exec(fs.readFileSync(path.join(gameFolder, "longshot_version.txt"), "utf8"))?.[1]?.trim();
  } catch {
    return;
  }
  if (typeof api === "string" && ours && api !== ours)
    console.error(`warning: the game at ${gameFolder} has mods API ${ours}, and ${path.join(modDir, "mod.json")} says `
      + `"api": "${api}": while the API is 0.x the game keeps a mod of another API off. Set "api" to "${ours}" (and `
      + "check the mod against it), or use the game the mod was written for");
}

async function forward(command, rest) {
  const { findGame, exeOf } = await import("../lib/game-find.js");
  const own = GAME_COMMANDS.has(command);
  if (!own && (inCheckout() || process.env.LONGSHOT_MOD_NODE === "1")) {
    const { main: gameMain } = await import("../lib/game-cli.js");
    return gameMain([command, ...rest]);
  }
  const at = GAME_IS_TARGET.has(command) ? rest.indexOf("--game") : -1;
  const given = at >= 0 && rest[at + 1] && !rest[at + 1].startsWith("-") ? rest[at + 1] : undefined;
  const modDir = modFolderOf(command, rest);
  const g = findGame({ game: given, modDir: fs.existsSync(path.join(modDir, "mod.json")) ? modDir : process.cwd() });
  const exe = g ? exeOf(g.folder) : null;
  const tools = g ? path.join(g.folder, "sdk", "tools", "lib") : null;
  // (the fake game runs under a game whose tools have lib/vm.js, the realms over its QuickJS; an older game's tests
  //  against the fake game are Node's, here)
  const fake = command === "test" && !rest.includes("--game") && !rest.includes("--live");
  if (exe && fs.existsSync(exe) && fs.existsSync(path.join(tools, "game-cli.js"))
      && (!fake || fs.existsSync(path.join(tools, "vm.js")))) {
    // (the game's exe knows its own folder: the game commands' --game is not passed on)
    const args = own && at >= 0 ? [...rest.slice(0, at), ...rest.slice(at + 2)] : rest;
    if (!own)
      apiWarning(g.folder, modDir);
    const r = spawnSync(exe, ["mod", command, ...args], { stdio: "inherit" });
    if (r.error) throw r.error;
    return r.status ?? 1;
  }
  const { main: gameMain } = await import("../lib/game-cli.js");
  return gameMain([command, ...rest]);
}

async function main(argv) {
  const [command, ...rest] = argv;
  if (!command || command === "help" || command === "--help" || command === "-h") {
    console.log(USAGE);
    return command ? 0 : 2;
  }
  if (command === "help-game") {
    const { main: gameMain } = await import("../lib/game-cli.js");
    return gameMain(["help"]);
  }
  if (GAME_COMMANDS.has(command) || MOVED.has(command))
    return forward(command, rest);
  try {
    if (command === "build") {
      console.error("longshot-mod build: there is no build any more: the game compiles a mod's TypeScript (src/) as it "
        + "loads it, and longshot-mod test runs it the same way. mod.json's \"entry\" names the source (\"src/main.ts\"); "
        + "check checks the types; pack packs src/");
      return 2;
    }
    if (command === "shaders") {
      const o = parse(command, rest, ["--check"]);
      const { shaders } = await import("../lib/shaders.js");
      return shaders({ modDir: o.modDir, check: !!o["--check"] });
    }
    if (command === "sites") {
      const [sub, ...more] = rest;
      if (sub !== "port")
        throw new UsageError(`longshot-mod sites: the one subcommand is port${sub ? `, not ${sub}` : ""}`);
      const o = parse("sites port", more, ["--write", "--json"], ["--to", "--from", "--longshot"]);
      const { sitesPort } = await import("../lib/sites.js");
      return sitesPort({ modDir: o.modDir, to: o["--to"], from: o["--from"], write: !!o["--write"], json: !!o["--json"],
        longshot: o["--longshot"] });
    }
  } catch (err) {
    if (err instanceof UsageError) {
      console.error(`${err.message}\n\n${USAGE}`);
      return 2;
    }
    if (err?.name === "NoCompilerError") {
      console.error(`longshot-mod ${command}: ${err.message}`);
      return 77;
    }
    throw err;
  }
  console.error(`longshot-mod: unknown command ${command}\n\n${USAGE}`);
  return 2;
}

main(process.argv.slice(2)).then((code) => process.exit(code), (err) => {
  console.error(err.stack ?? String(err));
  process.exit(1);
});
