// TypeScript for script mods (spec 7.2): a mod ships its sources (src/**/*.ts, and .tsx for a UI in TSX) and the game
// compiles each module as it loads it, with oxc (host/ts, linked into the game). There is no build step and no dist/.
// The fake game compiles them the same way, with oxc-transform, the npm build of the same oxc release (pinned in this
// package's dependencies, OXC_VERSION below) and the same options (OXC_OPTIONS, the twin of host/ts/src/lib.rs's
// options()): tests/test_modapi_ts.py checks that both give the same bytes for every example's sources.
//
// oxc-transform is found in this order:
//   1. this package's own (its dependency: npm install of @longshot/mod-tools brings it);
//   2. the mod's own: node_modules/oxc-transform in the mod's folder (never a folder above it);
//   3. LONGSHOT_OXC_TRANSFORM: a folder holding node_modules/oxc-transform, or the package's folder itself.
// With none, a TypeScript mod is NoCompilerError (exit 77 in the commands), saying what to install.
//
// Nothing is looked for above the mod's folder: a node_modules there is not the mod's (a folder of downloads, a clone of
// someone else's), and what is loaded from it runs with your rights. The commands say which they took (toolLine).
//
// A .js or .mjs module is not compiled: it runs as written, in the game too. Relative imports name a file of the mod:
// `./format.js` is ./format.js when there is one, else ./format.ts, else ./format.tsx (`.mjs`: `.mts`); `./format.ts`
// written out works too. Nothing is bundled, nothing downloaded.
//
// Under the game exe (`longshot mod check`, host/modtool/) the compiler is the game's own (lib/host.js compiler: host/ts,
// the library the game compiles a mod with), and nothing is looked for.
//
// tsc (TypeScript 7) is for `longshot-mod check` (tsc --noEmit) and a library's declarations (`longshot-mod types`): type
// checking is recommended, and nothing needs it to run. It is found in this order: the mod's own
// (node_modules/typescript in the mod's folder, never a folder above it), LONGSHOT_TSC, a tsc on the PATH. Under the game
// exe, where there may be no Node, a typescript package's tsc is its native program (@typescript/typescript-<os>-<cpu>
// beside it, which npm installs with TypeScript 7), else that package's script run by a node on the PATH.

import fs from "node:fs";
import os from "node:os";
import path from "node:path";
import { spawnSync } from "node:child_process";
import { createRequire } from "node:module";
import { pathToFileURL } from "node:url";
import host from "./host.js";

/** The oxc release the game links (host/ts/Cargo.toml) and this package depends on (package.json). */
export const OXC_VERSION = "0.157.0";

const INSTALL = `in the mod's folder: npm install (@longshot/mod-tools brings oxc-transform ${OXC_VERSION}), or npm `
  + `install --save-dev oxc-transform@${OXC_VERSION}; or set LONGSHOT_OXC_TRANSFORM to a folder that holds it`;

/** Raised when a TypeScript file must be compiled and oxc-transform is not there. Exit code 77 (skipped). */
export class NoCompilerError extends Error {
  constructor(modDir, why = "") {
    super(`no TypeScript compiler for ${modDir}: oxc-transform, the fake game's compiler, was not found${why}. `
      + `Install it (${INSTALL})`);
    this.name = "NoCompilerError";
    this.exitCode = 77;
  }
}

/** A module the game does not compile: its message is what the game says ("src/main.ts:3:7: Unexpected token"). */
export class CompileError extends Error {
  constructor(message) {
    super(message);
    this.name = "CompileError";
  }
}

/** Is this a TypeScript source the game compiles (.ts, .mts, .cts or .tsx; not a declaration file)? */
export const isTypeScript = (file) => /\.([mc]?ts|tsx)$/.test(file) && !/\.d\.[mc]?ts$/.test(file);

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

// ---- oxc ----

/**
 * The options of a module's compile, as the game's: `lang` from its name, a module, ES2023 (QuickJS-ng's language),
 * TSX for longshot/ui's automatic JSX runtime (spec 11.2), a source map. Keep with host/ts/src/lib.rs's options() and
 * its VERSION.
 */
/** The runtime helpers the game provides as modules (host/ts/src/lib.rs HELPERS, third_party/oxc-runtime): what oxc
 *  lowers `using` with. A module that needs another one is refused. The fake game serves them from @oxc-project/runtime,
 *  this package's dependency of the same release. */
export const OXC_HELPERS = ["usingCtx"];
export const HELPER_PREFIX = "@oxc-project/runtime/helpers/";

export function OXC_OPTIONS(rel) {
  return {
    lang: /\.tsx$/.test(rel) ? "tsx" : /\.[mc]?ts$/.test(rel) ? "ts" : /\.jsx$/.test(rel) ? "jsx" : "js",
    sourceType: "module",
    target: "es2023",
    jsx: { runtime: "automatic", importSource: "longshot/ui" },
    sourcemap: true,
  };
}

const loaded = new Map();   // resolved package folder -> its compiler (or the promise of it)
let current = null;         // the last compiler loaded: what compileFile uses

function packageDirs(modDir) {
  const out = [["the mod's", "the mod's node_modules", path.join(path.resolve(modDir), "node_modules", "oxc-transform")]];
  const env = process.env.LONGSHOT_OXC_TRANSFORM;
  if (env)
    for (const d of [path.join(env, "node_modules", "oxc-transform"), env])
      out.push(["LONGSHOT_OXC_TRANSFORM's", "LONGSHOT_OXC_TRANSFORM", path.resolve(d)]);
  return out.filter(([, , d]) => fs.existsSync(path.join(d, "package.json")));
}

async function load(spec, from) {
  const mod = await import(spec);
  const fn = mod.transformSync ?? mod.default?.transformSync;
  if (typeof fn !== "function")
    throw new Error(`${from}: oxc-transform has no transformSync`);
  return fn;
}

/**
 * The fake game's compiler for a mod: {name: "oxc-transform 0.157.0", version, from, where, dir, warnings, transform}.
 * Loaded once per process (an ES module, so this is async); NoCompilerError when there is none.
 */
export async function loadCompiler(modDir = ".") {
  if (host.inGame) {   // (the game's own: host/ts)
    const c = host.compiler();
    if (!c)
      throw new NoCompilerError(path.resolve(modDir), " (this game was built without its TypeScript compiler)");
    current = c;
    return c;
  }
  const tries = [];
  // (1. this package's own dependency, resolved from here)
  try {
    const req = createRequire(import.meta.url);
    const pkg = path.dirname(req.resolve("oxc-transform/package.json"));
    tries.push(["@longshot/mod-tools'", "@longshot/mod-tools' own dependency", pkg]);
  } catch {
    // (not installed beside this package)
  }
  tries.push(...packageDirs(modDir));
  for (const [from, where, dir] of tries) {
    if (!loaded.has(dir))
      loaded.set(dir, (async () => {
        const pkg = JSON.parse(fs.readFileSync(path.join(dir, "package.json"), "utf8"));
        const transform = await load(pathToFileURL(path.join(dir, pkg.main ?? "index.js")).href, dir);
        const warnings = pkg.version === OXC_VERSION ? [] : [`${from} oxc-transform is ${pkg.version}, not the `
          + `${OXC_VERSION} the game compiles with: what the fake game runs may differ from the game's (${INSTALL})`];
        return { name: `oxc-transform ${pkg.version}`, version: pkg.version, from, where, dir, warnings,
          transform };
      })().catch((err) => err));
    const c = await loaded.get(dir);
    if (!(c instanceof Error)) {
      current = c;
      return c;
    }
  }
  throw new NoCompilerError(path.resolve(modDir), tries.length ? " (found, but it did not load)" : "");
}

// "<rel>:<line>:<col>: <message> (<help>)" of an oxc error, as host/ts/src/lib.rs's describe() writes it: the line and
// column 1-based, the column in characters; the label's offset is a UTF-8 byte offset into the source
function describe(source, rel, e) {
  let msg = e.message ?? String(e);
  if (e.helpMessage)
    msg += ` (${e.helpMessage})`;
  const label = e.labels?.[0];
  if (!label)
    return `${rel}: ${msg}`;
  const bytes = Buffer.from(source, "utf8");
  let at = Math.min(label.start, bytes.length);
  while (at > 0 && (bytes[at] & 0xC0) === 0x80)
    at--;
  const before = bytes.subarray(0, at).toString("utf8");
  const lines = before.split("\n");
  return `${rel}:${lines.length}:${[...lines[lines.length - 1]].length + 1}: ${msg}`;
}

/**
 * One module compiled as the game compiles it: {code, map} (map: the source map's object, its "sources" [rel]). rel is
 * its path in the mod's folder ("src/main.ts"). CompileError when the game would refuse it.
 */
export function compileSource(compiler, source, rel) {
  if (source.includes("\0"))
    throw new CompileError(`${rel}: a NUL byte in the source`);
  if (compiler.compile)   // (the game's own, under the game exe: its errors are its own)
    try {
      return compiler.compile(source, rel);
    } catch (e) {
      throw e?.name === "CompileError" ? new CompileError(e.message) : e;
    }
  const r = compiler.transform(rel, source, OXC_OPTIONS(rel));
  const err = (r.errors ?? []).find((e) => (e.severity ?? "Error") === "Error");
  if (err)
    throw new CompileError(describe(source, rel, err));
  const helper = Object.keys(r.helpersUsed ?? {}).filter((h) => !OXC_HELPERS.includes(h)).sort()[0];
  if (helper)
    throw new CompileError(`${rel}: it uses a feature that compiles to oxc's runtime helper ${helper}, which the game `
      + "does not have: write it another way");
  return { code: r.code, map: r.map ?? null };
}

const helpers = new Map();   // helper name -> its module's source

/**
 * The source of a runtime helper a compiled module imports ("@oxc-project/runtime/helpers/usingCtx"), as the game serves
 * it (the same file of the same release), or null when the game has no such helper. Read from @oxc-project/runtime:
 * this package's dependency, else beside the oxc-transform loadCompiler found.
 */
export function helperSource(specifier) {
  if (!specifier.startsWith(HELPER_PREFIX) || !OXC_HELPERS.includes(specifier.slice(HELPER_PREFIX.length)))
    return null;
  const name = specifier.slice(HELPER_PREFIX.length);
  if (host.inGame)   // (the game's own, as it serves them)
    return host.helperSource(specifier);
  if (!helpers.has(name)) {
    const dirs = [];
    try {
      dirs.push(path.dirname(createRequire(import.meta.url).resolve("@oxc-project/runtime/package.json")));
    } catch {
      // (not installed beside this package)
    }
    if (current?.dir)
      dirs.push(path.join(path.dirname(current.dir), "@oxc-project", "runtime"));
    const file = dirs.map((d) => path.join(d, "src", "helpers", "esm", `${name}.js`)).find((f) => fs.existsSync(f));
    if (!file)
      throw new NoCompilerError(".", ` (no @oxc-project/runtime ${OXC_VERSION} for its helper ${name}: npm install in `
        + "@longshot/mod-tools' folder, or beside LONGSHOT_OXC_TRANSFORM's oxc-transform)");
    helpers.set(name, fs.readFileSync(file, "utf8"));
  }
  return helpers.get(name);
}

const cache = new Map();   // file -> {mtimeMs, size, code, map}

/**
 * A TypeScript file's JavaScript, compiled with the compiler loadCompiler gave (it must have run); cached in memory
 * until the file changes. rel: its path in the mod's folder (default: from modRootOf).
 */
export function compileFile(file, modDir = modRootOf(file) ?? path.dirname(file)) {
  if (!current)
    throw new NoCompilerError(path.resolve(modDir), " (loadCompiler was not called first)");
  const st = fs.statSync(file);
  const hit = cache.get(file);
  if (hit && hit.mtimeMs === st.mtimeMs && hit.size === st.size)
    return hit.code;
  const rel = path.relative(modDir, file).split(path.sep).join("/");
  const { code, map } = compileSource(current, fs.readFileSync(file, "utf8"), rel);
  cache.set(file, { mtimeMs: st.mtimeMs, size: st.size, code, map, rel });
  return code;
}

/** The source map of the last compile of file (compileFile), or null: lib/source-maps.js reads it for stack frames. */
export function compiledMap(file) {
  return cache.get(file)?.map ?? null;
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

// The Node a tsc script runs with: this one, or under the game exe (which is no Node) a node on the PATH, or null
const nodeExe = () => (host.inGame ? onPath("node") : process.execPath);

// TypeScript 7's own program beside a typescript package (npm installs @typescript/typescript-<os>-<cpu> with it, and
// its tsc script runs that), or null: what the game exe runs, which has no Node to run the script with
function nativeTsc(pkgDir) {
  const exe = path.join(path.dirname(pkgDir), "@typescript", `typescript-${process.platform}-${process.arch}`, "lib",
    process.platform === "win32" ? "tsc.exe" : "tsc");
  return isFile(exe) ? exe : null;
}

// A typescript package's tsc, run with this Node: {cmd, path}, or null
function fromPackage(pkgFile) {
  try {
    const pkg = JSON.parse(fs.readFileSync(pkgFile, "utf8"));
    const bin = typeof pkg.bin === "string" ? pkg.bin : pkg.bin?.tsc;
    const script = bin && path.join(path.dirname(pkgFile), bin);
    if (!script || !isFile(script))
      return null;
    const native = host.inGame ? nativeTsc(path.dirname(pkgFile)) : null;
    if (native)
      return { cmd: [native], path: script };
    const node = nodeExe();
    return node ? { cmd: [node, script], path: script } : null;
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
  if (/\.[cm]?js$/.test(real) || /^#!.*\bnode\b/.test(head.split("\n")[0])) {
    // (a typescript package's bin/tsc: its package's tsc, the native one under the game exe)
    const pkg = path.join(path.dirname(path.dirname(real)), "package.json");
    if (host.inGame && path.basename(path.dirname(path.dirname(real))) === "typescript" && isFile(pkg))
      return fromPackage(pkg);
    const node = nodeExe();
    return node ? { cmd: [node, real], path: file } : null;
  }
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
  const pkg = path.join(modDir, "node_modules", "typescript", "package.json");   // (the mod's own, never a folder above)
  if (isFile(pkg))
    candidates.push(() => ({ ...fromPackage(pkg), from: "the mod's node_modules" }));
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

/**
 * The line the commands print of the compiler or the tsc they took, and where from: "using oxc-transform 0.157.0 from
 * LONGSHOT_OXC_TRANSFORM (/path/to/it)", "using typescript 7.0.2 from the mod's node_modules (.../bin/tsc.js)".
 */
export function toolLine(tool) {
  return `using ${tool.name} from ${tool.where ?? tool.from} (${tool.dir ?? tool.path})`;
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

/** What `longshot-mod check` says of the mod's tsconfig.json (the game compiles at ES2023 whatever it says). */
export function tsconfigWarnings(options) {
  return typeof options.target === "string" && ABOVE_ES2023.test(options.target)
    ? ["tsconfig.json's target is above ES2023, the language the game's QuickJS-ng runs (spec 7.2): the game compiles "
      + "at ES2023, so the types may allow what the game's library does not have"]
    : [];
}

/**
 * Runs tsc's emit over a mod's TypeScript into a temporary folder and reads back what it wrote (a library's
 * declarations: lib/declarations.js; the game never runs tsc's JavaScript).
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
      // (emit only: `longshot-mod check` checks types, tsc --noEmit)
      noCheck: true,
      sourceMap: !!sourceMaps, inlineSourceMap: false, inlineSources: false, sourceRoot: "",
      declaration: !!declarations, emitDeclarationOnly: !!declarations, declarationMap: false,
      composite: false, incremental: false, allowJs: false, checkJs: false, noEmitOnError: false,
      noEmitHelpers: false, importHelpers: false,   // (a helper import from "tslib" would not resolve in the game)
      newLine: "lf",
    };
    if (!declarations)
      compilerOptions.types = [];   // (types do not change the output, and the mod's may not be installed)
    else if (options.typeRoots === undefined)
      // (the mod's "types" are looked for from the config's folder, this temporary one: from the mod's node_modules
      //  instead, where npm install put them; without them guard()'s const would be declared any, not a function)
      compilerOptions.typeRoots = [posix(path.join(modDir, "node_modules")), posix(path.join(modDir, "node_modules", "@types"))];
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

/** Is this a module the game loads (a .js, .mjs, .ts, .mts, .cts or .tsx file)? */
export const isModuleFile = (file) => /\.(m?js|[mc]?ts|tsx)$/.test(file) && !/\.d\.[mc]?ts$/.test(file);

/**
 * The file a relative import names, as the game resolves it (host/modapi/runtime.c): the file itself when it is there;
 * for a name ending in .js, else the .ts, else the .tsx of it (.mjs: .mts). Returns the file, or null when none is there.
 */
export function resolveSourceImport(target) {
  if (fs.existsSync(target) && fs.statSync(target).isFile())
    return target;
  const m = /^(.*)\.(m?)js$/.exec(target);
  if (m && fs.existsSync(`${m[1]}.${m[2]}ts`))
    return `${m[1]}.${m[2]}ts`;
  if (m && !m[2] && fs.existsSync(`${m[1]}.tsx`))
    return `${m[1]}.tsx`;
  return null;
}
