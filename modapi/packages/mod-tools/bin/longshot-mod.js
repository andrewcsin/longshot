#!/usr/bin/env node
// longshot-mod: the mod author's command (spec 13): build, test, check, pack, shaders and types exist; dev, lint and publish
// come with the rest of M4 (docs/modding/scripting.md).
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

  build [folder] [--check]
      Compile a TypeScript mod's src/**/*.ts to dist/ (ES modules, one per file), with the mod's own typescript or,
      without it, Node's type stripping (Node 22.13 or later). --check: compare dist/ with a fresh build instead.

  test [folder] [--filter TEXT] [--echo]
      Run the mod's tests (test/*.test.ts or .js) against the fake game: no game, no dump. TypeScript is compiled
      on the fly: no build first. --filter: only tests whose name contains TEXT. --echo: also print the mod's log.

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

  folder: the mod's folder, with mod.json (default: here). Exit 77: a TypeScript mod and no compiler (it says what
  to install).

  dev, lint, publish, add, sites
      Not yet: they come with the rest of M4 (spec 13).`;

function parse(command, rest, flags, valued = []) {
  const out = { modDir: "." };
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
    else
      out.modDir = a;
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
      const o = parse(command, rest, ["--echo"], ["--filter"]);
      const { runTests } = await import("../lib/test-runner.js");
      return await runTests({ modDir: o.modDir, filter: o["--filter"], echo: !!o["--echo"] });
    }
    if (command === "build") {
      const o = parse(command, rest, ["--check"]);
      const { build } = await import("../lib/build.js");
      return await build({ modDir: o.modDir, check: !!o["--check"] });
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
  if (["dev", "lint", "publish", "add", "sites"].includes(command)) {
    console.error(`longshot-mod ${command}: not yet (it comes with the rest of M4); build, test, check, pack, shaders and types exist`);
    return 2;
  }
  console.error(`longshot-mod: unknown command ${command}\n\n${USAGE}`);
  return 2;
}

main(process.argv.slice(2)).then((code) => process.exit(code), (err) => {
  console.error(err.stack ?? String(err));
  process.exit(1);
});
