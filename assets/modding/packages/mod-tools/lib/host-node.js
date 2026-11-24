// host.js in Node (a checkout, the npm package): the same interface over node:net, node:child_process and node:vm
import fs from "node:fs";
import { createRequire } from "node:module";

// (Node's own modules, taken when a call needs them: the game exe loads this file too, which has no node:net or node:vm)
const require = createRequire(import.meta.url);
const inNode = !!globalThis.process?.versions?.node;
const vmOf = () => require("node:vm");

// lib/link.js's linking: each record a vm module of one realm, linked and never run. Needs --experimental-vm-modules
// (bin/longshot-mod.js passes it): without, there is none
async function linkModules(entry, resolve) {
  const vm = vmOf();
  const context = vm.createContext(Object.create(null), { codeGeneration: { strings: false, wasm: false } });
  const made = new Map();
  const make = (r) => {
    if (!made.has(r.id))
      made.set(r.id, r.code !== undefined ? new vm.SourceTextModule(r.code, { context, identifier: r.id })
        : new vm.SyntheticModule(r.names, () => {}, { context, identifier: r.id }));
    return made.get(r.id);
  };
  await make(entry).link((specifier, referencing, extra) => make(resolve(specifier, referencing.identifier,
    extra?.attributes ?? {})));
}

function connect(path) {
  return new Promise((resolve, reject) => {
    const s = require("node:net").createConnection(path);
    const lines = [];
    let buf = "", ended = false, waiter = null;
    const wake = () => {
      if (waiter) {
        const w = waiter;
        waiter = null;
        w();
      }
    };
    s.setEncoding("utf8");
    s.on("data", (d) => {
      buf += d;
      for (let i; (i = buf.indexOf("\n")) >= 0;) lines.push(buf.slice(0, i).replace(/\r$/, "")), buf = buf.slice(i + 1);
      if (lines.length) wake();
    });
    s.on("end", () => { ended = true; wake(); });
    s.on("close", () => { ended = true; wake(); });
    s.once("error", reject);
    s.once("connect", () => {
      s.removeListener("error", reject);
      s.on("error", () => { ended = true; wake(); });
      resolve({
        send: async (line) => s.write(line),
        readLine(ms) {
          return new Promise((r) => {
            const take = () => r(lines.length ? lines.shift() : undefined);
            if (lines.length || ended) return take();
            const t = ms >= 0 ? setTimeout(() => { waiter = null; r(null); }, ms) : null;
            waiter = () => { if (t) clearTimeout(t); take(); };
          });
        },
        close: () => s.destroy(),
      });
    });
  });
}

export default {
  inGame: false,
  linkModules: inNode && typeof vmOf().SourceTextModule === "function" ? linkModules : null,
  /** node:vm itself (lib/vm.js): the fake game's realms, the link check's, the tests' */
  vm: () => vmOf(),
  // (a context of Node's is freed by its collector once nothing holds it: nothing to dispose)
  disposeContext() {},
  contextMark: () => 0,
  disposeContexts() {},
  /** A script's completion value, run in a realm of its own */
  runScript: (text, filename) => new (vmOf().Script)(text, { filename }).runInContext(vmOf().createContext(Object.create(null))),
  compiler: () => null,     // (Node's is oxc-transform: lib/compile.js finds it)
  helperSource: () => null,
  gameDir: () => null,
  exePath: () => null,
  version: () => null,
  connect,
  spawnDetached(file, args, o = {}) {
    const out = o.log ? fs.openSync(o.log, "w") : "ignore";
    const c = require("node:child_process").spawn(file, args, { cwd: o.cwd, env: o.env, detached: true, stdio: ["ignore", out, out] });
    c.unref();
    return c.pid;
  },
  pidAlive(pid) {
    try {
      process.kill(pid, 0);
      return true;
    } catch (e) {
      return e.code === "EPERM";
    }
  },
  isTTY: (fd) => require("node:tty").isatty(fd),
  /** A line the person types (the standard input), without its end, read a byte at a time; null at the input's end */
  readLine() {
    const one = Buffer.alloc(1), bytes = [];
    let any = false;
    for (;;) {
      let n;
      try {
        n = fs.readSync(0, one, 0, 1, null);
      } catch (e) {
        if (e.code === "EAGAIN") continue;
        if (e.code === "EOF") break;
        throw e;
      }
      if (n <= 0) break;
      any = true;
      if (one[0] === 10) break;
      bytes.push(one[0]);
    }
    return any ? Buffer.from(bytes).toString("utf8").replace(/\r+$/, "") : null;
  },
  sleep: (ms) => new Promise((r) => setTimeout(r, ms)),
  format: null,     // (the formatter is the game binary's: longshot mod format runs in its exe)
  confine() {},     // (Node confines nothing: it runs with its user's rights, as any program they start)
  confined: () => null,
  gameData: null,   // (the game's data readers are the game's: longshot mod data runs in its exe)
  manifest(text) {
    try {
      const m = JSON.parse(text);
      return m && typeof m.id === "string" ? { ok: true, id: m.id } : { ok: false, why: "it has no id", field: "id" };
    } catch (e) {
      return { ok: false, why: e.message, field: "" };
    }
  },
};
