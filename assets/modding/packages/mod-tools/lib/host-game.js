// host.js under the game exe: the game binary's mod tool (game/crates/script/src/modtool: QuickJS-ng, its natives in
// Rust), whose longshot:native and longshot:host its start puts in globalThis.__longshotNatives. Nothing is imported, so
// Node loads this file too, and never calls it.
const natives = () => globalThis.__longshotNatives;
const N = new Proxy({}, { get: (t, k) => natives().native[k] });
const H = new Proxy({}, { get: (t, k) => natives().host[k] });

// The game's own TypeScript compiler (oxc, the library the game compiles a mod with: script::ts), as lib/compile.js's
// loadCompiler gives a compiler: compile(source, rel) is the game's, its errors the game's words
function compiler() {
  const v = H.tsVersion();
  if (!v) return null;   // (a game built without it)
  const oxc = /oxc ([0-9][^;) ]*)/.exec(v)?.[1] ?? "?";
  return {
    name: `oxc ${oxc}`, version: oxc, from: "the game's", where: "the game's own compiler", dir: H.exePath(), warnings: [],
    compile(source, rel) {
      let r;
      try {
        r = H.transform(source, rel);
      } catch (e) {
        if (e instanceof SyntaxError) {
          const err = new Error(e.message);
          err.name = "CompileError";
          throw err;
        }
        throw e;
      }
      return { code: r.code, map: r.map ? JSON.parse(r.map) : null };
    },
  };
}

// ---- node:vm, as much of it as the fake game, the link check and the tests use, over the game's realms (each a
// context of the tool's QuickJS runtime: its own globals and intrinsics, values shared with the tools, as node:vm's
// contexts are). Differences from Node's, which the fake game is written to: a module's namespace is there once it is
// evaluated (not just linked); a link error (an export no module gives) is thrown by evaluate(), as QuickJS links at
// evaluation; a linker must give its module at once (it may be async, with no await before its return); a
// SyntheticModule's init runs when it is made; a context's sandbox object is copied onto its global, which
// createContext gives back (DONT_CONTEXTIFY's way). A realm lives until disposeContext (or disposeContexts) lets it go:
// the game's runtime keeps every realm it made, and its modules, until then, so a test run disposes those of each test
// (lib/test-runner.js) and the fake game those it is done with ----

const DONT_CONTEXTIFY = Symbol("vm_dont_contextify");
const realmIds = new WeakMap();   // a context (its realm's global) -> its realm
const moduleNames = new WeakMap(); // a context -> (a module's name in its realm -> the module object)
const live = new Map();          // a context not disposed yet -> the count of contexts made before it
let contextsMade = 0;
const namesOf = (context) => {
  if (!moduleNames.has(context)) moduleNames.set(context, new Map());
  return moduleNames.get(context);
};

function realmOf(context) {
  const id = realmIds.get(context);
  if (id === undefined)
    throw new TypeError("not a context vm.createContext made (under the game, a context is a realm of its own)");
  return id;
}

function createContext(sandbox, options = {}) {
  const [id, global] = H.realmNew(options?.name ?? "a context");
  if (sandbox && typeof sandbox === "object")
    Object.assign(global, sandbox);
  realmIds.set(global, id);
  live.set(global, contextsMade++);
  return global;
}

/** A context let go of: its realm disposed (its records with it), so the runtime frees it once nothing of it is left.
    Code of it that is still held runs on, but makes nothing more in it (vm's calls on it throw). Nothing for a context
    that is not one, or is gone already */
function disposeContext(context) {
  const id = realmIds.get(context);
  if (id === undefined)
    return;
  realmIds.delete(context);
  moduleNames.delete(context);
  live.delete(context);
  H.realmDispose(id);
}

/** The mark disposeContexts takes: the contexts made so far */
const contextMark = () => contextsMade;

/** Every context made since `mark` (contextMark's) and not disposed yet, disposed */
function disposeContexts(mark = 0) {
  for (const [context, n] of [...live])
    if (n >= mark)
      disposeContext(context);
}

class Script {
  constructor(code, options = {}) {
    this.code = String(code);
    this.filename = (typeof options === "string" ? options : options?.filename) ?? "evalmachine.<anonymous>";
  }

  runInContext(context, options = {}) {
    return H.realmRun(realmOf(context), this.code, this.filename, options?.timeout);
  }

  runInThisContext() {
    return H.evalHere(this.code, this.filename);
  }
}

class Module {
  constructor(mid, identifier, context, status) {
    this.__mid = mid;
    this.identifier = identifier;
    this.context = context;
    this.status = status;
    this.error = undefined;
    const names = namesOf(context);
    if (!names.has(identifier)) names.set(identifier, this);
  }

  get namespace() {
    return H.realmNamespace(this.__mid);
  }

  async link(linker) {
    if (this.status !== "unlinked")
      return;
    this.status = "linking";
    try {
      const names = namesOf(this.context);
      H.realmLink(this.__mid, (specifier, name, attributes) => {
        // (a name the realm had already is the identifier with #2, #3...: modtool/host.rs unique_name)
        const referencing = names.get(name) ?? names.get(name.replace(/#\d+$/, "")) ?? { identifier: name };
        return linker(specifier, referencing, { attributes, assert: attributes });
      });
      this.status = "linked";
    } catch (e) {
      this.status = "errored";
      this.error = e;
      throw e;
    }
  }

  evaluate(options = {}) {
    let p;
    try {
      p = H.realmEvaluate(this.__mid, options?.timeout);
    } catch (e) {
      this.status = "errored";
      this.error = e;
      throw e;
    }
    this.status = "evaluated";
    return Promise.resolve(p).then(() => undefined);
  }
}

class SourceTextModule extends Module {
  constructor(source, options = {}) {
    const context = options.context;
    const identifier = options.identifier ?? "vm:module";
    super(H.realmModule(realmOf(context), String(source), identifier), identifier, context, "unlinked");
  }
}

class SyntheticModule extends Module {
  constructor(names, init, options = {}) {
    const context = options.context;
    const identifier = options.identifier ?? "vm:synthetic";
    const exports = Object.create(null);
    for (const n of names)
      exports[n] = undefined;
    const setExport = (n, v) => {
      if (!names.includes(n))
        throw new ReferenceError(`Export '${n}' is not defined in module`);
      exports[n] = v;
    };
    init.call({ setExport, identifier });
    super(H.realmSynthetic(realmOf(context), exports, identifier), identifier, context, "linked");
    this.setExport = setExport;
  }
}

const vm = {
  constants: { DONT_CONTEXTIFY },
  createContext,
  isContext: (c) => realmIds.has(c),
  Script,
  SourceTextModule,
  SyntheticModule,
  runInContext: (code, context, options) => new Script(code, options).runInContext(context, options),
  runInThisContext: (code, options) => new Script(code, options).runInThisContext(),
};

// lib/link.js's linking, in QuickJS-ng as the game links a mod: each record a module of one realm, linked and never run.
// A record of names is a module that exports them and does nothing; each module's code gets one more import at its
// end, of a stop module whose body throws: a module runs only after all it imports has, so the first module evaluated
// is the stop and nothing of the mod runs. QuickJS's word for a name no module exports is said as Node's (the import's
// own specifier), so the check says the same in both
const STOP = "longshot-link:stop";
async function linkModules(entry, resolve) {
  const asked = new Map();   // id -> the specifier an import named it by
  const code = (r) => (r.code !== undefined ? r.code : "const v = undefined;\n"
    + (r.names.length ? `export { ${r.names.map((n) => `v as ${JSON.stringify(n)}`).join(", ")} };\n` : ""));
  const context = createContext(DONT_CONTEXTIFY, { name: "the link check" });
  try {
    await linkIn(context, entry, resolve, asked, code);
  } finally {
    disposeContext(context);   // (its records are done with: the check made them to link, never to run)
  }
}

async function linkIn(context, entry, resolve, asked, code) {
  const stop = new SourceTextModule(`throw ${JSON.stringify(STOP)};\n`, { context, identifier: STOP });
  const made = new Map();
  const make = (r) => {
    if (!made.has(r.id))
      made.set(r.id, new SourceTextModule(`${code(r)}\n;import ${JSON.stringify(STOP)};\n`, { context, identifier: r.id }));
    return made.get(r.id);
  };
  try {
    const root = make(entry);
    await root.link((specifier, referencing, extra) => {
      if (specifier === STOP)
        return stop;
      const r = resolve(specifier, referencing.identifier, extra?.attributes ?? {});
      if (!asked.has(r.id)) asked.set(r.id, specifier);
      return make(r);
    });
    // (the stop's throw is the evaluation's rejection: the link held)
    await root.evaluate().catch((e) => {
      if (e !== STOP) throw e;
    });
  } catch (e) {
    const m = /^Could not find export '(.*)' in module '(.*)'$/.exec(e?.message ?? "");
    if (m)
      throw new SyntaxError(`The requested module '${asked.get(m[2]) ?? m[2]}' does not provide an export named '${m[1]}'`);
    throw e;
  }
}

export default {
  inGame: true,
  gameDir: () => H.gameDir() || null,
  exePath: () => H.exePath() || null,
  version: () => H.version(),
  async connect(path) {
    const k = N.connect(path);
    return {
      send: async (line) => N.send(k, line),
      async readLine(ms) {
        const r = N.recvLine(k, ms);
        return r === false ? undefined : r;
      },
      close: () => N.close(k),
    };
  },
  spawnDetached: (file, args, o = {}) => N.spawnDetached(file, args, o.cwd, o.env, o.log ?? null),
  pidAlive: (pid) => N.pidAlive(pid),
  isTTY: (fd) => N.isatty(fd),
  /** A line the person types (the standard input), without its end; null at the input's end */
  readLine: () => N.readLine(0),
  sleep: async (ms) => N.sleep(ms),
  manifest: (text) => H.manifest(text),
  /** longshot mod format: the game binary's formatter over a mod's folder (game.h game_mod_format): its exit code */
  format: (dir, check) => H.format(dir, check),
  /** The command confined to these folders ({write, read}: lib/fence.js's), once, before the mod's code runs: the game's
   *  file calls refuse any other path from then on (ERR_ACCESS_DENIED; game/crates/script/src/modtool/fence.rs) */
  confine: ({ write = [], read = [] } = {}) => N.confine(write, read),
  /** The folders the command is confined to, [[path, writable]], or null while it is not */
  confined: () => N.confined(),
  compiler,
  helperSource: (specifier) => H.helper(specifier),
  linkModules,
  /** node:vm's subset over the game's realms (lib/vm.js): the fake game's, the link check's, the tests' */
  vm: () => vm,
  /** A script's completion value, run in a realm of its own (disposed after: what it gave back runs on) */
  runScript(text, filename) {
    const context = createContext(DONT_CONTEXTIFY, { name: filename });
    try {
      return new Script(text, { filename }).runInContext(context);
    } finally {
      disposeContext(context);
    }
  },
  /** A vm context let go of (its realm disposed); every one made since a mark (contextMark's); lib/vm.js's */
  disposeContext,
  contextMark,
  disposeContexts,
  /** The game's data readers (longshot mod data's, lib/game-data.js): zstd (with a dictionary or null), and over a
   *  decompressed file's bytes byml (its JSON text, read.row's rules), sarc ([[name, ArrayBuffer]]), msbt ([[label,
   *  text]]: read.text's plain text) and bars (its assets' names); archiveCode(language) as read.text takes it, or null */
  gameData: {
    zstd: (bytes, dict) => N.zstdDecompress(bytes, dict ?? null),
    byml: (bytes) => H.byml(bytes),
    sarc: (bytes) => H.sarc(bytes),
    msbt: (bytes) => H.msbt(bytes),
    bars: (bytes) => H.bars(bytes),
    archiveCode: (language) => H.archiveCode(language),
  },
};
