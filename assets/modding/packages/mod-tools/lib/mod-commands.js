// The commands of `longshot mod` that work on a mod's folder (docs/modding/tools.md): lint, pack, types, check, add,
// publish --dry-run, anim, skeleton, dev and test (against the fake game, --game, --live). lib/game-cli.js registers
// them, so they run under the game exe (QuickJS-ng, the game binary's mod tool: no Node) and in Node alike (the npm
// package's longshot-mod runs them in Node in a checkout, or with LONGSHOT_MOD_NODE=1, and forwards them to the game
// otherwise). Each is the same lib/ code on both; only shaders (glslang) and sites port (a checkout's Python) stay in
// Node.
import fs from "node:fs";
import path from "node:path";
import host from "./host.js";
import { readManifest } from "./manifest.js";
import { findGame, isGameFolder } from "./game-find.js";

export class UsageError extends Error {}

const say = (s) => process.stdout.write(s + "\n");
const warn = (s) => process.stderr.write(s + "\n");

/** [folder] and options: o.modDir the last plain argument (default "."), o._ all of them */
function parse(rest, flags, valued = []) {
  const o = { modDir: ".", _: [] };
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
      o.modDir = a;
    }
  }
  return o;
}
function oneFolder(o, command) {
  if (o._.length > 1) throw new UsageError(`${command}: one folder at most`);
}

/** This game's folder (under the game exe), else the one findGame finds for the mod */
function thisGame(modDir) {
  const own = host.gameDir();
  if (own && isGameFolder(own)) return own;
  return findGame({ modDir, env: process.env })?.folder ?? null;
}

/** What a command needs Node for, and where to get it */
export function needsNode(what) {
  return `${what} needs Node (22 or later; 26 is the one to use: https://nodejs.org, or mise: mise use node@26) and `
    + "the npm package @longshot/mod-tools, whose longshot-mod runs it (npx longshot-mod ... in the mod's folder). "
    + "The game's own longshot mod has check, lint, pack, types, dev and test, which need no Node";
}

async function cmdLint(rest) {
  const o = parse(rest, []);
  oneFolder(o, "lint");
  const { lint } = await import("./lint.js");
  return lint({ modDir: o.modDir });
}

async function cmdPack(rest) {
  const o = parse(rest, [], ["--out"]);
  oneFolder(o, "pack");
  const { pack } = await import("./pack.js");
  return pack({ modDir: o.modDir, out: o["--out"] });
}

async function cmdCheck(rest) {
  const o = parse(rest, []);
  oneFolder(o, "check");
  const { check } = await import("./check.js");
  return check({ modDir: o.modDir });
}

async function cmdTypes(rest) {
  const o = parse(rest, [], ["--game"]);
  oneFolder(o, "types");
  const { writeEnvTypes } = await import("./env-types.js");
  const { writeModDeclarations } = await import("./declarations.js");
  const { file, warnings } = writeEnvTypes(o.modDir);
  for (const w of warnings)
    warn(`warning: ${w}`);
  say(`wrote ${file}`);
  const decl = writeModDeclarations(o.modDir, readManifest(o.modDir).manifest);
  for (const p of decl.problems)
    warn(`not ok - ${p}`);
  if (decl.skipped)
    warn(`warning: ${decl.skipped}`);
  if (decl.file)
    say(`wrote ${decl.file}`);
  if (o["--game"]) {
    const { writeComponentTypes } = await import("./components.js");
    try {
      const r = writeComponentTypes(o.modDir, o["--game"]);
      say(`wrote ${r.files.join(" and ")}: ${r.types} component types of ${r.actors} actors (your game's files: `
        + "do not commit or ship them)");
    } catch (err) {
      warn(`longshot mod types --game: ${err.message}`);
      return err.name === "NoCompilerError" ? 77 : 1;
    }
    const { writeTreeSchema } = await import("./ainb.js");
    try {
      const r = writeTreeSchema(o.modDir, o["--game"]);
      say(`wrote ${r.file}: ${r.classes} node classes a tree's new nodes may be, of ${r.trees} trees (your game's `
        + "files: do not commit or ship it)");
    } catch (err) {
      warn(`longshot mod types --game: the tree schema: ${err.message}`);
      return err.name === "NoCompilerError" ? 77 : 1;
    }
  }
  return decl.problems.length ? 1 : 0;
}

async function cmdAdd(rest) {
  const o = parse(rest, ["--optional", "--hidden"], ["--registry"]);
  if (o._.length < 1 || o._.length > 2)
    throw new UsageError("add: one mod (owner/name, a version after it in the same argument if you want one), and the "
      + "folder at most");
  if (o["--optional"] && o["--hidden"])
    throw new UsageError("add: --optional or --hidden, not both");
  const { add } = await import("./add.js");
  return add({ spec: o._[0], modDir: o._[1] ?? ".", registry: o["--registry"], optional: !!o["--optional"],
    hidden: !!o["--hidden"] });
}

async function cmdPublish(rest) {
  const o = parse(rest, ["--dry-run"], ["--registry", "--out"]);
  oneFolder(o, "publish");
  const { publish } = await import("./publish.js");
  return publish({ modDir: o.modDir, dryRun: !!o["--dry-run"], registry: o["--registry"], out: o["--out"] });
}

async function cmdAnim(rest) {
  const o = parse(rest, ["--loop"], ["--out", "--fps", "--name"]);
  if (o._.length !== 1)
    throw new UsageError("anim: one glTF file");
  const { readGltf, sampleGltf, writeAnimFile } = await import("./assets.js");
  const file = o._[0], fps = o["--fps"] ? Number(o["--fps"]) : 30;
  const out = o["--out"] ?? file.replace(/\.(gltf|glb)$/i, "") + ".anim.bfres";
  try {
    const anims = sampleGltf(readGltf(file), { fps, file });
    const name = o["--name"] ?? path.basename(out).replace(/\.anim\.bfres(\.zs)?$/, "");
    fs.writeFileSync(out, writeAnimFile(anims, { name, loop: !!o["--loop"] }));
    say(`wrote ${out}: ${anims.map((a) => `${a.name} (${a.frames} frames, ${a.bones.length} bones)`).join(", ")}`);
    return 0;
  } catch (err) {
    warn(`longshot mod anim: ${err.message}`);
    return 1;
  }
}

async function cmdSkeleton(rest) {
  const o = parse(rest, [], ["--game", "--model", "--out"]);
  if (!o["--model"])
    throw new UsageError("skeleton: --model <ModelProjectName>.<FmdbName> (and --game DIR: default this game)");
  const game = o["--game"] ?? thisGame(".");
  if (!game)
    throw new UsageError("skeleton: no game found: --game DIR (a dump's folder, its RomFS, or a game folder)");
  const { skeletonOf } = await import("./assets.js");
  try {
    const json = await skeletonOf(game, o["--model"]);
    const out = o["--out"] ?? `${o["--model"]}.skeleton.gltf`;
    fs.writeFileSync(out, JSON.stringify(json, null, 1) + "\n");
    say(`wrote ${out}: ${json.nodes.length} bones (made of your own game's model: do not commit or ship it)`);
    return 0;
  } catch (err) {
    warn(`longshot mod skeleton: ${err.message}`);
    return err.name === "NoCompilerError" ? 77 : 1;
  }
}

async function cmdDev(rest) {
  const o = parse(rest, ["--once", "--no-types", "--no-log", "--reload"], ["--game"]);
  oneFolder(o, "dev");
  const { devLoop } = await import("./dev-loop.js");
  return devLoop({ modDir: o.modDir, game: o["--game"], once: !!o["--once"], types: !o["--no-types"],
    log: !o["--no-log"], reload: !!o["--reload"] });
}

/** test --live: the mod's tests in the running game (the control bridge's mod_test), which goes on running */
async function liveTest(args) {
  const o = parse(args, ["--live"], ["--game", "--filter", "--timeout"]);
  oneFolder(o, "test");
  const timeout = o["--timeout"] === undefined ? 600 : Number(o["--timeout"]);
  if (!Number.isFinite(timeout) || timeout < 1) throw new UsageError("test --timeout: seconds");
  const game = o["--game"] ? path.resolve(o["--game"]) : thisGame(o.modDir);
  if (!game) throw new UsageError("test --live: no game found here: --game <the game folder>");
  const { manifest } = readManifest(o.modDir);
  const { bridgeForGame, needCommand } = await import("./control-client.js");
  const { printResults } = await import("./game-run.js");
  let b;
  try {
    b = await bridgeForGame(game);
  } catch (err) {
    warn(`longshot mod test --live: no running game answers (${err.message}): longshot mod run starts one`);
    return 2;
  }
  try {
    await needCommand(b, "mod_test");
    say(`${manifest.id}: tests in the running game${o["--filter"] ? `, those named with "${o["--filter"]}"` : ""}`);
    const r = await b.request("mod_test", { mod: manifest.id, timeout, ...(o["--filter"] ? { filter: o["--filter"] } : {}) },
      (timeout + 5) * 1000);
    printResults(r.results, say);
    return r.results.exit ?? (r.results.failed ? 1 : 0);
  } catch (err) {
    warn(`longshot mod test --live: ${err.message}`);
    return 2;
  } finally {
    b.close();
  }
}

async function cmdTest(rest) {
  if (rest.includes("--live")) return liveTest(rest);
  // (--game takes a game folder, or nothing: this game)
  const args = [...rest];
  let game;
  const at = args.indexOf("--game");
  if (at >= 0) {
    const next = args[at + 1];
    if (next !== undefined && !next.startsWith("-") && isGameFolder(path.resolve(next))) {
      game = path.resolve(next);
      args.splice(at, 2);
    } else {
      game = thisGame(".");
      args.splice(at, 1);
      if (!game) throw new UsageError("test --game: no game found here: --game <the game folder>");
    }
  }
  const o = parse(args, ["--window", "--echo"], ["--save", "--filter"]);
  oneFolder(o, "test");
  if (game === undefined) {
    // (the fake game: in the game's own QuickJS under the game exe, the mod in a realm of its runtime; in Node else)
    if (o["--save"] !== undefined || o["--window"])
      throw new UsageError("test: --save and --window go with --game <game folder>");
    const { runTests } = await import("./test-runner.js");
    return runTests({ modDir: o.modDir, filter: o["--filter"], echo: !!o["--echo"] });
  }
  if (o["--filter"] !== undefined || o["--echo"])
    throw new UsageError("test --game: --filter and --echo are the fake game's (the game runs every test)");
  if (o["--save"] !== undefined && !/^[a-z0-9-]+$/.test(o["--save"]))
    throw new UsageError("test --save: a repository save's name (a-z, 0-9 and -: kokiri-start)");
  const { runGameTests } = await import("./game-run.js");
  try {
    return await runGameTests({ modDir: o.modDir, game, save: o["--save"], window: !!o["--window"] });
  } catch (err) {
    warn(`longshot mod test: ${err.message}`);
    return 2;
  }
}

function nodeOnly(name) {
  return async () => {
    warn(`longshot mod ${name}: ${needsNode(name === "sites" ? "sites port (and a Longshot checkout's Python)" : name)}`);
    return 2;
  };
}

/** The commands (name -> fn(rest) -> exit code) and their usage lines */
export const MOD_COMMANDS = {
  check: cmdCheck, lint: cmdLint, pack: cmdPack, types: cmdTypes, dev: cmdDev, test: cmdTest, add: cmdAdd,
  publish: cmdPublish, anim: cmdAnim, skeleton: cmdSkeleton, shaders: nodeOnly("shaders"), sites: nodeOnly("sites"),
};
/** The commands that run under the game exe (the rest say they need Node) */
export const GAME_RUN = ["check", "lint", "pack", "types", "dev", "test", "add", "publish", "anim", "skeleton"];

export const USAGE = `
  check [folder]                    mod.json and its entry; its modules compiled with the game's compiler and linked
                                    as the game links them; its images and glTF files; the types with tsc --noEmit
                                    when there is a tsc (TypeScript 7: the mod's, LONGSHOT_TSC, the PATH).
  lint [folder]                     What the game, the launcher and the portal would say, running nothing of the mod.
  pack [folder] [--out FILE]        <owner>.<name>_<version>.lsmod, by the game's archive rules.
  types [folder] [--game DIR]       longshot-env.d.ts (and a library's mod.d.ts, with tsc); --game: your game's actor
                                    components and behaviour tree nodes (your files: never commit or ship them).
  dev [folder] [--game DIR] [--once] [--no-types] [--no-log] [--reload]
                                    Watch the mod; at each change check it (compile, link, types), copy it into the
                                    game's mods/ when it lives elsewhere, and ask the running game to reload it (the
                                    control bridge's mod_reload); the mod's log lines as they come (mod_log).
  test [folder] [--filter TEXT] [--echo]
                                    The mod's tests (test/*.test.ts or .js) against the fake game, in the game's own
                                    engine (QuickJS) under the game. --filter: only tests whose name holds TEXT. --echo:
                                    also print the mod's log.
  test [folder] --game [DIR] [--save NAME] [--window]
                                    The mod's tests in the game (this one by default): the game in its test mode
                                    (--mod-tests), with no window unless --window.
  test [folder] --live [--filter TEXT] [--game DIR] [--timeout S]
                                    The mod's tests in the running game (dev mode: longshot mod run), which goes on
                                    running: the control bridge's mod_test. --filter: the tests whose name holds TEXT.
  add "<owner/name>[ <op> <version>]" [folder] [--registry DIR|FILE] [--optional | --hidden]
  publish [folder] --dry-run [--registry DIR|FILE] [--out DIR]
                                    Lint, pack and the release record; the upload is refused (no portal yet).
  anim <file.gltf|.glb> [--out FILE] [--fps 30] [--loop] [--name NAME]
  skeleton --model <ModelProjectName>.<FmdbName> [--game DIR] [--out FILE]
                                    A model of your game's skeleton as a glTF (--game: default this game).

  In Node only (the npm package's longshot-mod): shaders, sites port.`;
