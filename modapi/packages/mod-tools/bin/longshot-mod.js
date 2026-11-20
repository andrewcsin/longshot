#!/usr/bin/env node
// longshot-mod: the mod author's command (spec 13; docs/modding/scripting.md and docs/modding/tools.md): build, test,
// check, pack, shaders, types, dev, lint, add, publish and sites port.
import { spawnSync } from "node:child_process";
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

  build [folder] [--check] [--source-maps]
      Compile a TypeScript mod's src/**/*.ts (and .tsx) to dist/ (ES modules, one per file), with the mod's own typescript or,
      without it, Node's type stripping (Node 22.13 or later). --check: compare dist/ with a fresh build instead.
      --source-maps (or "sourceMap": true in tsconfig.json): a .js.map beside each built file, which the game and the
      fake game read to name the source's lines in a fault's stack.

  test [folder] [--filter TEXT] [--echo]
      Run the mod's tests (test/*.test.ts or .js) against the fake game: no game, no dump. TypeScript is compiled
      on the fly: no build first. --filter: only tests whose name contains TEXT. --echo: also print the mod's log.
  test [folder] --game <game folder> [--save NAME] [--window]
      Run the same tests in the real game (docs/modding/testing.md): the mod and its tests built (dist/, dist/test/),
      the game started in its test mode (longshot --mod-tests <folder>), which loads the newest save, runs them and
      quits; its results printed as above. --save: the repository save the run starts from (game.loadSave(NAME) runs
      only then). The game runs with no window (HOS_HEADLESS=1) unless --window. Inside a Longshot checkout the run
      goes through scripts/dev.py game-tests (the PC's job queue).

  check [folder]
      Check mod.json and its entry, and the types with tsc --noEmit (the mod's typescript and tsconfig.json).

  pack [folder] [--out FILE] [--with-source] [--no-build]
      Build (a TypeScript mod), then pack mod.json, dist/ and the mod's other files into <owner>.<name>_<version>.lsmod,
      checked against the game's archive rules. src/, tests and the npm and TypeScript files stay out (--with-source
      puts src/ in).

  shaders [folder] [--check]
      Compile the mod's screen effects, every .glsl in its folder, into a .glsl.spv beside each with glslang
      (glslangValidator -V -g -S frag --target-env vulkan1.0; docs/modding/gfx.md). --check: compare each .spv with a
      fresh compile instead. Exit 77: no glslang.

  types [folder]
      Write longshot-env.d.ts beside mod.json from its "requires": with it, TypeScript knows the fields of the
      features the mod requires are never null (the API's Opt<F, T>). Run it again when "requires" changes; build
      and check write it too.

  dev [folder] [--game DIR | --mods DIR] [--once] [--no-types] [--reload] [--no-log]
      Watch the mod, and at each change build it, check its types and copy it into the game's mods folder as
      mods/<owner>/<name>/: a game started with HOS_MODS_DEV=1 reloads it by itself (docs/modding/dev.md). The game:
      --game (its folder), else LONGSHOT_GAME, else "game" in .longshot-mod.json. --mods: the mods folder itself
      (when the game runs with HOS_MODS). --once: one round, no watching. --reload: touch the copy when nothing
      changed, so the game reloads it anyway. --no-log: do not print the game's log lines that name the mod.

  lint [folder]
      What the game, the launcher and the portal would say: the manifest (every problem at once, "multiplayer" for a
      mod with state.write or items.grant among them), the permissions the code uses against those mod.json
      declares, mod: imports against "dependencies", net origins, the game's own files in the package, and budget
      hints. Runs nothing of the mod.

  add <owner/name> [<op> <version>] [folder] [--registry DIR|FILE] [--optional | --hidden]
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

  folder: the mod's folder, with mod.json (default: here). Exit 77: a TypeScript mod and no compiler (it says what
  to install).`;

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

async function main(argv) {
  const [command, ...rest] = argv;
  if (!command || command === "help" || command === "--help" || command === "-h") {
    console.log(USAGE);
    return command ? 0 : 2;
  }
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
      const o = parse(command, rest, ["--check", "--source-maps"]);
      const { build } = await import("../lib/build.js");
      return await build({ modDir: o.modDir, check: !!o["--check"], sourceMaps: o["--source-maps"] ? true : undefined });
    }
    if (command === "shaders") {
      const o = parse(command, rest, ["--check"]);
      const { shaders } = await import("../lib/shaders.js");
      return shaders({ modDir: o.modDir, check: !!o["--check"] });
    }
    if (command === "check") {
      const o = parse(command, rest, []);
      const { check } = await import("../lib/check.js");
      return check({ modDir: o.modDir });
    }
    if (command === "pack") {
      const o = parse(command, rest, ["--with-source", "--no-build"], ["--out"]);
      const { pack } = await import("../lib/pack.js");
      return await pack({ modDir: o.modDir, out: o["--out"], withSource: !!o["--with-source"], noBuild: !!o["--no-build"] });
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
  if (command === "types") {
    if (rest.length > 1 || rest.some((a) => a.startsWith("-"))) {
      console.error(`longshot-mod types: one folder at most, and no options\n\n${USAGE}`);
      return 2;
    }
    const { writeEnvTypes } = await import("../lib/env-types.js");
    const { file, warnings } = writeEnvTypes(rest[0] ?? ".");
    for (const w of warnings)
      console.error(`warning: ${w}`);
    console.log(`wrote ${file}`);
    return 0;
  }
  console.error(`longshot-mod: unknown command ${command}\n\n${USAGE}`);
  return 2;
}

main(process.argv.slice(2)).then((code) => process.exit(code), (err) => {
  console.error(err.stack ?? String(err));
  process.exit(1);
});
