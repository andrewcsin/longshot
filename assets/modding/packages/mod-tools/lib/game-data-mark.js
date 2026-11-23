// The line `longshot mod data`'s output carries (lib/game-data.js), and the check that keeps such a file out of a mod:
// `longshot mod pack` and `longshot mod lint` refuse a mod folder that holds one. Its names and texts are the player's
// own game's, which never leave their PC (CONTRIBUTING's rule): not in a mod, a package or a repository.
import fs from "node:fs";
import path from "node:path";

/** The output's "notice" (the second key, near its start, however it is formatted) */
export const GAME_DATA_NOTICE = "longshot mod data: made on this PC from the player's own game (its names and texts). "
  + "Keep it on this PC: never put it in a mod, a package, a repository, an issue or a chat.";
const MARK = "longshot mod data: made on this PC from the player's own game";
const HEAD = 4096;   // (how much of a file is looked at)

/** Whether the file is `longshot mod data`'s output (its notice in its first 4 KiB) */
export function isGameData(file) {
  let fd = null;
  try {
    fd = fs.openSync(file, "r");
    const buf = Buffer.alloc(HEAD);
    const n = fs.readSync(fd, buf, 0, HEAD, 0);
    return buf.subarray(0, n).toString("latin1").includes(MARK);
  } catch {
    return false;
  } finally {
    if (fd !== null)
      try { fs.closeSync(fd); } catch { /* (closed) */ }
  }
}

const small = (p) => {   // (a file larger than the output can be is not looked at: under the game a file opened is read whole)
  try {
    return fs.statSync(p).size <= 2 ** 30;
  } catch {
    return false;
  }
};

/** The files of the mod's folder that are `longshot mod data`'s output, relative with "/": every file, packed or not, dot
 *  files too (node_modules and .git left out) */
export function gameDataFiles(modDir) {
  const out = [];
  const walk = (d) => {
    let ents;
    try {
      ents = fs.readdirSync(d, { withFileTypes: true });
    } catch {
      return;
    }
    for (const ent of ents) {
      if (ent.name === "node_modules" || ent.name === ".git" || ent.name === ".jj")
        continue;
      const p = path.join(d, ent.name);
      if (ent.isDirectory())
        walk(p);
      else if (ent.isFile() && small(p) && isGameData(p))
        out.push(path.relative(modDir, p).split(path.sep).join("/"));
    }
  };
  walk(modDir);
  return out.sort();
}

/** What pack and lint say of such a file */
export const gameDataProblem = (name) => `${name}: longshot mod data's reference of your own game (its names and texts), `
  + "which must never be in a mod's folder, a package or a repository: delete it (the launcher keeps its own copy in its "
  + "cache, and longshot mod data --out writes one anywhere outside the mod)";
