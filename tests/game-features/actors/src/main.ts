// Feature tests: longshot/actors. Its events logged, a bomb that appears lit (actors.light), and a few writes asked of
// the actors near Link when a flag of the test's says so (game.setFlag("features.actors.write", n), fake game only).

import { damaged, died, dropped, lifted, light, list, removed, spawned, thrown } from "longshot/actors";
import { flags, update } from "longshot/game";
import log from "longshot/log";

spawned.on((e) => {
  log.info(`spawned ${e.type}`);
  if (e.type === "Weapon_Bomb")
    log.info(`lit ${e.type}: ${light(e.actor)}`);
});
removed.on((e) => log.info(`removed ${e.type}`));
died.on((e) => log.info(`died ${e.type}`));
damaged.on((e) => log.info(`damaged ${e.type} by ${e.amount}, ${e.life} left (${e.sourceKind ?? "unknown"})`));
lifted.on((e) => log.info(`lifted ${e.type} (${e.lift})`));
thrown.on((e) => log.info(`thrown ${e.type}`));
dropped.on((e) => log.info(`dropped ${e.type} (${e.how})`));

const WRITE = "features.actors.write";
let done = 0;
update.on(() => {
  if (!flags.has(WRITE) || flags.get(WRITE) === done)
    return;
  done = flags.get(WRITE);
  for (const a of list({ typePrefix: "Enemy_" })) {
    const results = [a.actor.setLife(1), a.actor.setPosition({ x: 1, y: 2, z: 3 }), a.actor.setRotation({ yaw: 90, pitch: 0, roll: 0 }),
      a.actor.setVelocity({ x: 0, y: 5, z: 0 }), a.actor.setVisible(false)];
    log.info(`wrote ${a.type}: ${results.join(" ")}`);
  }
});
