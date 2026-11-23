// host.js under the game exe (host/modtool/natives.c's longshot:native and longshot:host, which modtool.c's start puts in
// globalThis.__longshotNatives: nothing is imported, so Node loads this file too, and never calls it)
const natives = () => globalThis.__longshotNatives;
const N = new Proxy({}, { get: (t, k) => natives().native[k] });
const H = new Proxy({}, { get: (t, k) => natives().host[k] });

// The game's own TypeScript compiler (host/ts, oxc: the library the game compiles a mod with), as lib/compile.js's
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

// lib/link.js's linking, in QuickJS-ng as the game links a mod (natives.c link). A record of names is a module that
// exports them and does nothing. QuickJS's word for a name no module exports is said as Node's (the import's own
// specifier), so the check says the same in both
async function linkModules(entry, resolve) {
  const asked = new Map();   // id -> the specifier an import named it by
  const code = (r) => (r.code !== undefined ? r : { id: r.id, code: "const v = undefined;\n"
    + (r.names.length ? `export { ${r.names.map((n) => `v as ${JSON.stringify(n)}`).join(", ")} };\n` : "") });
  try {
    H.link(code(entry), (specifier, from, attributes) => {
      const r = resolve(specifier, from, attributes);
      if (!asked.has(r.id)) asked.set(r.id, specifier);
      return code(r);
    });
  } catch (e) {
    const m = /^Could not find export '(.*)' in module '(.*)'$/.exec(e?.message ?? "");
    if (m) {
      const err = new SyntaxError(`The requested module '${asked.get(m[2]) ?? m[2]}' does not provide an export named '${m[1]}'`);
      throw err;
    }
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
  compiler,
  helperSource: (specifier) => H.helper(specifier),
  linkModules,
  /** A script's completion value, run in a realm of its own */
  runScript: (text, filename) => H.evalScript(text, filename),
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
