// The fake game's longshot/files and JSON modules: what host/modapi/files.c and runtime.c do in the game, over the mod's
// folder on disk. The same path rules, caps and messages:
//
//   - a path is relative, "/" between folders, UTF-8, 1 to 511 bytes: no empty, "." or ".." part, no "\", no ":", no
//     leading "/", no control character or < > " | ? *, and no part that starts with "." or is node_modules;
//   - never through a link, and a name's case is the folder's (each part matched against what the folder holds, so a
//     test on a case-blind disk refuses what Linux would);
//   - a file read whole, at most 4 MB; the reads of one frame hold at most 16 MB (the game's: those waiting at once);
//   - text: UTF-8 (fatal), json: RFC 8259 (no byte order mark, no lone surrogate, at most 255 deep), else ArgumentError.
//
// text, bytes and json settle at the next frame, as the game's reader thread's do; textSync and bytesSync (a worker's and
// the content module's) read at the call. Nothing is kept: each read is the file as it is now.

import fs from "node:fs";
import path from "node:path";
import vm from "node:vm";
import { pathToFileURL } from "node:url";
import { ApiError } from "./services.js";

export const FILE_MAX = 4 << 20;
export const PENDING_MAX = 16 << 20;
export const LIST_MAX = 4096;
export const JSON_DEPTH = 255;
const PATH_MAX = 511;
const LIST_DEPTH = 12;

const what = (name) => `longshot/files ${name}`;
const utf8 = new TextDecoder("utf-8", { fatal: true, ignoreBOM: true });
const hidden = (part) => part.startsWith(".") || part.toLowerCase() === "node_modules";

/** Why `p` is not a path of the mod's files (host/modapi/files.c modrt_files_path), or null. folder: "" is allowed */
export function pathProblem(p, folder = false) {
  if (typeof p !== "string")
    return "a path is a string";
  const bytes = Buffer.byteLength(p, "utf8");
  if ((!bytes && !folder) || bytes > PATH_MAX)
    return `a path is a file of the mod's folder, 1 to ${PATH_MAX} bytes, '/' between folders: "data/table.json"`;
  if (p.includes("\0") || /[\uD800-\uDBFF](?![\uDC00-\uDFFF])|(?<![\uD800-\uDBFF])[\uDC00-\uDFFF]/.test(p))
    return "the path is not UTF-8 text";
  if (!bytes)
    return null;
  if (p.startsWith("/") || p.includes("\\") || p.includes(":"))
    return `"${p}" is not relative to the mod's folder with '/' between folders (no leading '/', '\\', drive or ':')`;
  if (/[\u0000-\u001f\u007f<>"|?*]/.test(p))
    return `"${p}" has a character no file name of a mod's may have (a control character or < > " | ? *)`;
  for (const part of p.split("/")) {
    if (part === "" || part === "." || part === "..")
      return `"${p}" has an empty, "." or ".." part: name a file inside the mod's folder`;
    if (hidden(part))
      return `"${p}": a name that starts with '.' and node_modules are never read (the author's, which a package never holds)`;
  }
  return null;
}

/** rel (a path pathProblem passed) in modDir: { kind: "file", size } | { kind: "folder" } | { kind: null, why } */
export function look(modDir, rel) {
  let dir = modDir;
  const parts = rel.split("/");
  for (let i = 0; i < parts.length; i++) {
    let names;
    try {
      names = fs.readdirSync(dir);
    } catch {
      return { kind: null, why: `${rel}: no such file in the mod's folder` };
    }
    if (!names.includes(parts[i]))
      return { kind: null, why: `${rel}: no such file in the mod's folder (names are matched with their case, and never `
        + "through a link)" };
    const p = path.join(dir, parts[i]);
    const st = fs.lstatSync(p);
    if (st.isSymbolicLink())
      return { kind: null, why: `${rel}: a link (a mod's files are read from its own folder only)` };
    if (i === parts.length - 1)
      return st.isFile() ? { kind: "file", size: st.size } : st.isDirectory() ? { kind: "folder" }
        : { kind: null, why: `${rel}: not a file` };
    if (!st.isDirectory())
      return { kind: null, why: `${rel}: no such file in the mod's folder` };
    dir = p;
  }
  return { kind: null, why: `${rel}: no such file in the mod's folder` };
}

/** The file's bytes, by the rules (an ApiError of NotFoundError or LimitError when not), as host/modapi/files.c reads it */
export function loadFile(modDir, rel, name) {
  const l = look(modDir, rel);
  if (l.kind !== "file")
    throw new ApiError("NotFoundError", `${what(name)}: ${l.kind === "folder" ? `${rel} is a folder, not a file` : l.why}`);
  if (l.size > FILE_MAX)
    throw new ApiError("LimitError", `${what(name)}: ${rel} is ${l.size} bytes, more than the ${FILE_MAX} a read of a `
      + "mod's file takes");
  return fs.readFileSync(path.join(modDir, ...rel.split("/")));
}

/** The text of bytes, or null when they are not UTF-8 */
export function textOf(bytes) {
  try {
    return utf8.decode(bytes);
  } catch {
    return null;
  }
}

/** The one JSON value of text by host/modapi/files.c's rules (modrt_files_json): { value } or { why } */
export function parseJson(text) {
  if (text.charCodeAt(0) === 0xfeff)
    return { why: "it starts with a byte order mark, which JSON does not have: save it as UTF-8 without one" };
  if (!text.replace(/^[ \t\n\r]+|[ \t\n\r]+$/g, ""))
    return { why: "it is empty: a JSON file holds one value" };
  const bad = { why: "it is not JSON (RFC 8259: one value; no comments, trailing commas, single quotes or lone surrogates; "
    + `at most ${JSON_DEPTH} arrays and objects deep)` };
  let value;
  try {
    value = JSON.parse(text);
  } catch {
    return bad;
  }
  const lone = /[\uD800-\uDBFF](?![\uDC00-\uDFFF])|(?<![\uD800-\uDBFF])[\uDC00-\uDFFF]/;
  const ok = (v, depth) => {
    if (typeof v === "string")
      return !lone.test(v);
    if (v === null || typeof v !== "object")
      return true;
    if (depth >= JSON_DEPTH)
      return false;
    if (Array.isArray(v))
      return v.every((x) => ok(x, depth + 1));
    return Object.keys(v).every((k) => !lone.test(k) && ok(v[k], depth + 1));
  };
  return ok(value, 0) ? { value } : bad;
}

function relOf(name, p, folder = false) {
  const problem = pathProblem(p, folder);
  if (problem)
    throw new ApiError("ArgumentError", `${what(name)}: ${problem}`);
  return p;
}

/** A read of the mod's script (text, bytes, json): checked at the call, read now, settled at the next frame */
export function readAsync(game, kind, p, promise) {
  const name = `${kind}()`;
  const rel = relOf(name, p);
  const l = look(game.modDir, rel);
  if (l.kind !== "file" || l.size > FILE_MAX) {   // (the file's own facts: refused at the next frame, as the game's)
    if (l.kind === "file")
      promise.reject("LimitError", `${what(name)}: ${rel} is ${l.size} bytes, more than the ${FILE_MAX} a read of a `
        + "mod's file takes");
    else
      promise.reject("NotFoundError", `${what(name)}: ${l.kind === "folder" ? `${rel} is a folder, not a file` : l.why}`);
    return;
  }
  if (game._filesFrame !== game.frame)
    game._filesFrame = game.frame, game._filesPending = 0;
  if (game._filesPending + l.size > PENDING_MAX)
    throw new ApiError("LimitError", `${what(name)}: the mod's reads waiting would pass ${PENDING_MAX >> 20} MB with `
      + `${rel}'s ${l.size} bytes: await some first`);
  game._filesPending += l.size;
  let bytes;
  try {
    bytes = loadFile(game.modDir, rel, name);
  } catch (err) {
    promise.reject(err.name, err.message);
    return;
  }
  if (kind === "bytes") {   // (a frozen ArrayBuffer of the mod's, made by the prelude at the frame: lib/prelude.js)
    game._settled.push({ id: promise.id, bytes: Array.from(bytes) });
    return;
  }
  const text = textOf(bytes);
  if (text === null) {
    promise.reject("ArgumentError", `${what(name)}: ${rel} is not UTF-8 text`);
    return;
  }
  if (kind === "text") {
    promise.resolve(text);
    return;
  }
  const j = parseJson(text);
  if (j.why)
    promise.reject("ArgumentError", `${what(name)}: ${rel}: ${j.why}`);
  else   // (any size the file may have: not the 256 KB of a value a mod hands the API)
    game._settled.push({ id: promise.id, value: j.value });
}

/** textSync and bytesSync (a worker's, the content module's): read at the call */
export function readSync(game, kind, p) {
  const name = `${kind}Sync()`;
  const bytes = loadFile(game.modDir, relOf(name, p), name);
  if (kind === "bytes")
    return bytes;
  const text = textOf(bytes);
  if (text === null)
    throw new ApiError("ArgumentError", `${what(name)}: ${p} is not UTF-8 text`);
  return text;
}

export function list(game, folder) {
  const rel = relOf("list()", folder, true);
  if (rel && look(game.modDir, rel).kind !== "folder")
    throw new ApiError("NotFoundError", `${what("list()")}: ${rel}: no such folder in the mod's folder`);
  const out = [];
  const walk = (dir, under, depth) => {
    for (const name of fs.readdirSync(dir)) {
      if (hidden(name))
        continue;
      const p = path.join(dir, name);
      const st = fs.lstatSync(p);
      const r = under ? `${under}/${name}` : name;
      if (st.isDirectory() && depth < LIST_DEPTH)
        walk(p, r, depth + 1);
      else if (st.isFile())
        out.push(r);
      if (out.length > LIST_MAX)
        throw new ApiError("LimitError", `${what("list()")}: ${rel || "the mod's folder"} holds more than ${LIST_MAX} `
          + "files: list a folder inside it");
    }
  };
  walk(rel ? path.join(game.modDir, ...rel.split("/")) : game.modDir, rel, 0);
  return out.sort((a, b) => Buffer.compare(Buffer.from(a), Buffer.from(b)));
}

export function exists(game, p) {
  return look(game.modDir, relOf("exists()", p)).kind === "file";
}

export function size(game, p) {
  const l = look(game.modDir, relOf("size()", p));
  return l.kind === "file" ? l.size : null;
}

// ---- JSON modules (host/modapi/runtime.c json_module) ----

/** What an import's attributes ask for: "json" for { type: "json" }, null for none; throws for any other, as the game */
export function importKind(specifier, attributes) {
  let json = false;
  for (const [k, v] of Object.entries(attributes ?? {})) {
    if (k === "type" && v === "json")
      json = true;
    else
      throw new SyntaxError(`import "${specifier}" with { ${k}: ${JSON.stringify(v)} }: the game's imports take only `
        + "{ type: \"json\" }");
  }
  const dotJson = specifier.endsWith(".json");
  if (json && !dotJson)
    throw new SyntaxError(`import "${specifier}" with { type: "json" }: a JSON module is a .json file of the mod's`);
  if (dotJson && !json)
    throw new SyntaxError(`import "${specifier}": a JSON file is imported with { type: "json" } (import t from `
      + `"${specifier}" with { type: "json" })`);
  return json ? "json" : null;
}

/** The JSON module of a file of the mod's (absolute): a SyntheticModule whose default export is its value, made in the
 *  realm of `context`. Throws why not (the game's ReferenceError or SyntaxError words) */
export function jsonModule(modDir, file, context) {
  const rel = path.relative(modDir, file).split(path.sep).join("/");
  const problem = rel.startsWith("..") || path.isAbsolute(rel) ? "outside the mod's folder" : pathProblem(rel);
  if (problem)
    throw new ReferenceError(`import "${rel}": ${problem}`);
  let bytes;
  try {
    bytes = loadFile(modDir, rel, "import");
  } catch (err) {
    throw new ReferenceError(`import "${rel}": ${err.message.replace(/^longshot\/files import: /, "")}`);
  }
  const text = textOf(bytes);
  const j = text === null ? { why: "not UTF-8 text" } : parseJson(text);
  if (j.why)
    throw new SyntaxError(`${rel}: ${j.why}`);
  const value = vm.runInContext("JSON.parse", context)(text);   // (the realm's own objects, as the game's are)
  return new vm.SyntheticModule(["default"], function init() {
    this.setExport("default", value);
  }, { context, identifier: pathToFileURL(file).href });
}
