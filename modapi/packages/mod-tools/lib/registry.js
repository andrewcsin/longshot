// The mod portal's index, as the author's tools read it (spec 15.2; docs/modding/tools.md, "The registry"). The
// portal is milestone M12 and does not exist yet: this is its interface, read from a local folder or file today, with
// the network side behind portalFetch() and portalUpload(), which refuse until it does.
//
// The index is one JSON document, what the index repository's CI will publish as index.json:
//
//   { "format": 1,
//     "mods": {
//       "mooki/item-names": {
//         "summary": "Item names in every language",                    (optional)
//         "releases": [
//           { "version": "2.1.0", "api": "0.1",
//             "package": "packages/mooki.item-names_2.1.0.lsmod",       a path relative to the index, or a URL
//             "sha256": "<64 hex>", "size": 12345,                        of the package
//             "types": "types/mooki/item-names/2.1.0/mod.d.ts",          a library's published declarations (its
//             "typesSha256": "<64 hex>",                                  dist/mod.d.ts), when it "exports"
//             "manifest": { ...the release's mod.json... },
//             "review": "published" } ] } } }                            or "waiting" (for a person) or "withdrawn"
//
// A release under review or withdrawn is never chosen. The portal's index will be signed (15.2); a local one is the
// author's own and carries no signature, so none is checked here (signing keys are M12 too).

import fs from "node:fs";
import path from "node:path";
import crypto from "node:crypto";

export const INDEX_FORMAT = 1;

export class PortalNotThereError extends Error {
  constructor(what) {
    super(`${what}: the mod portal does not exist yet (it is milestone M12 of the Modding API plan), so nothing is `
      + "sent to or fetched from it. For now --registry names a local index (a folder with index.json, or the file "
      + "itself): docs/modding/tools.md");
    this.name = "PortalNotThereError";
  }
}

/**
 * The portal's HTTP client, for when it exists: GET of a path of the portal (index.json, a package, a .d.ts).
 * @returns {Promise<Buffer>}
 */
export async function portalFetch(url) {
  throw new PortalNotThereError(`fetching ${url}`);
}

/**
 * The upload of a release to the portal, for when it exists (spec 15.3: it opens the index's pull request for the
 * account that signs in). `release` is the record publish writes; `packagePath` the .lsmod.
 * @returns {Promise<{url: string}>}
 */
export async function portalUpload(release, packagePath) {
  throw new PortalNotThereError(`publishing ${release.id} ${release.version}`);
}

export const sha256 = (buf) => crypto.createHash("sha256").update(buf).digest("hex");

const isUrl = (s) => /^[a-z][a-z0-9+.-]*:\/\//i.test(s);

/**
 * Where a registry is: --registry, else LONGSHOT_MOD_REGISTRY, else the mod's .longshot-mod.json "registry". Once the
 * portal exists its address is the default; until then there is none, and the caller says so (PortalNotThereError).
 * @returns {string | null}
 */
export function registryLocation(modDir, given) {
  if (given)
    return given;
  if (process.env.LONGSHOT_MOD_REGISTRY)
    return process.env.LONGSHOT_MOD_REGISTRY;
  const local = readLocalConfig(modDir);
  if (typeof local.registry === "string")
    return path.resolve(modDir, local.registry);
  return null;
}

/** The mod folder's own settings for the tools, .longshot-mod.json (a dot file: never packed, never watched). */
export function readLocalConfig(modDir) {
  try {
    const v = JSON.parse(fs.readFileSync(path.join(modDir, ".longshot-mod.json"), "utf8"));
    return v && typeof v === "object" && !Array.isArray(v) ? v : {};
  } catch {
    return {};
  }
}

/** A registry: { where, index, read(ref) -> Buffer }. A URL goes through portalFetch (which refuses for now). */
export async function openRegistry(location) {
  if (isUrl(location)) {
    if (!/^https:\/\//.test(location))
      throw new Error(`${location}: a registry is reached over https:// only`);
    const base = location.replace(/\/?$/, "/");
    const index = parseIndex(await portalFetch(new URL("index.json", base).href), location);
    return { where: location, index, read: (ref) => portalFetch(new URL(ref, base).href) };
  }
  let file = path.resolve(location);
  if (fs.existsSync(file) && fs.statSync(file).isDirectory())
    file = path.join(file, "index.json");
  let text;
  try {
    text = fs.readFileSync(file);
  } catch (err) {
    throw new Error(`${file}: ${err.code === "ENOENT" ? "no such registry index" : err.message}`);
  }
  const index = parseIndex(text, file);
  const root = path.dirname(file);
  return {
    where: file,
    index,
    read: async (ref) => {
      if (isUrl(ref))
        return portalFetch(ref);
      const p = path.resolve(root, ref);
      const rel = path.relative(root, p);
      if (rel.startsWith("..") || path.isAbsolute(rel))
        throw new Error(`${file}: "${ref}" is outside the registry's folder`);
      return fs.readFileSync(p);
    },
  };
}

/** The index's text checked: its format and the shape of each release. */
export function parseIndex(text, where = "index.json") {
  let doc;
  try {
    doc = JSON.parse(String(text));
  } catch (err) {
    throw new Error(`${where}: not JSON (${err.message})`);
  }
  if (!doc || doc.format !== INDEX_FORMAT || typeof doc.mods !== "object" || Array.isArray(doc.mods))
    throw new Error(`${where}: not a mod index of format ${INDEX_FORMAT} ({ "format": 1, "mods": { ... } })`);
  for (const [id, mod] of Object.entries(doc.mods)) {
    if (!mod || !Array.isArray(mod.releases))
      throw new Error(`${where}: ${id} has no "releases" list`);
    for (const r of mod.releases)
      if (!r || typeof r.version !== "string" || !parseVersion(r.version) || typeof r.sha256 !== "string"
        || !/^[0-9a-f]{64}$/.test(r.sha256) || typeof r.package !== "string")
        throw new Error(`${where}: ${id}: a release needs "version", "package" and "sha256"`);
  }
  return doc;
}

// ---- versions, as docs/modding/manifest.md writes them ----

/** "1.2.0" (or, in a dependency, "1.2" or "1") -> [1, 2, 0], or null. */
export function parseVersion(text, short = false) {
  const m = /^(0|[1-9]\d{0,4})(?:\.(0|[1-9]\d{0,4}))?(?:\.(0|[1-9]\d{0,4}))?$/.exec(String(text));
  if (!m || (!short && m[3] === undefined) || m.slice(1).some((x) => x !== undefined && Number(x) > 65535))
    return null;
  return [Number(m[1]), Number(m[2] ?? 0), Number(m[3] ?? 0)];
}

export function compareVersions(a, b) {
  for (let i = 0; i < 3; i++)
    if (a[i] !== b[i])
      return a[i] < b[i] ? -1 : 1;
  return 0;
}

/** A dependency string, whole: { prefix, id, op, version } (version [x, y, z] or null), or null when it is not one. */
export function parseDependencyFull(text) {
  const m = /^\s*(\(\?\)|\?|!|~)?\s*([a-z0-9][a-z0-9._-]*\/[a-z0-9][a-z0-9._-]*)\s*(?:(<=|>=|<|>|=)\s*([0-9.]+))?\s*$/.exec(String(text));
  if (!m)
    return null;
  const version = m[4] === undefined ? null : parseVersion(m[4], true);
  if (m[4] !== undefined && !version)
    return null;
  return { prefix: m[1] ?? "", id: m[2], op: m[3] ?? null, version };
}

export function satisfies(version, op, want) {
  if (!op)
    return true;
  const c = compareVersions(version, want);
  return { "<": c < 0, "<=": c <= 0, "=": c === 0, ">=": c >= 0, ">": c > 0 }[op];
}

/** Whether a mod for API `api` runs on API `host`: the same major, and while it is 0 the same minor (spec 14.1). */
export function apiFits(api, host) {
  if (api === undefined)
    return true;
  const [major, minor] = String(api).split(".").map(Number);
  const [hMajor, hMinor] = String(host).split(".").map(Number);
  return major === hMajor && (major === 0 ? minor === hMinor : minor <= hMinor);
}

/**
 * The release of `id` to take: the newest published one whose "api" fits `api` and whose version satisfies op/want.
 * @returns {{release: object} | {why: string}}
 */
export function chooseRelease(index, id, { op = null, want = null, api } = {}) {
  const mod = index.mods[id];
  if (!mod)
    return { why: `${id} is not in the registry` };
  const all = mod.releases.map((r) => ({ r, v: parseVersion(r.version) }));
  const live = all.filter(({ r }) => (r.review ?? "published") === "published");
  if (!live.length)
    return { why: `${id} has no published release (${all.length ? "each is withdrawn or waits for review" : "none at all"})` };
  const fit = live.filter(({ r }) => apiFits(r.api ?? r.manifest?.api, api));
  if (!fit.length)
    return { why: `no release of ${id} is for API ${api} (it has ${[...new Set(live.map(({ r }) => r.api ?? r.manifest?.api))].join(", ")})` };
  const ok = fit.filter(({ v }) => satisfies(v, op, want));
  if (!ok.length)
    return { why: `no release of ${id} for API ${api} is ${op} ${want.join(".")} (newest: ${fit.map(({ r }) => r.version).sort().at(-1)})` };
  ok.sort((a, b) => compareVersions(b.v, a.v));
  return { release: ok[0].r };
}
