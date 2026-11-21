#!/usr/bin/env node
// longshot-mod: the mod author's command (spec 13; docs/modding/scripting.md and docs/modding/tools.md): test, check,
// pack, shaders, types, dev, lint, add, publish and sites port. There is no build: the game compiles a mod's TypeScript
// as it loads it (lib/compile.js), and so does the fake game.
import { spawnSync } from "node:child_process";
import fs from "node:fs";
import path from "node:path";
import { fileURLToPath } from "node:url";
import vm from "node:vm";

// The fake game runs a mod as ES modules in its own realm, which needs node:vm's SourceTextModule. npm's bin shims
// cannot pass Node a flag on every system, so start again with it.
if (typeof vm.SourceTextModule !== "function") {
  const r = spawnSync(process.execPath,
    ["--experimental-vm-modules", "--disable-warning=ExperimentalWarning", fileURLToPath(import.meta.url),
      ...process.argv.slice(2)],
    { stdio: "inherit" });
  process.exit(r.status ?? 1);
}

const USAGE = `usage: longshot-mod <command> [options]

  where, doctor, new <name>, run, attach, status, reload [id], log [id] [--follow], stop
      The game's own commands (longshot mod <command>: docs/modding/tools.md), run by the game this mod belongs to:
      where everything is, a new mod in the game's mods folder, the game in its Dev profile with the control bridge,
      its mods' state, a reload, a mod's log. --game DIR names the game.

  test [folder] [--filter TEXT] [--echo]
      Run the mod's tests (test/*.test.ts or .js) against the fake game: no game, no dump, no build. The fake game
      runs src/ as the game does, each TypeScript module compiled as it loads with oxc-transform (the game's compiler,
      oxc, as an npm package: @longshot/mod-tools brings it). Types are not checked: check does that. --filter: only
      tests whose name contains TEXT. --echo: also print the mod's log.
  test [folder] --game <game folder> [--save NAME] [--window]
      Run the same tests in the real game (docs/modding/testing.md): the game started in its test mode (longshot
      --mod-tests <folder>), which compiles the mod's src/ and test/ itself as it loads them (no build), loads the
      newest save, runs them and quits; its results printed as above. --save: the repository save the run starts from
      (game.loadSave(NAME) runs only then). The game runs with no window (HOS_HEADLESS=1) unless --window. Inside a
      Longshot checkout the run goes through scripts/dev.py game-tests (the PC's job queue).

  check [folder]
      Check mod.json and its entry, that its modules compile and link as the game's, and the types with tsc --noEmit
      (TypeScript 7: the mod's own in node_modules, else LONGSHOT_TSC, else one on the PATH; and its tsconfig.json).
      Nothing needs it to run a mod; every mod should pass it.

  pack [folder] [--out FILE]
      Pack mod.json, src/ (the game compiles it), a library's mod.d.ts and the mod's other files into
      <owner>.<name>_<version>.lsmod, checked against the game's archive rules. Tests and the npm and TypeScript
      project files stay out.

  shaders [folder] [--check]
      Compile the mod's screen effects, every .glsl in its folder, into a .glsl.spv beside each with glslang
      (glslangValidator -V -g -S frag --target-env vulkan1.0; docs/modding/gfx.md). --check: compare each .spv with a
      fresh compile instead. Exit 77: no glslang.

  types [folder] [--game DIR]
      Write longshot-env.d.ts beside mod.json from its "requires": with it, TypeScript knows the fields of the
      features the mod requires are never null (the API's Opt<F, T>). Run it again when "requires" changes; check
      and dev write it too. A library (mod.json's "exports") also gets mod.d.ts, its published declarations (with
      tsc), which pack carries and a dependent includes. --game: also read the actor components of the game at DIR (a
      dump's folder, its romfs, or a runtime's) into longshot-components.d.ts and .json: content.actor's "components"
      typed, and checked by the fake game; and its behaviour trees' node classes into longshot-ainb-schema.txt: what
      content.tree's new nodes ("add") are checked by in the fake game. Made of your own game files: never commit or
      ship them (.gitignore them; pack leaves them out).

  anim <file.gltf|.glb> [--out FILE] [--fps 30] [--loop] [--name NAME]
      Write the glTF's animations (each one named, its channels moving bones by their nodes' names) as an animation
      file the game reads (<file>.anim.bfres: the curves only, sampled at --fps), for content.actor's "animations"
      (docs/modding/assets.md). --loop: marked looping.
  skeleton --game DIR --model <ModelProjectName>.<FmdbName> [--out FILE]
      Write the skeleton of a model of your own game as a glTF (its bones, their names and rest poses), to animate
      against. Made of your game's files: never commit or ship it (pack leaves *.skeleton.gltf out).
  dev [folder] [--game DIR | --mods DIR] [--once] [--no-types] [--reload] [--no-log]
      Watch the mod, and at each change check that it compiles, check its types and copy it into the game's mods folder as
      mods/<owner>/<name>/: the game reloads it by itself, dev mode or not (docs/modding/dev.md). The game:
      --game (its folder), else LONGSHOT_GAME, else "game" in .longshot-mod.json. --mods: the mods folder itself
      (when the game runs with HOS_MODS). --once: one round, no watching. --reload: touch the copy when nothing
      changed, so the game reloads it anyway. --no-log: do not print the game's log lines that name the mod.

  lint [folder]
      What the game, the launcher and the portal would say: the manifest (every problem at once, "multiplayer" for a
      mod with state.write or items.grant among them), the permissions the code uses against those mod.json
      declares, mod: imports against "dependencies", net origins, the game's own files in the package, and budget
      hints. Runs nothing of the mod.

  add "<owner/name>[ <op> <version>]" [folder] [--registry DIR|FILE] [--optional | --hidden]
      Add another mod as a dependency: the newest published release for the mod's API that fits, from the registry
      (a local index until the portal exists: --registry, LONGSHOT_MOD_REGISTRY or "registry" in .longshot-mod.json).
      Writes mod.json's "dependencies", package.json's "longshotDependencies", a library's declarations into
      types/<owner>/<name>.d.ts and longshot-lock.json.

  publish [folder] [--dry-run] [--registry DIR|FILE] [--out DIR]
      Lint, pack into .longshot/publish/, and write the release record (hash, size, permissions and their change,
      what the portal's review will be). The upload is refused: the portal and its signing are not there yet (M12).
      --dry-run: stop before the upload, exit 0.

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

// The commands that need the game (where, doctor, new, run, attach, status, reload, log, stop) are the game's own,
// `longshot mod <command>` (lib/game-cli.js, run by the game exe from its sdk/): forwarded to the game this mod's
// folder belongs to (--game, LONGSHOT_GAME, the mods folder the mod is in, .longshot-mod.json, the launcher's default
// build), or run here in Node when no such game has them (a checkout).
const GAME_COMMANDS = new Set(["where", "doctor", "new", "run", "attach", "status", "reload", "log", "stop"]);

async function forward(command, rest) {
  const { findGame, exeOf } = await import("../lib/game-find.js");
  const at = rest.indexOf("--game");
  const g = findGame({ game: at >= 0 ? rest[at + 1] : undefined, modDir: process.cwd() });
  const exe = g ? exeOf(g.folder) : null;
  if (exe && fs.existsSync(exe) && fs.existsSync(path.join(g.folder, "sdk", "tools", "lib", "game-cli.js"))) {
    // (the game's exe knows its own folder: --game is not passed on)
    const own = at >= 0 ? [...rest.slice(0, at), ...rest.slice(at + 2)] : rest;
    const r = spawnSync(exe, ["mod", command, ...own], { stdio: "inherit" });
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
  if (GAME_COMMANDS.has(command)) return forward(command, rest);
  try {
    if (command === "test") {
      const o = parse(command, rest, ["--echo", "--window"], ["--filter", "--game", "--save"]);
      if (o["--game"] !== undefined || o["--save"] !== undefined || o["--window"]) {
        if (o["--filter"] !== undefined || o["--echo"])
          throw new UsageError("longshot-mod test --game: --filter and --echo are the fake game's (the game runs every test)");
        if (o["--game"] === undefined)
          throw new UsageError("longshot-mod test: --save and --window go with --game <game folder>");
        if (o["--save"] !== undefined && !/^[a-z0-9-]+$/.test(o["--save"]))
          throw new UsageError("longshot-mod test --save: a repository save's name (a-z, 0-9 and -: kokiri-start)");
        const { runGameTests } = await import("../lib/game-test.js");
        return await runGameTests({ modDir: o.modDir, game: o["--game"], save: o["--save"], window: !!o["--window"] });
      }
      const { runTests } = await import("../lib/test-runner.js");
      return await runTests({ modDir: o.modDir, filter: o["--filter"], echo: !!o["--echo"] });
    }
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
    if (command === "check") {
      const o = parse(command, rest, []);
      const { check } = await import("../lib/check.js");
      return await check({ modDir: o.modDir });
    }
    if (command === "pack") {
      const o = parse(command, rest, [], ["--out"]);
      const { pack } = await import("../lib/pack.js");
      return await pack({ modDir: o.modDir, out: o["--out"] });
    }
    if (command === "dev") {
      const o = parse(command, rest, ["--once", "--no-types", "--reload", "--no-log"], ["--game", "--mods"]);
      const { dev } = await import("../lib/dev.js");
      return await dev({ modDir: o.modDir, game: o["--game"], mods: o["--mods"], once: !!o["--once"],
        types: !o["--no-types"], reload: !!o["--reload"], log: !o["--no-log"] });
    }
    if (command === "lint") {
      const o = parse(command, rest, []);
      const { lint } = await import("../lib/lint.js");
      return lint({ modDir: o.modDir });
    }
    if (command === "add") {
      const o = parse(command, rest, ["--optional", "--hidden"], ["--registry"]);
      if (o._.length < 1 || o._.length > 2)
        throw new UsageError("longshot-mod add: one mod (owner/name, a version after it in the same argument if you "
          + "want one), and the folder at most");
      if (o["--optional"] && o["--hidden"])
        throw new UsageError("longshot-mod add: --optional or --hidden, not both");
      const { add } = await import("../lib/add.js");
      return await add({ spec: o._[0], modDir: o._[1] ?? ".", registry: o["--registry"], optional: !!o["--optional"],
        hidden: !!o["--hidden"] });
    }
    if (command === "publish") {
      const o = parse(command, rest, ["--dry-run"], ["--registry", "--out"]);
      const { publish } = await import("../lib/publish.js");
      return await publish({ modDir: o.modDir, dryRun: !!o["--dry-run"], registry: o["--registry"], out: o["--out"] });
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
  if (command === "anim") {   // (a glTF's animations as an animation file of the game's: lib/assets.js)
    let o;
    try {
      o = parse(command, rest, ["--loop"], ["--out", "--fps", "--name"]);
      if (o._.length !== 1)
        throw new Error("longshot-mod anim: one glTF file");
    } catch (err) {
      console.error(`${err.message}\n\n${USAGE}`);
      return 2;
    }
    const { readGltf, sampleGltf, writeAnimFile } = await import("../lib/assets.js");
    const file = o._[0], fps = o["--fps"] ? Number(o["--fps"]) : 30;
    const out = o["--out"] ?? file.replace(/\.(gltf|glb)$/i, "") + ".anim.bfres";
    try {
      const anims = sampleGltf(readGltf(file), { fps, file });
      const name = o["--name"] ?? path.basename(out).replace(/\.anim\.bfres(\.zs)?$/, "");
      fs.writeFileSync(out, writeAnimFile(anims, { name, loop: !!o["--loop"] }));
      console.log(`wrote ${out}: ${anims.map((a) => `${a.name} (${a.frames} frames, ${a.bones.length} bones)`).join(", ")}`);
      return 0;
    } catch (err) {
      console.error(`longshot-mod anim: ${err.message}`);
      return 1;
    }
  }
  if (command === "skeleton") {   // (a model's skeleton of the author's own game, as a glTF to animate: never shipped)
    let o;
    try {
      o = parse(command, rest, [], ["--game", "--model", "--out"]);
      if (!o["--game"] || !o["--model"])
        throw new Error("longshot-mod skeleton: --game DIR and --model <ModelProjectName>.<FmdbName>");
    } catch (err) {
      console.error(`${err.message}\n\n${USAGE}`);
      return 2;
    }
    const { skeletonOf } = await import("../lib/assets.js");
    try {
      const json = await skeletonOf(o["--game"], o["--model"]);
      const out = o["--out"] ?? `${o["--model"]}.skeleton.gltf`;
      fs.writeFileSync(out, JSON.stringify(json, null, 1) + "\n");
      console.log(`wrote ${out}: ${json.nodes.length} bones (made of your own game's model: do not commit or ship it)`);
      return 0;
    } catch (err) {
      console.error(`longshot-mod skeleton: ${err.message}`);
      return err.name === "NoCompilerError" ? 77 : 1;
    }
  }
  if (command === "types") {
    let o;
    try {
      o = parse(command, rest, [], ["--game"]);
    } catch (err) {
      console.error(`${err.message}\n\n${USAGE}`);
      return 2;
    }
    if (o._.length > 1) {
      console.error(`longshot-mod types: one folder at most\n\n${USAGE}`);
      return 2;
    }
    const { writeEnvTypes } = await import("../lib/env-types.js");
    const { readManifest } = await import("../lib/fake-game.js");
    const { writeModDeclarations } = await import("../lib/declarations.js");
    const { file, warnings } = writeEnvTypes(o.modDir);
    for (const w of warnings)
      console.error(`warning: ${w}`);
    console.log(`wrote ${file}`);
    const decl = writeModDeclarations(o.modDir, readManifest(o.modDir).manifest);
    for (const p of decl.problems)
      console.error(`not ok - ${p}`);
    if (decl.skipped)
      console.error(`warning: ${decl.skipped}`);
    if (decl.file)
      console.log(`wrote ${decl.file}`);
    if (o["--game"]) {
      const { writeComponentTypes } = await import("../lib/components.js");
      try {
        const r = writeComponentTypes(o.modDir, o["--game"]);
        console.log(`wrote ${r.files.join(" and ")}: ${r.types} component types of ${r.actors} actors (your game's files: `
          + "do not commit or ship them)");
      } catch (err) {
        console.error(`longshot-mod types --game: ${err.message}`);
        return err.name === "NoCompilerError" ? 77 : 1;
      }
      const { writeTreeSchema } = await import("../lib/ainb.js");
      try {
        const r = writeTreeSchema(o.modDir, o["--game"]);
        console.log(`wrote ${r.file}: ${r.classes} node classes a tree's new nodes may be, of ${r.trees} trees (your game's `
          + "files: do not commit or ship it)");
      } catch (err) {
        console.error(`longshot-mod types --game: the tree schema: ${err.message}`);
        return err.name === "NoCompilerError" ? 77 : 1;
      }
    }
    return decl.problems.length ? 1 : 0;
  }
  console.error(`longshot-mod: unknown command ${command}\n\n${USAGE}`);
  return 2;
}

main(process.argv.slice(2)).then((code) => process.exit(code), (err) => {
  console.error(err.stack ?? String(err));
  process.exit(1);
});
