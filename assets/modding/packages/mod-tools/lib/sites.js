// longshot-mod sites port: an unsafe mod's own hook sites found again in another game build (spec 8.3, 13;
// docs/modding/tools.md). The search is the lift's own code, nx2/hooks.py's signature reader and finder, so a site
// port says found is one the build will find: this runs nx2/mod_sites_port.py of a Longshot checkout with Python
// (3.11 or newer), on images a lift made on this PC from the player's own dump. Nothing is sent anywhere.
//
// The checkout: --longshot <folder>, else LONGSHOT_DIR, else the one this package sits in (assets/modding/packages/mod-tools).
// Python: LONGSHOT_PYTHON, else python3 (python on Windows).

import fs from "node:fs";
import path from "node:path";
import { spawnSync } from "node:child_process";
import { fileURLToPath } from "node:url";

const HERE = path.dirname(fileURLToPath(import.meta.url));
const SCRIPT = path.join("nx2", "mod_sites_port.py");

export function findCheckout(given) {
  for (const c of [given, process.env.LONGSHOT_DIR, path.resolve(HERE, "..", "..", "..", "..", "..")])
    if (c && fs.existsSync(path.join(c, SCRIPT)))
      return path.resolve(c);
  return null;
}

/**
 * longshot-mod sites port [folder] --to IMAGE [--from IMAGE] [--write] [--json] [--longshot DIR]
 * @returns {number} the exit code: 0 every site found, 1 some need a person, 2 it could not run
 */
export function sitesPort({ modDir = ".", to, from, write = false, json = false, longshot, print = (l) => console.log(l) } = {}) {
  if (!to) {
    print("longshot-mod sites port: --to <image> names the build to port to: the image a lift made of it "
      + "(<work>/sa/image, or the work folder)");
    return 2;
  }
  modDir = path.resolve(modDir);
  if (!fs.existsSync(path.join(modDir, "sites.toml"))) {
    print(`longshot-mod sites port: ${modDir} has no sites.toml: only an unsafe mod has sites of its own`);
    return 2;
  }
  const root = findCheckout(longshot);
  if (!root) {
    print("longshot-mod sites port: no Longshot checkout with nx2/mod_sites_port.py: --longshot <folder> or LONGSHOT_DIR "
      + "(the search is the lift's own, in Python)");
    return 2;
  }
  const python = process.env.LONGSHOT_PYTHON ?? (process.platform === "win32" ? "python" : "python3");
  const args = ["-I", path.join(root, SCRIPT), modDir, "--to", path.resolve(to)];
  if (from)
    args.push("--from", path.resolve(from));
  if (write)
    args.push("--write");
  if (json)
    args.push("--json");
  const r = spawnSync(python, args, { encoding: "utf8" });
  if (r.error) {
    print(`longshot-mod sites port: ${python} did not start (${r.error.message}): LONGSHOT_PYTHON names Python 3.11 or newer`);
    return 2;
  }
  for (const l of `${r.stdout}${r.stderr}`.split("\n"))
    if (l)
      print(l);
  return r.status ?? 2;
}
