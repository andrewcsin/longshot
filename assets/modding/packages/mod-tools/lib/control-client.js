// A client of the game's control bridge (host/control.c; docs/dev/reference/control-bridge.md): one JSON request a line,
// its reply by id, events between them. Over host.js's connect, so it runs under the game exe and in Node alike.
import host from "./host.js";
import { controlOf, devSocket } from "./game-find.js";

export class BridgeError extends Error {}

export async function connectBridge(socket) {
  let conn;
  try {
    conn = await host.connect(socket);
  } catch (e) {
    throw new BridgeError(`no game answers on ${socket} (${e.code ?? e.message})`);
  }
  let next = 1;
  const events = [];
  const client = {
    /** The reply to {cmd, ...args}: its object; an Error with .code (the bridge's error) when it says no */
    async request(cmd, args = {}, ms = 10000) {
      const id = next++;
      await conn.send(JSON.stringify({ id, cmd, ...args }) + "\n");
      const until = Date.now() + ms;
      for (;;) {
        const left = until - Date.now();
        if (left <= 0) throw new BridgeError(`the game did not answer ${cmd} in ${ms / 1000} s`);
        const line = await conn.readLine(left);
        if (line === undefined) throw new BridgeError(`the game closed the connection during ${cmd}`);
        if (line === null) continue;
        let msg;
        try {
          msg = JSON.parse(line);
        } catch {
          continue;
        }
        if (msg.id !== id) {
          if (msg.event) events.push(msg);
          continue;
        }
        if (!msg.ok) {
          const e = new BridgeError(msg.message || msg.error || `${cmd} was refused`);
          e.code = msg.error;
          throw e;
        }
        return msg;
      }
    },
    /** The next event (a subscription's), null when none came in ms, undefined when the game went */
    async event(ms) {
      if (events.length) return events.shift();
      const until = Date.now() + ms;
      for (;;) {
        const left = ms < 0 ? -1 : until - Date.now();
        if (ms >= 0 && left <= 0) return null;
        const line = await conn.readLine(left);
        if (line === undefined) return undefined;
        if (line === null) return null;
        try {
          const msg = JSON.parse(line);
          if (msg.event) return msg;
        } catch {
          // (not a line of the protocol)
        }
      }
    },
    close: () => conn.close(),
  };
  return client;
}

/** That the bridge has a mod command (status's modCommands): a BridgeError saying so when it has not (an older game) */
export async function needCommand(bridge, cmd) {
  const s = await bridge.request("status");
  if (!(s.modCommands ?? []).includes(cmd))
    throw new BridgeError(`this game's control bridge has no ${cmd} (a game older than it: build it again)`);
  return s;
}

/** The running game of a game folder: its bridge (logs/control.json's socket while its process runs, else `run`'s
    private one), or a BridgeError */
export async function bridgeForGame(gameFolder) {
  const c = controlOf(gameFolder, host.pidAlive);
  return connectBridge(c?.alive ? c.socket : devSocket(gameFolder, process.env).path);
}
