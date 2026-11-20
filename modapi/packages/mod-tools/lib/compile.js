// TypeScript for script mods (spec 7.2): the game runs JavaScript only, so a mod's src/**/*.ts (and .tsx, a UI in TSX)
// is compiled before it reaches the game, to ES modules in dist/, one per source file. `longshot-mod build` writes them;
// `longshot-mod test` and `dev` build first, and the fake game runs dist/, as the game does.
//
// The compiler is tsc, the TypeScript compiler's own command (TypeScript 7 is a native program, with no JavaScript API
// to call in-process), found in this order:
//   1. the mod's own: node_modules/typescript (a devDependency), from the mod's folder up, its "tsc" bin run with this
//      Node;
//   2. LONGSHOT_TSC: the path of a tsc (node_modules/.bin/tsc, a typescript package's bin/tsc, or a native tsc);
//   3. a tsc on the PATH.
// It runs with the mod's tsconfig.json (extended by a tsconfig of the build's own, in a temporary folder: noCheck, so
// a build compiles and `longshot-mod check` checks types; ES modules; outDir and rootDir src/). TypeScript 5.5 or later
// (noCheck); the examples pin 7.
//
// With no tsc, a quick path for `longshot-mod test` and the build: Node's own module.stripTypeScriptTypes (Node 22.13 or
// later, 23.2 or later), one file at a time, in memory. Erasable syntax only, so enums, namespaces and parameter
// properties are refused, with a message saying so; it has no JSX, so a mod with a .tsx is NoCompilerError here, as with
// no compiler at all. NoCompilerError's message says what to install.
// No bundling, nothing downloaded: relative imports stay as written, naming the built file (`./format.js`).

import fs from "node:fs";
import os from "node:os";
import path from "node:path";
import { spawnSync } from "node:child_process";
import * as nodeModule from "node:module";

const INSTALL = "in the mod's folder: npm install (its devDependencies), or npm install --save-dev typescript@7; or "
  + "set LONGSHOT_TSC to a tsc, or put one on the PATH";

/** Raised when a TypeScript file must be compiled and no compiler is there. Exit code 77 (skipped) in the commands. */
export class NoCompilerError extends Error {
  constructor(modDir, { tsx = false } = {}) {
    super(tsx
      ? `no TSX compiler for ${modDir}: the mod has a .tsx file and no tsc was found, and Node's type stripping has no `
        + `JSX. Install TypeScript (${INSTALL})`
      : `no TypeScript compiler for ${modDir}: no tsc was found, and this Node (${process.version}) has no `
      + "module.stripTypeScriptTypes (Node 22.13 or later, or 23.2 or later). Either install TypeScript "
      + `(${INSTALL}), or use a newer Node`);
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

// ---- tsc ----

const versions = new Map();   // tsc command (joined) -> its version, or null when it did not run

function isFile(p) {
  try {
    return fs.statSync(p).isFile();
  } catch {
    return false;
  }
}

// A typescript package's tsc, run with this Node: {cmd, path}, or null
function fromPackage(pkgFile) {
  try {
    const pkg = JSON.parse(fs.readFileSync(pkgFile, "utf8"));
    const bin = typeof pkg.bin === "string" ? pkg.bin : pkg.bin?.tsc;
    const script = bin && path.join(path.dirname(pkgFile), bin);
    return script && isFile(script) ? { cmd: [process.execPath, script], path: script } : null;
  } catch {
    return null;
  }
}

// How to run a tsc found as a file (LONGSHOT_TSC, the PATH): a script for Node (a .js, or a #! line naming node:
// node_modules/.bin/tsc is one) with this Node; npm's Windows shim (tsc.cmd) through its package; else the file itself
// (a native tsc)
function fromFile(file) {
  if (!isFile(file))
    return null;
  if (/\.(cmd|bat|ps1)$/i.test(file) || (process.platform === "win32" && !/\.exe$/i.test(file))) {
    // (npm's global shims sit beside node_modules/typescript, a project's in node_modules/.bin beside typescript/)
    for (const pkg of [path.join(path.dirname(file), "node_modules", "typescript", "package.json"),
      path.join(path.dirname(file), "..", "typescript", "package.json")])
      if (isFile(pkg))
        return fromPackage(pkg);
    if (/\.(cmd|bat|ps1)$/i.test(file))
      return null;
  }
  const real = fs.realpathSync(file);
  let head = "";
  try {
    const fd = fs.openSync(real, "r");
    const buf = Buffer.alloc(128);
    head = buf.subarray(0, fs.readSync(fd, buf, 0, 128, 0)).toString("latin1");
    fs.closeSync(fd);
  } catch {
    return null;
  }
  if (/\.[cm]?js$/.test(real) || /^#!.*\bnode\b/.test(head.split("\n")[0]))
    return { cmd: [process.execPath, real], path: file };
  return { cmd: [real], path: file };
}

function onPath(name) {
  const names = process.platform === "win32" ? [`${name}.cmd`, `${name}.exe`, name] : [name];
  for (const dir of (process.env.PATH ?? "").split(path.delimiter))
    for (const n of names)
      if (dir && isFile(path.join(dir, n)))
        return path.join(dir, n);
  return null;
}

function tscVersion(cmd) {
  const key = cmd.join("\0");
  if (!versions.has(key)) {
    const r = spawnSync(cmd[0], [...cmd.slice(1), "--version"], { encoding: "utf8", windowsHide: true });
    const m = r.status === 0 && /Version\s+(\S+)/.exec(r.stdout ?? "");
    versions.set(key, m ? m[1] : null);
  }
  return versions.get(key);
}

/**
 * The tsc for a mod's folder: {cmd: [program, ...args], path, version, name: "typescript 7.0.2", from}, or null when
 * there is none (see the top of this file for the order).
 */
export function findTsc(modDir) {
  modDir = path.resolve(modDir);
  const candidates = [];
  for (let dir = modDir; ;) {
    const pkg = path.join(dir, "node_modules", "typescript", "package.json");
    if (isFile(pkg))
      candidates.push(() => ({ ...fromPackage(pkg), from: `the mod's ${path.relative(modDir, path.dirname(pkg)) || "."}` }));
    const up = path.dirname(dir);
    if (up === dir)
      break;
    dir = up;
  }
  if (process.env.LONGSHOT_TSC)
    candidates.push(() => ({ ...fromFile(path.resolve(process.env.LONGSHOT_TSC)), from: "LONGSHOT_TSC" }));
  candidates.push(() => {
    const p = onPath("tsc");
    return p ? { ...fromFile(p), from: "the PATH" } : null;
  });
  for (const candidate of candidates) {
    const t = candidate();
    if (!t?.cmd)
      continue;
    const version = tscVersion(t.cmd);
    if (version)
      return { ...t, version, name: `typescript ${version}` };
  }
  return null;
}

/** Runs tsc with these arguments, in `cwd`: spawnSync's result (stdout and stderr as text). */
export function runTsc(tsc, args, { cwd, stdio } = {}) {
  return spawnSync(tsc.cmd[0], [...tsc.cmd.slice(1), ...args], { cwd, stdio, encoding: "utf8", windowsHide: true,
    maxBuffer: 64 * 1024 * 1024 });
}

const posix = (p) => p.split(path.sep).join("/");

/** The mod's tsconfig.json as tsc reads it (its "extends" followed): its compilerOptions, {} when it has none. */
export function tsconfigOf(modDir, tsc) {
  const file = path.join(modDir, "tsconfig.json");
  if (!fs.existsSync(file))
    return {};
  const r = runTsc(tsc, ["--showConfig", "-p", file], { cwd: modDir });
  if (r.status !== 0)
    throw new Error(`${file}: tsc cannot read it:\n${(r.stdout + r.stderr).trim()}`);
  return JSON.parse(r.stdout).compilerOptions ?? {};
}

const ABOVE_ES2023 = /^es(202[4-9]|20[3-9]\d|next)$/i;

/** What tsc's build says of the mod's tsconfig.json before it builds. */
export function tsconfigWarnings(options) {
  return typeof options.target === "string" && ABOVE_ES2023.test(options.target)
    ? ["tsconfig.json's target is above ES2023, the language the game's QuickJS-ng runs (spec 7.2): newer syntax "
      + "reaches the game as written and may not parse there"]
    : [];
}

/**
 * Compiles a mod's TypeScript with tsc into a temporary folder and reads back what it wrote.
 * rootDir: the folder the outputs are laid out from; include and files: what to compile (absolute paths, include's
 * may be globs); declarations: write .d.ts only (and keep the mod's "types", which they are inferred with).
 * @returns {{files: Map<string, string>, diagnostics: string, status: number}} files: rootDir-relative path ("/") ->
 *   text
 */
export function tscEmit(modDir, tsc, { rootDir, include = [], files = [], exclude = [], sourceMaps = false,
  declarations = false, options = tsconfigOf(modDir, tsc) } = {}) {
  modDir = path.resolve(modDir);
  const tmp = fs.mkdtempSync(path.join(os.tmpdir(), "longshot-tsc-"));
  try {
    const outDir = path.join(tmp, "out");
    const compilerOptions = {
      // what the game loads: ES modules, one per source file, laid out as the sources are under rootDir
      noEmit: false, outDir: posix(outDir), rootDir: posix(rootDir),
      module: "es2022", moduleResolution: "bundler", moduleDetection: "force", isolatedModules: true,
      // the build compiles; `longshot-mod check` checks types (tsc --noEmit)
      noCheck: true,
      sourceMap: !!sourceMaps, inlineSourceMap: false, inlineSources: false, sourceRoot: "",
      declaration: !!declarations, emitDeclarationOnly: !!declarations, declarationMap: false,
      composite: false, incremental: false, allowJs: false, checkJs: false, noEmitOnError: false,
      noEmitHelpers: false, importHelpers: false,   // (a helper import from "tslib" would not resolve in the game)
      newLine: "lf",
    };
    if (!declarations)
      compilerOptions.types = [];   // (types do not change the output, and the mod's may not be installed)
    // TSX: the game's own JSX runtime, longshot/ui/jsx-runtime (spec 11.2), unless the tsconfig.json says otherwise
    if (options.jsx === undefined)
      compilerOptions.jsx = "react-jsx";
    const jsx = compilerOptions.jsx ?? options.jsx;
    if (options.jsxImportSource === undefined && (jsx === "react-jsx" || jsx === "react-jsxdev"))
      compilerOptions.jsxImportSource = "longshot/ui";
    if (options.target === undefined)
      compilerOptions.target = "es2023";
    // (include always, so the mod's own is not inherited; files only when given: an empty one is an error)
    const config = { compilerOptions, ...(files.length ? { files: files.map(posix) } : {}), include: include.map(posix),
      exclude: exclude.map(posix) };
    const own = path.join(modDir, "tsconfig.json");
    if (fs.existsSync(own))
      config.extends = posix(own);
    const configFile = path.join(tmp, "tsconfig.json");
    fs.writeFileSync(configFile, JSON.stringify(config, null, 2));
    const r = runTsc(tsc, ["-p", configFile, "--pretty", "false"], { cwd: modDir });
    if (r.error)
      throw r.error;
    const out = new Map();
    if (fs.existsSync(outDir))
      for (const f of listFiles(outDir, { dotFiles: true }))
        out.set(posix(path.relative(outDir, f)), fs.readFileSync(f, "utf8"));
    return { files: out, diagnostics: (r.stdout + r.stderr).trim(), status: r.status ?? 1 };
  } finally {
    fs.rmSync(tmp, { recursive: true, force: true });
  }
}

// ---- the quick path: Node's type stripping ----

const quick = new Map();   // mod folder -> its quick compiler (or the NoCompilerError), per process

/**
 * The compiler for a mod's folder: tsc, else Node's type stripping, else NoCompilerError (thrown).
 * {name, kind: "tsc" | "node", tsc?, warnings} (and for "node", compile and compileMap, in memory).
 */
export function compilerFor(modDir) {
  modDir = path.resolve(modDir);
  const tsc = findTsc(modDir);
  if (tsc) {
    const warnings = [];
    const pinned = pinnedTypeScript(modDir);
    if (pinned && pinned !== tsc.version)
      warnings.push(`the mod's package.json pins typescript ${pinned}, and the tsc found (${tsc.from}) is ${tsc.version}: `
        + "dist/ is what that one builds (npm install in the mod's folder gets the pinned one)");
    return { name: tsc.name, kind: "tsc", tsc, warnings };
  }
  return stripCompiler(modDir);
}

// The typescript version a mod's package.json pins exactly ("7.0.2"), or null
function pinnedTypeScript(modDir) {
  try {
    const pkg = JSON.parse(fs.readFileSync(path.join(modDir, "package.json"), "utf8"));
    const v = pkg.devDependencies?.typescript ?? pkg.dependencies?.typescript;
    return typeof v === "string" && /^\d+\.\d+\.\d+$/.test(v) ? v : null;
  } catch {
    return null;
  }
}

/** Node's type stripping for a mod (the quick path), or NoCompilerError (thrown): none, or the mod has a .tsx. */
export function stripCompiler(modDir) {
  modDir = path.resolve(modDir);
  if (quick.has(modDir)) {
    const c = quick.get(modDir);
    if (c instanceof Error)
      throw c;
    return c;
  }
  if (typeof nodeModule.stripTypeScriptTypes !== "function" || hasTsx(modDir)) {
    const err = new NoCompilerError(modDir, { tsx: hasTsx(modDir) });
    quick.set(modDir, err);
    throw err;
  }
  const compiler = {
    name: `node ${process.version} strip-types`,
    kind: "node",
    warnings: [],
    compile(source, file) {
      try {
        return nodeModule.stripTypeScriptTypes(source, { mode: "strip" });
      } catch (err) {
        if (err?.code === "ERR_UNSUPPORTED_TYPESCRIPT_SYNTAX")
          throw new Error(`${file}: ${err.message}\n  Without tsc, longshot-mod compiles with Node's type stripping, `
            + "which takes erasable syntax only: no enum, namespace, parameter property (constructor(private x)) or "
            + "import =. Write those as plain JavaScript (an object of constants for an enum), or install TypeScript "
            + `(${INSTALL})`);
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
  quick.set(modDir, compiler);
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

/** Whether src/ holds a .tsx file (which only tsc compiles). */
export function hasTsx(modDir) {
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

/** Every file under `dir`, sorted, skipping node_modules and (unless dotFiles) dot files. Paths are absolute. */
export function listFiles(dir, { dotFiles = false } = {}) {
  const out = [];
  const walk = (d) => {
    for (const ent of fs.readdirSync(d, { withFileTypes: true }).sort((a, b) => (a.name < b.name ? -1 : a.name > b.name ? 1 : 0))) {
      if (ent.name === "node_modules" || (!dotFiles && ent.name.startsWith(".")))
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

// ---- where the fake game runs a TypeScript mod from ----

const fromSources = new Set();   // mod folders the fake game runs from src/ (the quick path), per process

/** The fake game runs this TypeScript mod from its sources, compiled on the fly with Node's type stripping (the quick
 *  path `longshot-mod test` takes with no tsc), not from dist/. */
export function runFromSources(modDir) {
  fromSources.add(path.resolve(modDir));
}

/** Whether the fake game runs this mod from src/ (runFromSources), not from its built dist/ as the game does. */
export function runsFromSources(modDir) {
  return fromSources.has(path.resolve(modDir)) && isTypeScriptMod(modDir);
}

const cache = new Map();   // file -> {mtimeMs, size, code}

/** A TypeScript file's JavaScript with Node's type stripping (the quick path); cached in memory until the file
 *  changes. */
export function compileFile(file, modDir = modRootOf(file) ?? path.dirname(file)) {
  const st = fs.statSync(file);
  const hit = cache.get(file);
  if (hit && hit.mtimeMs === st.mtimeMs && hit.size === st.size)
    return hit.code;
  const code = stripCompiler(modDir).compile(fs.readFileSync(file, "utf8"), file);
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
