// Feature tests: where Link is. world.ray (a ray straight down from Link, once in play), and Link's moves logged (a
// metre or more), which the tests' player.setPosition and teleport make.

import { has } from "longshot";
import { update } from "longshot/game";
import player from "longshot/player";
import world from "longshot/world";
import log from "longshot/log";

let rayDone = false;
let last: { x: number; y: number; z: number } | null = null;
update.on(() => {
  const p = player.state();
  if (!p)
    return;
  if (!rayDone) {
    rayDone = true;
    if (!has("world.ray")) {
      log.info("ray: not in this build");
    } else {
      const hit = world.ray({ x: p.position.x, y: p.position.y + 1, z: p.position.z },
        { x: p.position.x, y: p.position.y - 10, z: p.position.z });
      log.info(hit ? `ray: ${hit.hit ? "hit" : "missed"} at y ${hit.position.y.toFixed(1)}` : "ray: no world");
    }
  }
  if (!last || Math.hypot(p.position.x - last.x, p.position.y - last.y, p.position.z - last.z) >= 1) {
    last = { ...p.position };
    log.info(`at ${last.x.toFixed(1)} ${last.y.toFixed(1)} ${last.z.toFixed(1)}`);
  }
});
