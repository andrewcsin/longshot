// Heart Log: writes Link's hearts to the log whenever they change. The smallest useful script mod, and the example
// docs/modding/scripting.md walks through. Plain JavaScript: no build step.

import { update } from "longshot/game";
import player from "longshot/player";
import log from "longshot/log";

/** @type {number | null} */
let last = null;

// `update` fires once per game frame, where the game's state is read consistently.
update.on(() => {
  const p = player.state();
  if (!p) {                // no Link: the title screen, loading
    last = null;
    return;
  }
  if (p.life !== last) {   // (never null here: mod.json requires player.state.life and player.state.maxLife)
    log.info(`hearts: ${p.life / 4} / ${p.maxLife / 4}`);   // life is in quarter hearts
    last = p.life;
  }
});
