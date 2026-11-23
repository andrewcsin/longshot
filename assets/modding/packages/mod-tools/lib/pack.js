// longshot-mod pack: a mod's folder to the package players get, <owner>.<name>_<version>.lsmod (spec 5.5, 13), checked
// against the rules of the game's archive reader (host/mod_archive.c, docs/modding/packages.md) before it is written.
//
// What goes in: mod.json at the root, the mod's sources in src/ (TypeScript as written: the game compiles it as it loads
// it), a library's declarations (mod.d.ts), and the mod's other files (its data, assets, README, LICENSE). What stays
// out: tests (test/, tests/, and *.test.ts files under src/), declaration files under src/, node_modules, dot files,
// the npm and TypeScript project files, and packages already made. A folder holding longshot mod data's output (the player's game's
// names: lib/game-data-mark.js) is not packed at all. A plain zip, deflate or stored, names in UTF-8, no
// time stamps (every entry says 1980-01-01, so the same files make the same package).

import fs from "node:fs";
import path from "node:path";
import { deflateRaw } from "./deflate.js";
import { readManifest } from "./manifest.js";
import { listFiles } from "./compile.js";
import { gameDataFiles, gameDataProblem } from "./game-data-mark.js";

// Top-level names that are the author's tools, not the mod.
const LEFT_OUT = new Set(["test", "tests", "node_modules", "package.json", "package-lock.json", "npm-shrinkwrap.json",
  "yarn.lock", "pnpm-lock.yaml", "bun.lockb", "tsconfig.json", "longshot-env.d.ts",
  // (mise's: the Node the author's tools run on)
  "mise.toml", "mise.local.toml",
  // (longshot-mod add's: other mods' declarations and the versions taken, the author's, not the mod's)
  "types", "longshot-lock.json",
  // (longshot-mod types --game's: made of the player's own game files, which never ship)
  "longshot-components.d.ts", "longshot-components.json",
  "longshot-ainb-schema.txt",
  // (longshot mod new's: the coding agent's instructions for the author, not for the player)
  "AGENTS.md", "CLAUDE.md"]);
const ARCHIVE = /\.(zip|lsmod|7z|rar|tar|tgz|tar\.gz|tar\.xz|tar\.zst|tar\.bz2|txz|tbz2?|jar|cab|apk|war|ear|xpi|crx|iso|dmg)$/i;

/** The files a package of the mod holds: [{name, file}], name relative with "/". */
export function packFiles(modDir) {
  const out = [];
  for (const file of listFiles(modDir)) {
    const name = path.relative(modDir, file).split(path.sep).join("/");
    const top = name.split("/")[0];
    if (LEFT_OUT.has(top))
      continue;
    if (top === "src" && (/\.test\.[mc]?[jt]sx?$/.test(name) || /\.d\.[mc]?ts$/.test(name)))
      continue;   // (a test, or types only: nothing the game loads)
    if (/^tsconfig\..*\.json$/.test(top) || /\.tsbuildinfo$/.test(name) || /\.lsmod$/i.test(name))
      continue;
    if (/\.skeleton\.gltf$/i.test(name))
      continue;   // (longshot-mod skeleton's: made of the author's own game's model, which never ships)
    out.push({ name, file });
  }
  return out;
}

const DEVICE = /^(con|prn|aux|nul|com[0-9¹²³]|lpt[0-9¹²³]|conin\$|conout\$)(\..*)?$/i;
// Combining marks, zero-width and direction characters, conjoining Hangul jamo (as the reader refuses them).
const INVISIBLE = /[\p{M}​-‏‪-‮⁠-⁤⁦-⁯﻿ᄀ-ᇿꥠ-꥿ힰ-퟿]/u;

/** Why the game's archive reader would refuse this entry name, or null. The messages are the reader's. */
export function nameProblem(name) {
  if (!name || name === "/")
    return "an entry with no name";
  if (/[\u0000-\u001f\u007f-\u009f]/.test(name))
    return "a control character in a name";
  if (Buffer.byteLength(name, "utf8") > 1024)
    return "a name longer than 1024 bytes";
  if (name.startsWith("/") || /^[A-Za-z]:/.test(name))
    return `an absolute name: ${name}`;
  if (name.includes("\\"))
    return `a backslash in ${name}`;
  if (name.includes(":"))
    return `a ':' (a drive or a stream) in ${name}`;
  if (/[<>"|?*]/.test(name))
    return `a character Windows refuses in ${name}`;
  for (const part of name.split("/")) {
    if (part === "")
      return `an empty part in ${name}`;
    if (part === "." || part === "..")
      return `a "." or ".." part in ${name}`;
    if (Buffer.byteLength(part, "utf8") > 255)
      return `a part longer than 255 bytes in ${name}`;
    if (/[. ]$/.test(part))
      return `a part that ends with a dot or a space in ${name}`;
    if (DEVICE.test(part))
      return `a Windows device name in ${name}`;
    if (/~[0-9]+$/.test(part.replace(/\.[^.]*$/, "")))
      return `a part like a Windows short name (~1) in ${name}`;
    if (INVISIBLE.test(part) || part.normalize("NFC") !== part)
      return `a combining mark or an invisible character in ${name}`;
  }
  if (ARCHIVE.test(name))
    return `an archive inside the archive: ${name}`;
  return null;
}

const CRC_TABLE = (() => {
  const t = new Uint32Array(256);
  for (let n = 0; n < 256; n++) {
    let c = n;
    for (let k = 0; k < 8; k++)
      c = c & 1 ? 0xedb88320 ^ (c >>> 1) : c >>> 1;
    t[n] = c >>> 0;
  }
  return t;
})();

function crc32(buf) {
  let c = 0xffffffff;
  for (let i = 0; i < buf.length; i++)
    c = CRC_TABLE[(c ^ buf[i]) & 0xff] ^ (c >>> 8);
  return (c ^ 0xffffffff) >>> 0;
}

/** A zip of [{name, data}], as the reader takes it: deflate or stored, UTF-8 names, one disk, no Zip64. */
export function makeZip(entries) {
  if (entries.length > 50000)
    throw new Error("more than 50000 entries");
  const locals = [];
  const central = [];
  let offset = 0;
  const DOS_DATE = (0 << 9) | (1 << 5) | 1;   // 1980-01-01, 00:00
  for (const { name, data } of entries) {
    if (data.length >= 0xffffffff)
      throw new Error(`${name}: 4 GiB or more (this packer writes no Zip64)`);
    const nameBuf = Buffer.from(name, "utf8");
    const crc = crc32(data);
    let method = 0;
    let body = data;
    if (data.length) {
      const deflated = deflateRaw(data);   // (lib/deflate.js: the same bytes from every host and Node)
      // (stored when deflate gains nothing, or would pass the reader's 200 to 1 for a file over 1 MiB)
      if (deflated.length < data.length && !(data.length > 1 << 20 && data.length / deflated.length > 200)) {
        method = 8;
        body = deflated;
      }
    }
    const local = Buffer.alloc(30);
    local.writeUInt32LE(0x04034b50, 0);
    local.writeUInt16LE(20, 4);            // version needed: 2.0
    local.writeUInt16LE(0x0800, 6);        // the name is UTF-8
    local.writeUInt16LE(method, 8);
    local.writeUInt16LE(0, 10);            // time
    local.writeUInt16LE(DOS_DATE, 12);
    local.writeUInt32LE(crc, 14);
    local.writeUInt32LE(body.length, 18);
    local.writeUInt32LE(data.length, 22);
    local.writeUInt16LE(nameBuf.length, 26);
    local.writeUInt16LE(0, 28);
    const head = Buffer.alloc(46);
    head.writeUInt32LE(0x02014b50, 0);
    head.writeUInt16LE((3 << 8) | 20, 4);  // made by: Unix, 2.0
    head.writeUInt16LE(20, 6);
    head.writeUInt16LE(0x0800, 8);
    head.writeUInt16LE(method, 10);
    head.writeUInt16LE(0, 12);
    head.writeUInt16LE(DOS_DATE, 14);
    head.writeUInt32LE(crc, 16);
    head.writeUInt32LE(body.length, 20);
    head.writeUInt32LE(data.length, 24);
    head.writeUInt16LE(nameBuf.length, 28);
    head.writeUInt16LE(0, 30);             // extra
    head.writeUInt16LE(0, 32);             // comment
    head.writeUInt16LE(0, 34);             // disk
    head.writeUInt16LE(0, 36);             // internal attributes
    head.writeUInt32LE(((0o100644) << 16) >>> 0, 38);   // a regular file, rw-r--r--
    head.writeUInt32LE(offset, 42);
    locals.push(local, nameBuf, body);
    central.push(head, nameBuf);
    offset += local.length + nameBuf.length + body.length;
    if (offset >= 0xffffffff)
      throw new Error("the package passes 4 GiB (this packer writes no Zip64)");
  }
  const cd = Buffer.concat(central);
  const end = Buffer.alloc(22);
  end.writeUInt32LE(0x06054b50, 0);
  end.writeUInt16LE(0, 4);
  end.writeUInt16LE(0, 6);
  end.writeUInt16LE(entries.length, 8);
  end.writeUInt16LE(entries.length, 10);
  end.writeUInt32LE(cd.length, 12);
  end.writeUInt32LE(offset, 16);
  end.writeUInt16LE(0, 20);
  return Buffer.concat([...locals, cd, end]);
}

/** Folds case the way the reader compares names, as far as this side needs: two names it would take as one. */
const folded = (name) => name.toLowerCase();

/**
 * longshot-mod pack [dir] [--out FILE]
 * @returns {Promise<number>} the exit code
 */
export async function pack({ modDir = ".", out, print = (l) => console.log(l) } = {}) {
  modDir = path.resolve(modDir);
  const { manifest, warnings } = readManifest(modDir);
  for (const w of warnings)
    print(`warning: ${w}`);
  const files = packFiles(modDir);
  const problems = [];
  const seen = new Map();
  let total = 0;
  for (const { name, file } of files) {
    const st = fs.lstatSync(file);
    if (!st.isFile())
      problems.push(`${name}: a link or a special file (store the file itself)`);
    const why = nameProblem(name);
    if (why)
      problems.push(why);
    const key = folded(name);
    if (seen.has(key))
      problems.push(`two entries named ${name} (and ${seen.get(key)})`);
    seen.set(key, name);
    total += st.size;
  }
  if (typeof manifest.version !== "string" || !/^\d+\.\d+\.\d+/.test(manifest.version))
    problems.push(`mod.json's "version" must be a version such as "1.0.0": it names the package`);
  if (!files.some((f) => f.name === "mod.json"))
    problems.push("no mod.json at the root");
  if (manifest.entry && !files.some((f) => f.name === manifest.entry))
    problems.push(`mod.json's entry, ${manifest.entry}, is not in the package`);
  if (typeof manifest.content === "string" && !files.some((f) => f.name === manifest.content))
    problems.push(`mod.json's content module, ${manifest.content}, is not in the package`);
  if (total > 16 * 2 ** 30)
    problems.push("unpacks to more than the limit for a mod");
  for (const name of gameDataFiles(modDir))   // (anywhere in the folder, packed or not: it is the player's game's)
    problems.push(gameDataProblem(name));
  if (problems.length) {
    print(`not packed: the game would refuse it:\n  ${problems.join("\n  ")}`);
    return 1;
  }
  const zip = makeZip(files.map(({ name, file }) => ({ name, data: fs.readFileSync(file) })));
  const target = path.resolve(out ?? path.join(modDir, `${manifest.id.replace("/", ".")}_${manifest.version}.lsmod`));
  fs.writeFileSync(target, zip);
  print(`${manifest.id}: packed ${files.length} files into ${target}`);
  for (const { name } of files)
    print(`  ${name}`);
  return 0;
}
