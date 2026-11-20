// Feature tests: longshot/audio. A sound of the mod's own folder loaded, and once in play played three ways: plainly,
// at a point near Link (playAt), and changed while it plays (volume, pan, pitch).

import audio from "longshot/audio";
import { update } from "longshot/game";
import player from "longshot/player";
import log from "longshot/log";

const chime = audio.load("sounds/chime.ogg");
let told = "", played = false;
update.on(() => {
  const s = chime.state();
  if (s !== told) {
    told = s;
    log.info(`sound: ${s}${s === "ready" ? ` ${chime.duration()?.toFixed(2)} s` : s === "failed" ? ` ${chime.failure()}` : ""}`);
  }
  const p = player.state();
  if (played || s !== "ready" || !p)
    return;
  played = true;
  const v = chime.play({ volume: 0.5 });
  const at = chime.playAt({ x: p.position.x + 2, y: p.position.y, z: p.position.z }, { near: 2, far: 30 });
  log.info(`voices: ${v.playing()} ${at.playing()}`);
  log.info(`changed: ${v.setVolume(0.25)} ${v.setPan(-0.5)} ${v.setPitch(1.2)}`);
});
