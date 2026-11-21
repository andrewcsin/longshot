// host.js in Node (a checkout, the npm package): the same interface over node:net and node:child_process
import { spawn } from "node:child_process";
import fs from "node:fs";
import net from "node:net";

function connect(path) {
  return new Promise((resolve, reject) => {
    const s = net.createConnection(path);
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
  gameDir: () => null,
  exePath: () => null,
  version: () => null,
  connect,
  spawnDetached(file, args, o = {}) {
    const out = o.log ? fs.openSync(o.log, "w") : "ignore";
    const c = spawn(file, args, { cwd: o.cwd, env: o.env, detached: true, stdio: ["ignore", out, out] });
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
  sleep: (ms) => new Promise((r) => setTimeout(r, ms)),
  manifest(text) {
    try {
      const m = JSON.parse(text);
      return m && typeof m.id === "string" ? { ok: true, id: m.id } : { ok: false, why: "it has no id", field: "id" };
    } catch (e) {
      return { ok: false, why: e.message, field: "" };
    }
  },
};
