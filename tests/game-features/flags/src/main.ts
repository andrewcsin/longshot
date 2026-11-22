// Feature tests: flags. The game's flags (game.flags has/get/set, flagChanged), the mod's own flag in the game's list
// (content.flag, content.ts: "<word>.Seen", set once in play), and its save flags (storage.save.flags: mod.json's
// saveFlags, committed with the game's save and back to the slot's values when the game reads it again: what they read
// at each load is logged).

import game, { flagChanged, flags, update } from "longshot/game";
import { save } from "longshot/storage";
import log from "longshot/log";

const LIFE = "PlayerStatus.Life";
let watching = false;   // (flagChanged names a flag the build's list has: subscribed once it has it)

// (content.flag's name: the mod's word, "M" and the FNV-1a 32 of its id in 8 hex digits, then the flag's id)
let h = 0x811c9dc5;
for (const c of "features/flags")
  h = Math.imul(h ^ c.charCodeAt(0), 0x01000193) >>> 0;
export const SEEN = `M${h.toString(16).padStart(8, "0")}.Seen`;

save.loaded.on(() => {
  log.info(`save flags at load: loads ${save.flags.get("loads")}, touched ${save.flags.get("touched")}`);
  save.flags.set("loads", Math.min(999, save.flags.get("loads") + 1));
});
let said = false, seen = false;
update.on(() => {
  if (game.state().mode !== "play")
    return;
  if (!watching && flags.has(LIFE)) {
    watching = true;
    try {
      flagChanged.on((e) => log.info(`changed ${e.flag}: ${e.previous} -> ${e.value}`), { flag: LIFE });
    } catch (err) {   // (the fake game's Link is no flag of its list until a test sets the flag)
      log.info(`flagChanged: ${err}`);
    }
  }
  if (!said) {
    said = true;
    log.info(`game flags: has ${LIFE} ${flags.has(LIFE)}, ${flags.has(LIFE) ? flags.get(LIFE) : "-"}`);
  }
  if (save.slot() !== null && save.flags.get("touched") === 0) {
    save.flags.set("touched", 1);
    log.info(`save flags: ${save.flags.names().join(",")}, touched ${save.flags.get("touched")}`);
  }
  if (!seen && flags.has(SEEN)) {
    seen = true;
    log.info(`own flag ${SEEN}: ${flags.get(SEEN)}, set ${flags.set(SEEN, 1)}`);
  }
});
