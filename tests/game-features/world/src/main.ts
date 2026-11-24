// Feature tests: where Link is. world.ray (a ray straight down from Link, once in play: what it hit by default, with the
// characters turned off, and every hit along it with rayAll), the shapes (a sphere swept down from Link's chest, and one
// put at his feet), and Link's moves logged (a metre or more), which the tests' player.setPosition and teleport make.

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
      const from = { x: p.position.x, y: p.position.y + 1, z: p.position.z };
      const to = { x: p.position.x, y: p.position.y - 10, z: p.position.z };
      const hit = world.ray(from, to);
      log.info(hit ? `ray: ${hit.hit ? `hit ${hit.kind}` : "missed"} at y ${hit.position.y.toFixed(1)}, Link at y ${p.position.y.toFixed(1)}` : "ray: no world");
      const past = world.ray(from, to, { characters: false });
      log.info(past ? `ray without characters: ${past.hit ? `hit ${past.kind}` : "missed"} at y ${past.position.y.toFixed(1)}` : "ray without characters: no world");
      const all = world.rayAll(from, to);
      log.info(all ? `rayAll: ${all.map((h) => h.kind).join(", ") || "nothing"}` : "rayAll: no world");
    }
    if (!has("world.sphereCast")) {
      log.info("shapes: not in this build");
    } else {
      const chest = { x: p.position.x, y: p.position.y + 1, z: p.position.z };
      const down = { x: p.position.x, y: p.position.y - 10, z: p.position.z };
      const s = world.sphereCast(chest, down, 0.3);
      log.info(s ? `sphereCast: ${s.hit ? `hit ${s.kind}` : "missed"}, its centre at y ${s.center.y.toFixed(1)}, Link at y ${p.position.y.toFixed(1)}` : "sphereCast: no world");
      const o = world.overlapSphere({ x: p.position.x, y: p.position.y + 0.1, z: p.position.z }, 0.3);
      log.info(o ? `overlapSphere: ${o.map((h) => h.kind).join(", ") || "nothing"}` : "overlapSphere: no world");
    }
  }
  if (!last || Math.hypot(p.position.x - last.x, p.position.y - last.y, p.position.z - last.z) >= 1) {
    last = { ...p.position };
    log.info(`at ${last.x.toFixed(1)} ${last.y.toFixed(1)} ${last.z.toFixed(1)}`);
  }
});
