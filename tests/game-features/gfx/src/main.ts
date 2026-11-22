// Feature tests: longshot/gfx. A screen effect (the sepia shader of assets/modding/examples/sepia-photo, effects/), its info()
// read after half a second and its params changed; and world shapes around Link (gfx.world): a ring that follows him and
// a label, made once in play and moved with him.

import type { Effect, WorldShape } from "longshot";
import gfx from "longshot/gfx";
import { update } from "longshot/game";
import player from "longshot/player";
import log from "longshot/log";

const effect: Effect = gfx.effect({ shader: "effects/sepia.glsl", at: "afterUpscale",
  params: { amount: 0.5, vignette: 0.2, tint: [1.07, 0.74, 0.43] } });
log.info("effect: made");

let frames = 0, ring: WorldShape | null = null, label: WorldShape | null = null;
update.on(() => {
  frames++;
  if (frames === 30) {
    const i = effect.info();
    log.info(`effect: ${i.state} at ${i.at}, ${i.enabled ? "on" : "off"}`);
    effect.set({ amount: 0.9 });
    effect.setEnabled(false);
    log.info(`effect: ${effect.info().enabled ? "on" : "off"} after setEnabled(false)`);
  }
  const p = player.state();
  if (!p)
    return;
  if (!ring || !label) {
    ring = gfx.world.circle(p.position, 1.5, { color: "#40c0ff", width: 2, occlude: "fade" });
    label = gfx.world.billboard({ x: p.position.x, y: p.position.y + 2, z: p.position.z }, { text: "Link", size: 0.25 });
    log.info("world: ring and label made");
  } else {
    ring.moveTo(p.position);
    label.moveTo({ x: p.position.x, y: p.position.y + 2, z: p.position.z });
  }
});
