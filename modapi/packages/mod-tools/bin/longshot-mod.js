#!/usr/bin/env node
// longshot-mod: the mod author's command (spec 13). Only `test` and `types` exist yet; dev, lint, pack and publish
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

  test [folder] [--filter TEXT] [--echo]
      Run the mod's tests (test/*.test.js) against the fake game: no game, no dump.
      folder: the mod's folder, with mod.json (default: here). --filter: only tests whose name contains TEXT.
      --echo: also print the mod's log lines.

  types [folder]
      Write longshot-env.d.ts beside mod.json from its "requires": with it, TypeScript knows the fields of the
      features the mod requires are never null (the API's Opt<F, T>). Run it again when "requires" changes.

  dev, lint, pack, publish, add, sites
      Not yet: they come with the rest of M4 (spec 13).`;

async function main(argv) {
  const [command, ...rest] = argv;
  if (!command || command === "help" || command === "--help" || command === "-h") {
    console.log(USAGE);
    return command ? 0 : 2;
  }
  if (command === "test") {
    let modDir = ".";
    let filter;
    let echo = false;
    for (let i = 0; i < rest.length; i++) {
      if (rest[i] === "--filter")
        filter = rest[++i];
      else if (rest[i] === "--echo")
        echo = true;
      else if (rest[i].startsWith("-")) {
        console.error(`longshot-mod test: unknown option ${rest[i]}\n\n${USAGE}`);
        return 2;
      } else
        modDir = rest[i];
    }
    const { runTests } = await import("../lib/test-runner.js");
    return runTests({ modDir, filter, echo });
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
  if (["dev", "lint", "pack", "publish", "add", "sites"].includes(command)) {
    console.error(`longshot-mod ${command}: not yet (it comes with the rest of M4); only "test" and "types" exist`);
    return 2;
  }
  console.error(`longshot-mod: unknown command ${command}\n\n${USAGE}`);
  return 2;
}

main(process.argv.slice(2)).then((code) => process.exit(code), (err) => {
  console.error(err.stack ?? String(err));
  process.exit(1);
});
