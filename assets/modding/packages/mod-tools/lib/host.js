// The host `longshot mod`'s commands run on: the game itself (QuickJS-ng under the game exe, the game binary's mod tool,
// game/crates/script/src/modtool: the game's own parts and system calls, host-game.js) or Node (a checkout, the npm
// package: host-node.js). The same interface either way:
//
//   inGame                  true under the game exe
//   gameDir() exePath() version()   the game's folder, its exe and its version (null in Node)
//   connect(path)           a local socket (Linux) or named pipe (Windows): {send(line), readLine(ms), close()}, async;
//                           readLine gives null when nothing came in ms, undefined at the end
//   spawnDetached(file, args, {cwd, env, log})   a process of its own, its output into log: its pid
//   pidAlive(pid)  sleep(ms)  manifest(text)
//   isTTY(fd)  readLine()     whether fd is a terminal; a line typed at the standard input (null at its end)
//   vm()                    node:vm's subset the fake game uses (lib/vm.js): Node's own, or the game's realms
//   disposeContext(c)  contextMark()  disposeContexts(mark)   a vm context let go of, or all made since a mark
//                           (the game's realms; nothing in Node, whose collector frees them)
//   confine({write, read})  the command confined to these folders, once (lib/fence.js; nothing in Node); confined()
//   gameData                the game's data readers (zstd, byml, sarc, msbt, bars, archiveCode: longshot mod data's), null
//                           in Node
//
// Both are imported, and neither imports what the other host lacks at its top (no top-level await: QuickJS-ng does not
// settle a module imported later that depends on an async one): host-game.js reads the game's natives from the global
// the game's mod tool sets, host-node.js takes Node's own modules with require when a call needs them.
import game from "./host-game.js";
import node from "./host-node.js";

const inGame = !globalThis.process?.versions?.node;
export default inGame ? game : node;
