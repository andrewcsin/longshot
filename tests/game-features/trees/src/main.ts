// Feature tests: a behaviour tree with new nodes, in the game. When the mod's flag "Ma4f642d0.Ask" changes, the mod
// spawns its Hopper (content.ts: an Octorok whose tree runs a new sequence and a hop first) 4 m ahead of Link, and logs
// its height above where it was made, the most over the next 3 s ("hopper rose <m>"), and that it is still there.

import { list, spawn } from "longshot/actors";
import { flags, update } from "longshot/game";
import log from "longshot/log";
import { state } from "longshot/player";

const ASK = "Ma4f642d0.Ask";
let asked = 0, key: string | null = null, frames = 0, base = NaN, top = NaN;

update.on(() => {
  if (flags.has(ASK) && flags.get(ASK) !== asked) {
    asked = flags.get(ASK);
    const at = state()?.position ?? { x: 0, y: 0, z: 0 };
    spawn({ type: ":Hopper", position: { x: at.x, y: at.y, z: at.z + 4 }, rotation: { yaw: 180 } }).then((k) => {
      log.info(`hopper: ${k === null ? "null" : "made"}`);
      key = k, frames = 0, base = NaN, top = NaN;   // (measured from the Hopper itself: the ground 4 m ahead is not Link's)
    });
  }
  if (key === null)
    return;
  const me = list().find((a) => a.key === key);
  if (me?.position) {
    if (Number.isNaN(base))
      base = me.position.y, top = me.position.y;   // (where it was made: its first position listed)
    top = Math.max(top, me.position.y);
  }
  if (++frames === 180) {
    log.info(`hopper rose ${(Number.isNaN(base) ? 0 : top - base).toFixed(2)}`);
    log.info(`hopper there: ${me !== undefined}`);
    key = null;
  }
});
