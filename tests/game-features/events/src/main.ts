// Feature tests: the game's moments and the mod's own time. game.frame and update (each frame, update after frame),
// mapLoading and mapLoaded, saveWriting, paused, songPlayed, the time of day (game.state().timeOfDay), game.after and
// longshot/time, lifecycle.stopping and dev.enabled.

import game, { frame, mapLoaded, mapLoading, paused, saveWriting, songPlayed, update } from "longshot/game";
import { after, every } from "longshot/time";
import { stopping } from "longshot/lifecycle";
import dev from "longshot/dev";
import log from "longshot/log";

log.info(`dev: ${dev.enabled()}`);
let frames = 0, updates = 0, order = "";
frame.on(() => { frames++; if (order.length < 4) order += "f"; });
update.on(() => {
  updates++;
  if (order.length < 4) order += "u";
  if (updates === 4)
    log.info(`order: ${order}, frames ${frames}`);
});
mapLoading.on((e) => log.info(`map loading from ${e.from}`));
mapLoaded.on((e) => log.info(`map loaded ${e.map} from ${e.from}`));
saveWriting.on(() => log.info("save writing"));
paused.on((e) => log.info(`paused ${e.paused} (game ${e.game}, mod ${e.mod})`));
songPlayed.on((e) => log.info(`song ${e.song} on ${e.source}`));
songPlayed.on((e) => log.info(`sung only: ${e.song}`), { source: "microphone" });
songPlayed.on((e) => log.info(`storms only: ${e.source}`), { song: "songOfStorms" });
stopping.on((e) => log.info(`stopping: ${e.reason}`));

let ticks = 0;
after(0.5, () => log.info("time.after: half a second"));
every(0.25, () => { ticks++; if (ticks === 4) log.info("time.every: four quarters"); });
game.after(0.5, () => log.info("game.after: half a second of play"));

let hour: string | null = null;
update.on(() => {
  const s = game.state();
  if (s.mode !== "play" || s.timeOfDay === null)
    return;
  const h = String(Math.floor(s.timeOfDay));
  if (h !== hour) {
    hour = h;
    log.info(`time of day: ${s.timeOfDay.toFixed(1)}`);
  }
});
