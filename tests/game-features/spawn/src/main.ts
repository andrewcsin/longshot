// Feature tests: longshot/actors' spawn and remove. When a flag of the test's changes (game.setFlag("features.spawn.ask",
// n)), the mod spawns the type the flag "features.spawn.type" names (1: Enemy_Octorok, 2: Obj_Pot, 3: a type the game has
// none of) 4 m ahead of Link (+z), and logs what came of it (its `spawned` comes in the frame its Promise settles, before
// the mod knows its key: the key is what the Promise gives); "features.spawn.remove" takes away the last one it spawned.

import { remove, removed, spawn } from "longshot/actors";
import { flags, update } from "longshot/game";
import log from "longshot/log";
import { state } from "longshot/player";

const TYPES = ["", "Enemy_Octorok", "Obj_Pot", "Enemy_NoSuchActor"];
const ASK = "features.spawn.ask", TYPE = "features.spawn.type", REMOVE = "features.spawn.remove";
let asked = 0, removes = 0;
let last: string | null = null;
const mine = new Set<string>();

removed.on((e) => {
  if (mine.delete(e.key))
    log.info(`removed ${e.type}`);
});

update.on(() => {
  if (flags.has(ASK) && flags.get(ASK) !== asked) {
    asked = flags.get(ASK);
    const type = TYPES[flags.has(TYPE) ? flags.get(TYPE) : 1] ?? TYPES[1];
    const at = state()?.position ?? { x: 0, y: 0, z: 0 };
    spawn({ type, position: { x: at.x, y: at.y, z: at.z + 4 }, rotation: { yaw: 180 } }).then((key) => {
      log.info(`spawn ${type}: ${key === null ? "null" : "made"}`);
      if (key !== null)
        mine.add(key), last = key;
    });
  }
  if (flags.has(REMOVE) && flags.get(REMOVE) !== removes) {
    removes = flags.get(REMOVE);
    log.info(`remove: ${last !== null && remove(last)}`);
  }
});
