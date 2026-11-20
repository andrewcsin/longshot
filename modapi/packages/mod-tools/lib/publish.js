// longshot-mod publish: a release of the mod, as the portal will take it (spec 15.3, 15.4; docs/modding/tools.md).
//
// What it does today, all on this PC:
//
//  1. lint (lib/lint.js): a release with a problem is not made;
//  2. pack (lib/pack.js) into .longshot/publish/<owner>.<name>_<version>.lsmod;
//  3. the release record beside it, <owner>.<name>_<version>.release.json: the entry the index's releases.json will
//     hold (version, api, package name, sha256, size, the manifest, the library's declarations and their hash), with
//     what the portal's checks will say of it: the permissions and their change from the last release in the registry,
//     whether it goes out on the automatic checks or waits for a person (15.4's table), the licence rule;
//  4. the upload: refused. The portal and the signing keys are milestone M12 and do not exist; portalUpload()
//     (lib/registry.js) is where the client goes. --dry-run stops before it and exits 0.
//
// A release that the registry already has (the same version or a newer one) is refused, as the portal will refuse it.

import fs from "node:fs";
import path from "node:path";
import { schema } from "./fake-game.js";
import { lintMod } from "./lint.js";
import { pack } from "./pack.js";
import { compareVersions, openRegistry, parseVersion, portalUpload, registryLocation, sha256 } from "./registry.js";

export const PUBLISH_DIR = path.join(".longshot", "publish");

const UNSAFE = (p) => p === "hooks.unsafe" || p === "exefs" || p === "native" || p.startsWith("memory.");
const RISK = new Map(schema.permissions.map((p) => [p.name, p.risk]));
// a licence a mod built into the game may carry (GPL-compatible; SPDX ids)
const GPL_COMPATIBLE = /^(GPL-[23]\.0(-only|-or-later)?|LGPL-(2\.1|3\.0)(-only|-or-later)?|AGPL-3\.0(-only|-or-later)?|MIT|ISC|BSD-[23]-Clause|Apache-2\.0|MPL-2\.0|Zlib|CC0-1\.0|Unlicense|0BSD)$/;

/** Whether a permission is "medium or higher" for the portal's review rule (one the schema does not rate counts as such). */
const weighty = (p) => p === "net:*" || p === "net.lan" || (RISK.has(p) ? RISK.get(p) !== "low" : !p.startsWith("net:"));

/**
 * What the portal's review would make of this release (spec 15.4).
 * @returns {{review: "automatic" | "person", why: string[]}}
 */
export function reviewOf(manifest, files, previous) {
  const why = [];
  const perms = [...(manifest.permissions ?? []), ...(manifest.optionalPermissions ?? [])];
  if (files.some((f) => f.split("/")[0] === "romfs") || perms.includes("romfs.provide"))
    why.push("it carries replacement game files (romfs/ or romfs.provide): a person approves every release");
  const unsafe = perms.filter(UNSAFE);
  if (unsafe.length || files.some((f) => /^(exefs|cheats|native)\//.test(f)) || manifest.sites)
    why.push(`it is unsafe (${[...unsafe, ...(manifest.sites ? ["sites"] : []),
      ...["exefs", "cheats", "native"].filter((d) => files.some((f) => f.startsWith(d + "/"))).map((d) => d + "/")]
      .join(", ")}): a person approves every release`);
  if (previous) {
    const before = new Set([...(previous.permissions ?? []), ...(previous.optionalPermissions ?? [])]);
    const added = perms.filter((p) => !before.has(p) && weighty(p));
    if (added.length)
      why.push(`it adds ${added.join(", ")}, which the last release did not have: a person approves this release`);
  } else {
    const strong = perms.filter((p) => p === "net:*" || p === "net.lan");
    if (strong.length)
      why.push(`its first release asks for ${strong.join(", ")}: a person approves it`);
  }
  return { review: why.length ? "person" : "automatic", why };
}

/**
 * longshot-mod publish [folder] [--dry-run] [--registry DIR|FILE] [--out DIR]
 * @returns {Promise<number>} the exit code
 */
export async function publish({ modDir = ".", dryRun = false, registry, out, print = (l) => console.log(l) } = {}) {
  modDir = path.resolve(modDir);
  const lint = lintMod(modDir);
  for (const l of lint.errors)
    print(`not ok - ${l}`);
  for (const l of lint.warnings)
    print(`warning: ${l}`);
  if (lint.errors.length || !lint.manifest) {
    print(`not published: lint found ${lint.errors.length} problem${lint.errors.length === 1 ? "" : "s"} (above)`);
    return 1;
  }
  const manifest = lint.manifest;
  const problems = [];
  if (manifest.id.startsWith("local/"))
    problems.push(`"id": the owner "local" is for mods never published: the portal takes a release under the name of `
      + `the account that publishes it (spec 5.1)`);
  if (typeof manifest.license !== "string" || !manifest.license.trim())
    problems.push(`"license": the portal takes no release without one`);
  const builtIn = manifest.sites || (manifest.permissions ?? []).some((p) => p === "hooks.unsafe" || p === "exefs")
    || fs.existsSync(path.join(modDir, "exefs"));
  if (builtIn && !GPL_COMPATIBLE.test(String(manifest.license ?? "")))
    problems.push(`"license": "${manifest.license}": a mod built into the game (sites, ExeFS patches, code modules) `
      + `carries a GPL-compatible licence (spec 15.4)`);

  // the last release the registry has, for the version rule and the permissions' change
  let previous = null;
  let regWhere = null;
  const where = registryLocation(modDir, registry);
  if (where) {
    try {
      const reg = await openRegistry(where);
      regWhere = reg.where;
      const releases = reg.index.mods[manifest.id]?.releases ?? [];
      const mine = parseVersion(manifest.version);
      const newest = releases.map((r) => ({ r, v: parseVersion(r.version) })).sort((a, b) => compareVersions(b.v, a.v))[0];
      if (newest && compareVersions(mine, newest.v) <= 0)
        problems.push(`"version": ${manifest.version} is not newer than ${newest.r.version}, the registry's last `
          + `release: a version is published once`);
      if (newest)
        previous = newest.r.manifest ?? null;
    } catch (err) {
      print(`warning: the registry was not read (${err.message.split("\n")[0]}): the version and the permissions' `
        + `change are not checked against the last release`);
    }
  }
  if (problems.length) {
    for (const p of problems)
      print(`not ok - mod.json: ${p}`);
    print("not published");
    return 1;
  }

  const outDir = path.resolve(out ?? path.join(modDir, PUBLISH_DIR));
  fs.mkdirSync(outDir, { recursive: true });
  const base = `${manifest.id.replace("/", ".")}_${manifest.version}`;
  const pkgPath = path.join(outDir, `${base}.lsmod`);
  const packed = [];
  const code = await pack({ modDir, out: pkgPath, print: (l) => (l.startsWith("  ") ? packed.push(l.trim()) : print(l)) });
  if (code)
    return code;
  const buf = fs.readFileSync(pkgPath);
  const decl = path.join(modDir, "mod.d.ts");   // (a library's declarations: longshot-mod types writes them)
  const types = Array.isArray(manifest.exports) && manifest.exports.length && fs.existsSync(decl) ? fs.readFileSync(decl) : null;
  if (types)
    fs.writeFileSync(path.join(outDir, `${base}.d.ts`), types);
  const review = reviewOf(manifest, packed, previous);
  const perms = [...(manifest.permissions ?? []), ...(manifest.optionalPermissions ?? [])];
  const before = previous ? new Set([...(previous.permissions ?? []), ...(previous.optionalPermissions ?? [])]) : null;
  const release = {
    id: manifest.id,
    version: manifest.version,
    api: manifest.api,
    package: `${base}.lsmod`,
    sha256: sha256(buf),
    size: buf.length,
    ...(types ? { types: `${base}.d.ts`, typesSha256: sha256(types) } : {}),
    files: packed,
    permissions: perms,
    ...(before ? { permissionsAdded: perms.filter((p) => !before.has(p)),
      permissionsRemoved: [...before].filter((p) => !perms.includes(p)) } : {}),
    review: review.review,
    reviewWhy: review.why,
    signature: null,   // (the portal's signing keys are M12: an unsigned release)
    manifest,
  };
  const recordPath = path.join(outDir, `${base}.release.json`);
  fs.writeFileSync(recordPath, JSON.stringify(release, null, 2) + "\n");
  print(`${manifest.id} ${manifest.version}: ${release.package}, ${release.size} bytes, sha256 ${release.sha256}`);
  print(`  the release record: ${recordPath}`);
  if (before)
    print(`  permissions against ${regWhere}'s last release: ${release.permissionsAdded.length ? `+${release.permissionsAdded.join(" +")}` : "none added"}`
      + `${release.permissionsRemoved.length ? `, -${release.permissionsRemoved.join(" -")}` : ""}`);
  print(`  review: ${review.review === "automatic" ? "the automatic checks alone (spec 15.4)" : review.why.join("; ")}`);
  if (dryRun) {
    print("dry run: nothing uploaded");
    return 0;
  }
  try {
    await portalUpload(release, pkgPath);
  } catch (err) {
    if (err?.name !== "PortalNotThereError")
      throw err;
    print(`not uploaded: ${err.message}`);
    print("The package and its record are ready above; --dry-run makes them without this message.");
    return 1;
  }
  return 0;
}
