import { damaged, died, list, removed, spawn, spawned } from "longshot/actors";
import { state, update } from "longshot/game";
import player from "longshot/player";
import log from "longshot/log";

let phase = 0, frames = 0, key: string | null = null, before = 0, deathFrame = 0;
damaged.on((e) => { if (e.key === key) log.info(`native probe damaged ${JSON.stringify(e)}`); });
died.on((e) => {
  if (e.key !== key) return;
  deathFrame = frames;
  phase = 5;
  log.info("native probe died: game event");
});
removed.on((e) => {
  if (e.key !== key) return;
  log.info(`native probe removed: ${frames - deathFrame} frames after died`);
  if (phase === 5) { phase = 6; log.info("native probe PASS: engine removed defeated actor"); }
});
spawned.on((e) => { if (phase >= 4) log.info(`native probe appeared ${e.file} ${e.type}`); });
update.on(() => {
  if (state().mode !== "play") return;
  frames++;
  if (phase === 0 && frames >= 120) {
    const me = player.state();
    if (!me || me.life <= 0) return;
    phase = 1;
    log.info(`native probe map ${state().map}`);
    void spawn({ type: "Enemy_Tektite_Red", position: {
      x: me.position.x + 4, y: me.position.y + 1, z: me.position.z + 4,
    } }).then((made) => { key = made; phase = made ? 2 : -1; log.info(`native probe spawned ${made}`); });
  }
  const target = key ? list({ key })[0] : null;
  const source = list({ type: "Player", limit: 1 })[0];
  if (phase === 2 && target && source && target.life !== null && target.life > 1) {
    before = target.life;
    if (target.actor.damage(1, source.actor)) { phase = 3; log.info(`native probe submitted nonlethal, life ${before}`); }
  } else if (phase === 3 && target && target.life !== null && target.life < before) {
    log.info(`native probe nonlethal life ${target.life}, expected ${before - 1}`);
    if (source && target.actor.damage(65535, source.actor)) { phase = 4; log.info("native probe submitted lethal"); }
  }
});
