// Feature tests: longshot/items, and the wallet (player.state's rupees and maxRupees). It logs what it sees, which the
// tests read (game.logs) in the fake game and in the game.

import { checked, granted, held } from "longshot/items";
import { update } from "longshot/game";
import player from "longshot/player";
import log from "longshot/log";

checked.on((e) => log.info(`checked ${e.location}${e.resets ? " (resets)" : ""}`));
granted.on((e) => log.info(`granted ${e.count} x ${e.item} (${e.reason})`));

let bombs: number | null | undefined;
let wallet = "";
update.on(() => {
  const b = held("Item_Bomb");
  if (b !== bombs) {
    bombs = b;
    log.info(`bombs held: ${b}`);
  }
  const p = player.state();
  const w = p ? `${p.rupees} / ${p.maxRupees}` : "";
  if (p && w !== wallet) {
    wallet = w;
    log.info(`wallet: ${w}`);
  }
});
