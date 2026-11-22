// Feature tests: longshot/rules. Link takes half, deals double; every actor but Link is set up with at least 50 quarter
// hearts of maximum life (actorLife: what a game run confirms by reading the actors' maxLife); a placement's reward;
// and the dealt rule removed when the test's flag "features.rules.remove" is 1 (fake game).

import { actorLife, damageDealt, damageTaken, remove, rewards } from "longshot/rules";
import { list } from "longshot/actors";
import { flags, update } from "longshot/game";
import log from "longshot/log";

damageTaken.add({ scale: 0.5 });
const dealt = damageDealt.add({ scale: 2, where: { sourceKind: "player" } });
actorLife.add({ min: 50 });
// (one mod at a time sets what places give: in the suite features/placements may hold that claim, which is no fault of this
//  mod's; its other rules stand, as a mod's would)
try {
  rewards.add({ where: { location: "KokiriForest/00a1b2c3d4e5f607" }, give: { item: "Item_Bomb" } });
} catch (e) {
  if (!(e instanceof Error) || e.name !== "ClaimError")
    throw e;
  log.info(`rules: rewards left to another mod (${e.message})`);
}
log.info("rules: added");

let removed = false;
let told = false;
update.on(() => {
  if (!removed && flags.has("features.rules.remove") && flags.get("features.rules.remove") === 1) {
    removed = true;
    log.info(`rules: dealt removed ${remove(dealt)}`);
  }
  if (!told) {
    const big = list().filter((a) => a.type !== "Player" && a.maxLife !== null);
    if (big.length) {
      told = true;
      log.info(`actorLife: ${big.map((a) => `${a.type} ${a.maxLife}`).join(", ")}`);
    }
  }
});
