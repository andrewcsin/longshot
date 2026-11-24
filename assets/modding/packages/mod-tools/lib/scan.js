// What a mod's source uses of the API, read without running it (longshot-mod lint): the imports of each file, and each
// use of an imported binding resolved to the API member it names, with the permission that member needs
// (lib/schema.json's namespaces, and the JavaScript modules' own rules below).
//
// This is a reading, not a type checker: it follows `import ... from "longshot/..."` bindings and the member chains
// written after them (`game.flags.set(...)`, `damageTaken.add(...)`, `update.on(...)`). A binding copied to another
// name, or a namespace passed around and used elsewhere, is not followed; lint says "seems" for that reason, and a call
// the scan misses still fails in the game (and in the fake game) with a PermissionError.

import fs from "node:fs";
import path from "node:path";
import { schema } from "./manifest.js";

/**
 * The text of a file with its comments made spaces (`code`), and also its strings' contents (`bare`), so a scan of
 * `bare` never matches inside a string or a comment and a scan of `code` still reads import specifiers. Line breaks
 * are kept, so an offset's line is the same in all three. Regular expression literals are not told apart from a
 * division: a quote in one can throw the strings off for the rest of that line.
 */
export function blank(text) {
  const code = [];
  const bare = [];
  const strings = [];   // [{start, end, value}] of plain string literals, in `code` offsets
  const n = text.length;
  let i = 0;
  const templates = [];   // the brace depth at each open ${ of a template
  let depth = 0;
  const put = (c, keepInCode, keepInBare) => {
    const sp = c === "\n" || c === "\r" ? c : " ";
    code.push(keepInCode ? c : sp);
    bare.push(keepInBare ? c : sp);
  };
  while (i < n) {
    const c = text[i];
    const d = text[i + 1];
    if (c === "/" && d === "/") {
      while (i < n && text[i] !== "\n")
        put(text[i++], false, false);
      continue;
    }
    if (c === "/" && d === "*") {
      put(text[i++], false, false);
      put(text[i++], false, false);
      while (i < n && !(text[i] === "*" && text[i + 1] === "/"))
        put(text[i++], false, false);
      if (i < n) {
        put(text[i++], false, false);
        put(text[i++], false, false);
      }
      continue;
    }
    if (c === "'" || c === "\"" || (c === "`")) {
      const start = i;
      put(text[i++], true, true);
      let value = "";
      while (i < n && text[i] !== c) {
        if (text[i] === "\\" && i + 1 < n) {
          value += text[i + 1];
          put(text[i++], true, false);
          put(text[i++], true, false);
          continue;
        }
        if (c === "`" && text[i] === "$" && text[i + 1] === "{") {
          templates.push(depth);
          put(text[i++], true, true);
          put(text[i++], true, true);
          depth++;
          break;   // (code again until its closing brace: then the template goes on, below)
        }
        if (c !== "`" && text[i] === "\n")
          break;   // (an unclosed string ends at its line)
        value += text[i];
        put(text[i++], true, false);
      }
      if (i < n && text[i] === c) {
        put(text[i++], true, true);
        if (c !== "`")
          strings.push({ start, end: i, value });
      }
      continue;
    }
    if (c === "{")
      depth++;
    if (c === "}") {
      depth--;
      if (templates.length && templates[templates.length - 1] === depth) {
        templates.pop();
        put(text[i++], true, true);
        // the rest of the template, up to its end or its next ${
        while (i < n && text[i] !== "`") {
          if (text[i] === "\\" && i + 1 < n) {
            put(text[i++], true, false);
            put(text[i++], true, false);
            continue;
          }
          if (text[i] === "$" && text[i + 1] === "{") {
            templates.push(depth);
            put(text[i++], true, true);
            put(text[i++], true, true);
            depth++;
            break;
          }
          put(text[i++], true, false);
        }
        if (i < n && text[i] === "`")
          put(text[i++], true, true);
        continue;
      }
    }
    put(text[i++], true, true);
  }
  return { code: code.join(""), bare: bare.join(""), strings };
}

const lineOf = (text, at) => {
  let line = 1;
  for (let i = 0; i < at && i < text.length; i++)
    if (text[i] === "\n")
      line++;
  return line;
};

const IMPORT = /\bimport\s+(type\s+)?([\s\S]*?)\s*\bfrom\s*(["'])([^"'\n]+)\3|\bimport\s*(["'])([^"'\n]+)\5/g;
const EXPORT_FROM = /\bexport\s+(type\s+)?(\*(?:\s+as\s+[A-Za-z_$][\w$]*)?|\{[^}]*\})\s*from\s*(["'])([^"'\n]+)\3/g;

/** The bindings of an import clause: [{local, imported}], imported "default", "*" or the export's name; types left out. */
export function importBindings(clause) {
  const out = [];
  let rest = clause.trim();
  const named = /\{([\s\S]*)\}/.exec(rest);
  if (named) {
    for (let part of named[1].split(",")) {
      part = part.trim();
      if (!part || /^type\s/.test(part))
        continue;
      const m = /^([A-Za-z_$][\w$]*|"[^"]*"|'[^']*')(?:\s+as\s+([A-Za-z_$][\w$]*))?$/.exec(part);
      if (m)
        out.push({ imported: m[1].replace(/^["']|["']$/g, ""), local: m[2] ?? m[1] });
    }
    rest = rest.replace(named[0], "");
  }
  const star = /\*\s*as\s+([A-Za-z_$][\w$]*)/.exec(rest);
  if (star) {
    out.push({ imported: "*", local: star[1] });
    rest = rest.replace(star[0], "");
  }
  const def = /^\s*([A-Za-z_$][\w$]*)\s*,?/.exec(rest);
  if (def)
    out.push({ imported: "default", local: def[1] });
  return out;
}

// ---- what each API member needs ----

/** {path -> permission} of every function, event and filter of the schema ("game.flags.set" -> "state.write"). */
const MEMBERS = new Map();
/** {module -> its namespace's path prefix} ("longshot/game" -> "game", "longshot" -> ""). */
const MODULE_PREFIX = new Map();
for (const ns of schema.namespaces) {
  for (const kind of ["functions", "events", "filters"])
    for (const m of ns[kind] ?? [])
      MEMBERS.set(m.path, m.permission ?? "none");
  if (ns.parent === null)
    MODULE_PREFIX.set(ns.module, ns.module === "longshot" ? "" : ns.name);
}

// The modules written in JavaScript (lib/schema.json's "js": true) say their permissions in their declarations, not in
// the schema's namespaces: these are theirs (modapi/ui/longshot-ui.d.ts, modapi/together/longshot-together.d.ts).
const JS_MEMBERS = new Map([
  // (useGame reads its selector again at each `update` of longshot/game, which needs state.read)
  ["longshot/ui", new Map([["hideGameHud", "camera.write"], ["project", "state.read"], ["useGame", "state.read"]])],
  ["longshot/net", new Map([["connect", "net"], ["fetch", "net"]])],
]);
// A handle's method does what the namespace function of its name does with the handle as its first argument
// (Actor.setLife is actors.setLife: actors.write). A handle comes back from a call (actors.list's .actor, an event's), not
// from an import, so lint cannot tell what a .setLife( is called on: in a file that imports longshot/*, such a call only
// keeps a declared permission from being called unused (handleUses), never makes one needed
const HANDLE_METHODS = new Map();   // method name -> permission
for (const h of schema.handles ?? [])
  for (const m of h.methods ?? [])
    for (const ns of schema.namespaces)
      for (const fn of ns.functions ?? [])
        if (fn.name === m.name && fn.permission && fn.permission !== "none" && fn.params?.[0]?.type?.kind === "handle"
            && fn.params[0].type.name === h.name)
          HANDLE_METHODS.set(m.name, fn.permission);
// A mount() of a root needs the permission of its surface (api::services::ui's Surf::permission)
const UI_SURFACES = new Map([["Hud", "ui.hud"], ["World", "gfx.world"], ["Window", "ui.window"], ["SettingsPage", "ui.settings"],
  ["DebugPage", "ui.settings"]]);

/** The permission the member at path needs, its longest known prefix's ("game.update.on" -> game.update's), or null. */
function memberPermission(pathText) {
  const parts = pathText.split(".");
  for (let k = parts.length; k > 0; k--) {
    const p = parts.slice(0, k).join(".");
    if (MEMBERS.has(p))
      return { path: p, permission: MEMBERS.get(p) };
  }
  return null;
}

/** The source files lint reads: src/ of a TypeScript mod; else every script but tests, node_modules and dot files. */
export function sourceFiles(modDir, listFiles, isTypeScriptMod) {
  const ts = isTypeScriptMod(modDir);
  const root = ts ? path.join(modDir, "src") : modDir;
  return listFiles(root).filter((f) => {
    const rel = path.relative(modDir, f).split(path.sep).join("/");
    if (!/\.(m?[jt]s|[jt]sx)$/.test(rel) || /\.d\.m?ts$/.test(rel) || /\.test\.m?[jt]sx?$/.test(rel))
      return false;
    const top = rel.split("/")[0];
    return ts || !["test", "tests", "types"].includes(top);
  });
}

/**
 * What one file uses: {imports: [{spec, line, typeOnly, json}], uses: [{path, permission, line}], handleUses (permissions a
 * handle's method may need), frameUses, unfilteredLists, endless, urls, fileUses: [{fn, path, line}]}. permission "net"
 * stands for any of net:*, net:<origin>, net.lan or a "net" entry. An import's json: it says `with { type: "json" }`;
 * fileUses: each call of longshot/files with a string literal for its path ("files.text", "data/t.json").
 */
export function scanFile(file, text = fs.readFileSync(file, "utf8")) {
  const { code, bare, strings } = blank(text);
  const imports = [];
  const uses = [];
  const bindings = [];   // [{local, module, imported}]
  let stripped = bare;   // (bare with the import statements blanked, so a binding's own import is not a use)
  const blankRange = (s, from, to) => s.slice(0, from) + s.slice(from, to).replace(/[^\n]/g, " ") + s.slice(to);
  for (const re of [IMPORT, EXPORT_FROM]) {
    re.lastIndex = 0;
    let m;
    while ((m = re.exec(code))) {
      const isImport = re === IMPORT;
      const spec = isImport ? (m[4] ?? m[6]) : m[4];
      const typeOnly = !!m[1];
      const json = /^\s*with\s*\{\s*type\s*:\s*(["'])json\1\s*,?\s*\}/.test(code.slice(m.index + m[0].length));
      imports.push({ spec, line: lineOf(code, m.index), typeOnly, json });
      stripped = blankRange(stripped, m.index, m.index + m[0].length);
      if (typeOnly || !isImport || m[2] === undefined)
        continue;
      for (const b of importBindings(m[2]))
        bindings.push({ ...b, module: spec });
    }
  }
  const chain = (at) => {
    const m = /^((?:\s*\??\.\s*[A-Za-z_$][\w$]*)*)/.exec(stripped.slice(at));
    return { members: m[1].split(".").map((s) => s.replace(/[\s?]/g, "")).filter(Boolean), end: at + m[1].length };
  };
  const occurrences = (local) => {
    const out = [];
    const re = new RegExp(`(?<![\\w$.])${local.replace(/\$/g, "\\$")}(?![\\w$])`, "g");
    let m;
    while ((m = re.exec(stripped)))
      out.push({ at: m.index, after: m.index + local.length });
    return out;
  };
  let frameUses = 0;
  const unfilteredLists = [];
  const fileUses = [];
  const handleUses = new Set();
  if (bindings.some((b) => b.module.startsWith("longshot")))
    for (const [name, permission] of HANDLE_METHODS)
      if (new RegExp(`\\.\\s*${name}\\s*\\(`).test(stripped))
        handleUses.add(permission);
  for (const b of bindings) {
    const prefix = MODULE_PREFIX.get(b.module);
    const js = JS_MEMBERS.get(b.module);
    for (const o of occurrences(b.local)) {
      const line = lineOf(stripped, o.at);
      const { members, end } = chain(o.after);
      if (prefix !== undefined) {
        const head = b.imported === "default" || b.imported === "*" ? [] : [b.imported];
        const full = [prefix, ...head, ...members].filter((s) => s !== "").join(".");
        const hit = memberPermission(full);
        if (hit) {
          uses.push({ path: hit.path, permission: hit.permission, line });
          if (hit.path === "game.frame")
            frameUses++;
          if (hit.path === "actors.list" && /^\s*\(\s*\)/.test(stripped.slice(end)))
            unfilteredLists.push(line);
          const lit = hit.path.startsWith("files.") && /^\s*\(\s*(["'])([^"'\n\\]*)\1\s*[,)]/.exec(code.slice(end));
          if (lit)
            fileUses.push({ fn: hit.path, path: lit[2], line });
        }
      } else if (js) {
        const name = b.imported === "default" || b.imported === "*" ? members[0] : b.imported;
        if (name && js.has(name))
          uses.push({ path: `${b.module.slice("longshot/".length)}.${name}`, permission: js.get(name), line });
        if (b.module === "longshot/ui") {
          if (UI_SURFACES.has(name))
            uses.push({ path: `ui.mount(${name})`, permission: UI_SURFACES.get(name), line });
          if (name === "useFrame")
            frameUses++;
        }
      }
    }
  }
  const endless = [];
  const loop = /\bwhile\s*\(\s*(true|1)\s*\)|\bfor\s*\(\s*;\s*;\s*\)/g;
  let m;
  while ((m = loop.exec(stripped)))
    endless.push(lineOf(stripped, m.index));
  const urls = strings.filter((s) => /^(wss|https|ws|http):\/\//i.test(s.value))
    .map((s) => ({ url: s.value, line: lineOf(code, s.start) }));
  return { imports, uses, handleUses, frameUses, unfilteredLists, endless, urls, fileUses };
}
