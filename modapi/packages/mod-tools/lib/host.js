// The host `longshot mod`'s commands run on: the game itself (QuickJS-ng under the game exe, host/modtool/: the
// game's own parts and system calls, host-game.js) or Node (a checkout, the npm package: host-node.js). The same
// interface either way:
//
//   inGame                  true under the game exe
//   gameDir() exePath() version()   the game's folder, its exe and its version (null in Node)
//   connect(path)           a local socket (Linux) or named pipe (Windows): {send(line), readLine(ms), close()}, async;
//                           readLine gives null when nothing came in ms, undefined at the end
//   spawnDetached(file, args, {cwd, env, log})   a process of its own, its output into log: its pid
//   pidAlive(pid)  sleep(ms)  manifest(text)
const inGame = !globalThis.process?.versions?.node;
const impl = inGame ? await import("./host-game.js") : await import("./host-node.js");
export default impl.default;
