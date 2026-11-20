// A library mod's published declarations (spec 9.8): what a dependent's TypeScript sees of `import { f } from
// "mod:owner/name"`. Every name in mod.json's "exports" is a function the entry module exports; a call to it crosses
// between mods through the host, so it is asynchronous: each return type R becomes Promise<Awaited<R>>. Its arguments
// and results are copied as the API's structured values (docs/modding/mods-together.md).
//
// `longshot-mod types` writes it as mod.d.ts beside mod.json with the mod's tsc (lib/compile.js): tsc writes the entry's
// own declarations (emitDeclarationOnly, into a temporary folder), and each export's signatures are read from them,
// through `export { a as b } from "./x.js"` and `export *` into the files they name. Without tsc it is skipped, saying
// so. The package carries it, the portal publishes it with the release, and a dependent includes it in its
// tsconfig.json (lib-and-dependent's dependent does: "../lib/mod.d.ts").
//
// Types are written as tsc's declarations write them. The imports of other packages they need ("longshot"'s Value) go
// inside the module's block; a type the library declares in its own files is named, not carried, so a library's
// exports should take and return the API's types or types written inline.

import path from "node:path";
import fs from "node:fs";
import { findTsc, isTypeScript, tscEmit } from "./compile.js";

/**
 * The declarations of a mod's exports.
 * @returns {{ text: string | null, compiler: string | null, problems: string[], skipped: string | null }} text null
 *   when the mod declares no exports, or there is no tsc (skipped says so)
 */
export function modDeclarations(modDir, manifest) {
  modDir = path.resolve(modDir);
  const names = Array.isArray(manifest.exports) ? manifest.exports : [];
  if (!names.length)
    return { text: null, compiler: null, problems: [], skipped: null };
  const tsc = findTsc(modDir);
  if (!tsc)
    return { text: null, compiler: null, problems: [], skipped: "no tsc for the mod: its published declarations "
      + "(mod.d.ts) are not written (in the mod's folder: npm install, or npm install --save-dev typescript@7)" };
  const entry = path.join(modDir, manifest.entry ?? "");
  if (!isTypeScript(entry) || !fs.existsSync(entry))
    return { text: null, compiler: null, problems: [], skipped: "the entry is not a TypeScript source: no declarations" };
  const srcDir = path.join(modDir, "src");
  // (the mod's types are kept, so what a signature leaves out is inferred with them; their errors are check's to say)
  const out = tscEmit(modDir, tsc, { rootDir: srcDir, files: [entry], declarations: true });
  const entryRel = path.relative(srcDir, entry).split(path.sep).join("/").replace(/\.(m?)tsx?$/, ".d.$1ts");
  if (!out.files.has(entryRel))
    throw new Error(`tsc wrote no declarations for ${path.relative(modDir, entry)}:\n${out.diagnostics}`);
  const { body, problems } = moduleBody(out.files, entryRel, names, path.relative(modDir, entry));
  const text = `// The published declarations of ${manifest.id} ${manifest.version ?? ""}, written by longshot-mod types `
    + `(${tsc.name}) from mod.json's "exports".\n`
    + "// A call to another mod is asynchronous: each export returns a Promise (docs/modding/mods-together.md).\n"
    + `declare module "mod:${manifest.id}" {\n${body}}\n`;
  return { text, compiler: tsc.name, problems, skipped: null };
}

/**
 * The inside of a library's `declare module` block from tsc's declarations of its files (rel path -> .d.ts text): the
 * imports of other packages they use, then each export of `names` from the file `entryRel`, async.
 * @returns {{body: string, problems: string[]}}
 */
export function moduleBody(files, entryRel, names, entryName = entryRel) {
  const reader = new Declarations(files);
  const problems = [];
  const lines = [];
  for (const name of names) {
    const found = reader.exported(entryRel, name);
    if (!found) {
      problems.push(`mod.json's "exports" names ${name}, which the entry module (${entryName}) does not export`);
      continue;
    }
    if (!found.signatures.length) {
      problems.push(`mod.json's "exports" names ${name}, which is not a function (another mod calls an export)`);
      continue;
    }
    if (found.doc)
      lines.push(`  /** ${found.doc.replace(/\*\//g, "* /").split("\n").join("\n   *  ")} */`);
    for (const sig of found.signatures)
      lines.push(`  export function ${name}${sig.typeParams}(${sig.params}): Promise<Awaited<${sig.ret}>>;`);
  }
  const imports = [...reader.imports].sort().map((i) => `  ${i}\n`).join("");
  return { body: imports + lines.join("\n") + (lines.length ? "\n" : ""), problems };
}

// ---- reading tsc's declaration files ----

/** A .d.ts's top-level statements: [{text, doc}], doc the JSDoc comment just before it (its text, tags left out). */
export function statements(text) {
  const out = [];
  let i = 0, start = -1, depth = 0, doc = null, pendingDoc = null;
  const blockStart = /^(export\s+)?(default\s+)?(declare\s+)?(abstract\s+)?(interface|class|namespace|module|enum|global)\b/;
  const begin = () => {
    if (start < 0)
      start = i, doc = pendingDoc, pendingDoc = null;
  };
  const end = (j) => {
    out.push({ text: text.slice(start, j).trim(), doc });
    start = -1, doc = null;
  };
  while (i < text.length) {
    const c = text[i];
    if (c === "/" && text[i + 1] === "*") {
      const close = text.indexOf("*/", i + 2);
      const j = close < 0 ? text.length : close + 2;
      if (start < 0 && text[i + 2] === "*")
        pendingDoc = jsdocText(text.slice(i, j));
      i = j;
      continue;
    }
    if (c === "/" && text[i + 1] === "/") {
      const nl = text.indexOf("\n", i);
      i = nl < 0 ? text.length : nl;
      continue;
    }
    if (c === '"' || c === "'" || c === "`") {
      begin();
      i = skipString(text, i) + 1;
      continue;
    }
    if (/\s/.test(c)) {
      i++;
      continue;
    }
    begin();
    if (c === "(" || c === "[" || c === "{") {
      depth++;
    } else if (c === ")" || c === "]" || c === "}") {
      depth--;
      if (depth === 0 && c === "}" && blockStart.test(text.slice(start, i))) {
        let j = i + 1;
        while (j < text.length && /[ \t]/.test(text[j]))
          j++;
        if (text[j] !== ";") {   // (a block statement ends at its "}")
          end(i + 1);
          i++;
          continue;
        }
      }
    } else if (c === ";" && depth === 0) {
      end(i);
      i++;
      continue;
    }
    i++;
  }
  if (start >= 0)
    end(text.length);
  return out;
}

// From a quote at `i`, the index of its closing quote
function skipString(text, i) {
  const q = text[i];
  let j = i + 1;
  while (j < text.length && text[j] !== q)
    j += text[j] === "\\" ? 2 : 1;
  return j;
}

// A JSDoc comment's text, as the checker's documentation comment is: its lines without the leading "*", its tags left
// out
function jsdocText(comment) {
  const lines = comment.replace(/^\/\*\*/, "").replace(/\*\/$/, "").split("\n").map((l) => l.replace(/^\s*\* ?/, ""));
  const tag = lines.findIndex((l) => /^\s*@/.test(l));
  return (tag < 0 ? lines : lines.slice(0, tag)).join("\n").trim();
}

// From `i` at an opening bracket, the index just past its closing one (strings and nested brackets skipped), or -1
function matching(text, i) {
  const open = text[i];
  const close = { "(": ")", "<": ">", "[": "]", "{": "}" }[open];
  let depth = 0;
  for (let j = i; j < text.length; j++) {
    const c = text[j];
    if (c === '"' || c === "'" || c === "`")
      j = skipString(text, j);
    else if (c === "=" && text[j + 1] === ">")
      j++;   // (an arrow inside type parameters is not a closing ">")
    else if (c === open || (open === "<" && "([{".includes(c)))
      depth++;
    else if (c === close || (open === "<" && ")]}".includes(c))) {
      depth--;
      if (depth === 0)
        return j + 1;
    }
  }
  return -1;
}

const oneLine = (s) => s.trim().replace(/\s*\n\s*/g, " ");

// A signature after a function's name, or a function type: "<T>(a: T): R" (arrow: "<T>(a: T) => R"); null when it is
// not one
function signature(rest, arrow) {
  rest = rest.trim();
  let typeParams = "";
  if (rest.startsWith("<")) {
    const j = matching(rest, 0);
    if (j < 0)
      return null;
    typeParams = oneLine(rest.slice(0, j));
    rest = rest.slice(j).trim();
  }
  if (!rest.startsWith("("))
    return null;
  const j = matching(rest, 0);
  if (j < 0)
    return null;
  const params = oneLine(rest.slice(1, j - 1)).replace(/,$/, "");
  const after = rest.slice(j).trim();
  const sep = arrow ? "=>" : ":";
  if (!after.startsWith(sep))
    return null;
  return { typeParams, params, ret: oneLine(after.slice(sep.length)) };
}

class Declarations {
  constructor(files) {
    this.files = files;          // rel path -> .d.ts text
    this.parsed = new Map();
    this.imports = new Set();    // imports of other packages in the files the exports were found in
  }

  // a relative specifier from one .d.ts to another's rel path ("./format.js" -> "format.d.ts")
  target(fromRel, specifier) {
    const rel = path.posix.normalize(path.posix.join(path.posix.dirname(fromRel), specifier));
    return rel.replace(/\.(m?)js$/, ".d.$1ts");
  }

  parse(rel) {
    if (!this.parsed.has(rel)) {
      const local = new Map();      // name -> {signatures, doc} declared here
      const exports = new Map();    // exported name -> {local} | {from, name}
      const stars = [];
      const imports = [];
      for (const { text, doc } of statements(this.files.get(rel) ?? "")) {
        let m;
        if ((m = /^import\s[\s\S]*?\bfrom\s+(["'])([^"']+)\1$/.exec(text)) || (m = /^import\s+(["'])([^"']+)\1$/.exec(text))) {
          if (!m[2].startsWith("."))
            imports.push(`${oneLine(text)};`);
        } else if ((m = /^export\s*\*\s*from\s+(["'])([^"']+)\1$/.exec(text))) {
          stars.push(m[2]);
        } else if ((m = /^export\s+(type\s+)?\{([\s\S]*)\}\s*(?:from\s+(["'])([^"']+)\3)?$/.exec(text))) {
          if (m[1])
            continue;
          for (const part of m[2].split(",").map((p) => p.trim()).filter(Boolean)) {
            const pm = /^(type\s+)?(\S+)(?:\s+as\s+(\S+))?$/.exec(part);
            if (pm && !pm[1])
              exports.set(pm[3] ?? pm[2], m[4] ? { from: m[4], name: pm[2] } : { local: pm[2] });
          }
        } else if ((m = /^(export\s+)?(?:declare\s+)?function\s+([\w$]+)([\s\S]*)$/.exec(text))) {
          const d = local.get(m[2]) ?? { signatures: [], doc: "" };
          const sig = signature(m[3], false);
          if (sig)
            d.signatures.push(sig);
          d.doc ||= doc ?? "";
          local.set(m[2], d);
          if (m[1])
            exports.set(m[2], { local: m[2] });
        } else if ((m = /^(export\s+)?(?:declare\s+)?(?:const|let|var)\s+([\w$]+)\s*([:=])([\s\S]*)$/.exec(text))) {
          const sig = m[3] === ":" ? signature(m[4], true) : null;   // (`const k = 5`: a literal, not a function)
          local.set(m[2], { signatures: sig ? [sig] : [], doc: doc ?? "" });
          if (m[1])
            exports.set(m[2], { local: m[2] });
        } else if ((m = /^(export\s+)?(?:declare\s+)?(?:abstract\s+)?(?:class|interface|type|enum|namespace)\s+([\w$]+)/.exec(text))) {
          local.set(m[2], { signatures: [], doc: doc ?? "" });
          if (m[1])
            exports.set(m[2], { local: m[2] });
        }
      }
      this.parsed.set(rel, { local, exports, stars, imports });
    }
    return this.parsed.get(rel);
  }

  /** The exported `name` of the file `rel`: {signatures, doc}, or null when it exports no such name. */
  exported(rel, name, seen = new Set()) {
    if (seen.has(`${rel}#${name}`) || !this.files.has(rel))
      return null;
    seen.add(`${rel}#${name}`);
    const file = this.parse(rel);
    const e = file.exports.get(name);
    let found = null;
    if (e?.local) {
      const d = file.local.get(e.local);
      found = d ? { signatures: d.signatures, doc: d.doc } : null;
    } else if (e?.from) {
      found = e.from.startsWith(".") ? this.exported(this.target(rel, e.from), e.name, seen) : null;
    } else {
      for (const from of file.stars)
        if (from.startsWith(".") && (found = this.exported(this.target(rel, from), name, seen)))
          break;
    }
    if (found)
      for (const i of file.imports)
        this.imports.add(i);
    return found;
  }
}

/**
 * longshot-mod types' part for a library (mod.json's "exports"): its declarations written as mod.d.ts beside mod.json.
 * @returns {{file: string | null, problems: string[], skipped: string | null}}
 */
export function writeModDeclarations(modDir, manifest) {
  const decl = modDeclarations(modDir, manifest);
  if (!decl.text || decl.problems.length)
    return { file: null, problems: decl.problems, skipped: decl.skipped };
  const file = path.join(path.resolve(modDir), "mod.d.ts");
  fs.writeFileSync(file, decl.text);
  return { file, problems: [], skipped: null };
}

/** Whether two texts of a mod.d.ts declare the same: equal but for the tsc version their first line names. */
export function sameDeclarations(a, b) {
  const norm = (t) => t.replace(/^(\/\/ The published declarations of .*?, written by longshot-mod types )\([^)]*\)/, "$1()");
  return norm(a) === norm(b);
}
