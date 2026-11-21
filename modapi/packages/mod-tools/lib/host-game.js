// host.js under the game exe (host/modtool/natives.c's longshot:native and longshot:host)
import * as N from "longshot:native";
import * as H from "longshot:host";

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
  sleep: async (ms) => N.sleep(ms),
  manifest: (text) => H.manifest(text),
};
