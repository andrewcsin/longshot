// Feature tests: longshot/actors' spawn and remove. When a flag of the mod's changes (its own flags in the game's list,
// content.ts: game.setFlag("Ma405dbba.Ask", n)), the mod spawns the type the flag "Ma405dbba.Type" names (1:
// Enemy_Octorok, 2: Obj_Pot_A_01, 3: a type the game has none of) 4 m ahead of Link (+z), and logs what came of it (its
// `spawned` comes in the frame its Promise settles, before the mod knows its key: the key is what the Promise gives);
// "Ma405dbba.Remove" takes away the last one it spawned, logged by its file (what spawn took; its type may be another:
// every pot's is "Pot").

import { remove, removed, spawn } from "longshot/actors";
import { flags, update } from "longshot/game";
import log from "longshot/log";
import { state } from "longshot/player";

const TYPES = ["", "Enemy_Octorok", "Obj_Pot_A_01", "Enemy_NoSuchActor"];
// (content.flag's names: the mod's word, "M" and the FNV-1a 32 of "features/spawn", then the flag's id)
const ASK = "Ma405dbba.Ask", TYPE = "Ma405dbba.Type", REMOVE = "Ma405dbba.Remove";
let asked = 0, removes = 0;
let last: string | null = null;
const mine = new Set<string>();

removed.on((e) => {
  if (mine.delete(e.key))
    log.info(`removed ${e.file}`);
});

update.on(() => {
  if (flags.has(ASK) && flags.get(ASK) !== asked) {
    asked = flags.get(ASK);
    const type = TYPES[flags.has(TYPE) ? flags.get(TYPE) : 1] || TYPES[1];   // (0, its start: an Octorok)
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
