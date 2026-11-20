// TypeScript for script mods (spec 7.2): the game runs JavaScript only, so a mod's src/**/*.ts (and .tsx, a UI in TSX)
// is compiled before it reaches the game, one file at a time, to ES modules in dist/. `longshot-mod build` writes them; `longshot-mod test`
// and the fake game compile the same files with the same compiler on the fly, in memory.
//
// The compiler, in this order:
//   1. the mod's own `typescript` package (a devDependency, resolved from the mod's folder): its transpileModule, one
//      file at a time (what isolatedModules allows), with the mod's tsconfig.json for the language level;
//   2. Node's own module.stripTypeScriptTypes (Node 22.13 or later, 23.2 or later): erasable syntax only, so enums,
//      namespaces and parameter properties are refused, with a message saying so; it has no JSX, so a mod with a .tsx
//      is NoCompilerError here, as with no compiler;
//   3. neither: NoCompilerError, whose message says exactly what to install.
// No bundling, nothing downloaded: relative imports stay as written, naming the built file (`./format.js`).

import fs from "node:fs";
import path from "node:path";
import { createRequire } from "node:module";
import * as nodeModule from "node:module";

/** Raised when a TypeScript file must be compiled and no compiler is there. Exit code 77 (skipped) in the commands. */
export class NoCompilerError extends Error {
  constructor(modDir, { tsx = false } = {}) {
    super(tsx
      ? `no TSX compiler for ${modDir}: the mod has a .tsx file and no "typescript" package, and Node's type stripping `
        + "has no JSX. Install the mod's devDependencies (in the mod's folder: npm install, or npm install --save-dev "
        + "typescript)"
      : `no TypeScript compiler for ${modDir}: the mod has no "typescript" package and this Node (${process.version}) `
      + "has no module.stripTypeScriptTypes (Node 22.13 or later, or 23.2 or later). Either install the mod's "
      + "devDependencies (in the mod's folder: npm install, or npm install --save-dev typescript), or use a newer Node");
    this.name = "NoCompilerError";
    this.exitCode = 77;
  }
}

/** Is this a TypeScript source the build compiles (.ts, .mts or .tsx; not a declaration file)? */
export const isTypeScript = (file) => /\.(m?ts|tsx)$/.test(file) && !/\.d\.m?ts$/.test(file);

/** The built file's name of a source: .ts and .tsx -> .js, .mts -> .mjs. */
export const builtName = (rel) => rel.replace(/\.tsx?$/, ".js").replace(/\.mts$/, ".mjs");

/** The first line of every file `longshot-mod build` writes. */
export function header(sourceRel, compilerName) {
  return `// Built from ${sourceRel} by longshot-mod build (${compilerName}). Do not edit: change the source and build again.\n`;
}

const compilers = new Map();   // mod folder -> compiler (or the NoCompilerError), per process

/** The folder with mod.json at or above `file`, or null. */
export function modRootOf(file) {
  let dir = path.dirname(path.resolve(file));
  for (;;) {
    if (fs.existsSync(path.join(dir, "mod.json")))
      return dir;
    const up = path.dirname(dir);
    if (up === dir)
      return null;
    dir = up;
  }
}

function loadTypeScript(modDir) {
  let ts;
  try {
    const require = createRequire(path.join(path.resolve(modDir), "package.json"));
    ts = require(require.resolve("typescript"));
  } catch {
    return null;
  }
  if (typeof ts?.transpileModule !== "function")
    return null;   // (a typescript without its JavaScript API: fall through to Node's)
  return ts;
}

function tsOptions(ts, modDir) {
  let options = {};
  const configFile = path.join(modDir, "tsconfig.json");
  if (fs.existsSync(configFile)) {
    const read = ts.readConfigFile(configFile, ts.sys.readFile);
    if (read.error)
      throw new Error(`${configFile}: ${ts.flattenDiagnosticMessageText(read.error.messageText, "\n")}`);
    options = ts.parseJsonConfigFileContent(read.config, ts.sys, modDir, undefined, configFile).options;
  }
  const es2023 = ts.ScriptTarget.ES2023 ?? ts.ScriptTarget.ES2022;
  const warnings = [];
  // TSX: the game's own JSX runtime, longshot/ui/jsx-runtime (spec 11.2), unless the tsconfig.json says otherwise
  if (options.jsx === undefined)
    options.jsx = ts.JsxEmit.ReactJSX;
  if (options.jsxImportSource === undefined && (options.jsx === ts.JsxEmit.ReactJSX || options.jsx === ts.JsxEmit.ReactJSXDev))
    options.jsxImportSource = "longshot/ui";
  if (options.target === undefined)
    options.target = es2023;
  else if (options.target > es2023 && options.target !== ts.ScriptTarget.JSON)
    warnings.push("tsconfig.json's target is above ES2023, the language the game's QuickJS-ng runs (spec 7.2): "
      + "newer syntax reaches the game as written and may not parse there");
  return {
    warnings,
    options: {
      ...options,
      // What the game loads: ES modules, one per source file, no declarations or maps beside them.
      module: ts.ModuleKind.ES2022,
      // (resolution does not change one file's output; NodeNext, which the guide's tsconfig uses for tsc's checks,
      // would require module NodeNext)
      moduleResolution: ts.ModuleResolutionKind.Bundler ?? undefined,
      isolatedModules: true,
      // Every file is a module, imports or not: the game loads each as one. (Without this, a file with no import or
      // export is a script to TypeScript, and gets a "use strict" of its own.)
      moduleDetection: ts.ModuleDetectionKind?.Force ?? options.moduleDetection,
      noEmit: false,
      emitDeclarationOnly: false,
      declaration: false,
      declarationMap: false,
      sourceMap: false,
      inlineSourceMap: false,
      inlineSources: false,
      composite: false,
      incremental: false,
      tsBuildInfoFile: undefined,
      outDir: undefined,
      outFile: undefined,
      rootDir: undefined,
      noEmitHelpers: false,
      importHelpers: false,   // (a helper import from "tslib" would not resolve in the game)
    },
  };
}

/**
 * The compiler for a mod's folder: {name, warnings, compile(source, file) -> JavaScript}. Throws NoCompilerError
 * when there is none. Cached per folder for the life of the process.
 */
export function compilerFor(modDir) {
  modDir = path.resolve(modDir);
  if (compilers.has(modDir)) {
    const c = compilers.get(modDir);
    if (c instanceof Error)
      throw c;
    return c;
  }
  let compiler;
  const ts = loadTypeScript(modDir);
  if (ts) {
    const { options, warnings } = tsOptions(ts, modDir);
    compiler = {
      name: `typescript ${ts.version}`,
      kind: "typescript",
      warnings,
      compile(source, file) {
        const out = ts.transpileModule(source, { fileName: file, compilerOptions: options, reportDiagnostics: true });
        const errors = (out.diagnostics ?? []).filter((d) => d.category === ts.DiagnosticCategory.Error);
        if (errors.length)
          throw new Error(errors.map((d) => {
            const where = d.file && d.start !== undefined ? d.file.getLineAndCharacterOfPosition(d.start) : null;
            return `${file}${where ? `:${where.line + 1}:${where.character + 1}` : ""}: `
              + ts.flattenDiagnosticMessageText(d.messageText, "\n");
          }).join("\n"));
        return out.outputText;
      },
      // (the same with its source map: {code, map}, the map's one source the file's name; the code without the
      // compiler's own sourceMappingURL line, which the build writes)
      compileMap(source, file) {
        const out = ts.transpileModule(source, { fileName: file, reportDiagnostics: true,
          compilerOptions: { ...options, sourceMap: true, inlineSources: false } });
        this.compile(source, file);   // (its errors thrown as compile's, with their places)
        const code = out.outputText.replace(/\n?\/\/# sourceMappingURL=\S*\s*$/, "\n");
        return { code, map: JSON.parse(out.sourceMapText) };
      },
    };
  } else if (typeof nodeModule.stripTypeScriptTypes === "function" && !hasTsx(modDir)) {
    compiler = {
      name: `node ${process.version} strip-types`,
      kind: "node",
      warnings: [],
      compile(source, file) {
        try {
          return nodeModule.stripTypeScriptTypes(source, { mode: "strip" });
        } catch (err) {
          if (err?.code === "ERR_UNSUPPORTED_TYPESCRIPT_SYNTAX")
            throw new Error(`${file}: ${err.message}\n  Without the "typescript" package, longshot-mod compiles with `
              + "Node's type stripping, which takes erasable syntax only: no enum, namespace, parameter property "
              + "(constructor(private x)) or import =. Write those as plain JavaScript (an object of constants for "
              + "an enum), or add typescript to the mod's devDependencies (npm install --save-dev typescript)");
          if (err?.code === "ERR_INVALID_TYPESCRIPT_SYNTAX")
            throw new Error(`${file}: ${err.message}`);
          throw err;
        }
      },
      // (type stripping keeps every line and column: a map of each token's start to itself)
      compileMap(source, file) {
        const code = this.compile(source, file);
        return { code, map: identityMap(code, path.basename(file)) };
      },
    };
  } else {
    const err = new NoCompilerError(modDir, { tsx: hasTsx(modDir) });
    compilers.set(modDir, err);
    throw err;
  }
  compilers.set(modDir, compiler);
  return compiler;
}

const VLQ = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
function vlq(v) {
  v = v < 0 ? (-v << 1) | 1 : v << 1;
  let out = "";
  do {
    let d = v & 31;
    v >>>= 5;
    if (v)
      d |= 32;
    out += VLQ[d];
  } while (v);
  return out;
}

/** A source map of code onto a source with the same lines and columns: a segment at each token's start (a run of
 *  characters after white space or punctuation), so a stack's column maps to its own column. */
export function identityMap(code, source) {
  let prevLine = 0, prevCol = 0;
  const lines = code.split("\n").map((text, line) => {
    const segs = [];
    let genCol = 0;
    for (let i = 0; i < text.length; i++)
      if (!/\s/.test(text[i]) && (i === 0 || /[\s(){}\[\],;.=]/.test(text[i - 1]))) {
        segs.push(vlq(i - genCol) + vlq(0) + vlq(line - prevLine) + vlq(i - prevCol));
        genCol = i, prevLine = line, prevCol = i;
      }
    return segs.join(",");
  });
  return { version: 3, file: builtName(source), sources: [source], names: [],
    mappings: lines.join(";") };
}

/** Whether src/ holds a .tsx file (which only the typescript package compiles). */
function hasTsx(modDir) {
  const src = path.join(modDir, "src");
  return fs.existsSync(src) && listFiles(src).some((f) => f.endsWith(".tsx"));
}

/** Whether a mod is written in TypeScript: src/ holds a .ts, .mts or .tsx file. */
export function isTypeScriptMod(modDir) {
  const src = path.join(modDir, "src");
  if (!fs.existsSync(src))
    return false;
  return listFiles(src).some(isTypeScript);
}

/** Every file under `dir`, sorted, skipping node_modules and dot files. Paths are absolute. */
export function listFiles(dir) {
  const out = [];
  const walk = (d) => {
    for (const ent of fs.readdirSync(d, { withFileTypes: true }).sort((a, b) => (a.name < b.name ? -1 : a.name > b.name ? 1 : 0))) {
      if (ent.name === "node_modules" || ent.name.startsWith("."))
        continue;
      const p = path.join(d, ent.name);
      if (ent.isDirectory())
        walk(p);
      else
        out.push(p);
    }
  };
  walk(dir);
  return out;
}

const cache = new Map();   // file -> {mtimeMs, size, code}

/** A TypeScript file's JavaScript, compiled with its mod's compiler; cached in memory until the file changes. */
export function compileFile(file, modDir = modRootOf(file) ?? path.dirname(file)) {
  const st = fs.statSync(file);
  const hit = cache.get(file);
  if (hit && hit.mtimeMs === st.mtimeMs && hit.size === st.size)
    return hit.code;
  const code = compilerFor(modDir).compile(fs.readFileSync(file, "utf8"), file);
  cache.set(file, { mtimeMs: st.mtimeMs, size: st.size, code });
  return code;
}

/**
 * Where a built path's source is, for a TypeScript mod: dist/a/b.js -> src/a/b.ts or .tsx (or .js copied as is), .mjs
 * -> .mts.
 * Returns the source's absolute path, or null when `file` is not under dist/ or has no source.
 */
export function sourceOfBuilt(modDir, file) {
  const rel = path.relative(path.join(modDir, "dist"), file);
  if (rel.startsWith("..") || path.isAbsolute(rel))
    return null;
  const m = /^(.*)\.(m?)js$/.exec(rel);
  if (!m)
    return null;
  for (const candidate of [`${m[1]}.${m[2]}ts`, ...(m[2] ? [] : [`${m[1]}.tsx`]), rel]) {
    const p = path.join(modDir, "src", candidate);
    if (fs.existsSync(p))
      return p;
  }
  return null;
}

/**
 * How an import written in a TypeScript source resolves before it is built: it names the built file (`./format.js`),
 * which is the source `./format.ts` (or `./format.tsx`) until the build. Returns the file to load, or null when none is
 * there.
 */
export function resolveSourceImport(target) {
  if (fs.existsSync(target))
    return target;
  const m = /^(.*)\.(m?)js$/.exec(target);
  if (m && fs.existsSync(`${m[1]}.${m[2]}ts`))
    return `${m[1]}.${m[2]}ts`;
  if (m && !m[2] && fs.existsSync(`${m[1]}.tsx`))
    return `${m[1]}.tsx`;
  return null;
}
