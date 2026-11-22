// Feature tests: longshot/camera. The camera's state read once in play; then the camera taken (override, the claim
// "camera") for a second, moved and turned, and given back.

import camera from "longshot/camera";
import { update } from "longshot/game";
import type { CameraOverride } from "longshot";
import log from "longshot/log";

let seen = false, view: CameraOverride | null = null, frames = 0, done = false;
update.on(() => {
  const s = camera.state();
  if (!s)
    return;
  if (!seen) {
    seen = true;
    log.info(`camera: ${s.overridden ? "overridden" : "the game's"}, fov ${s.fov === null ? "unread" : "read"}`);
  }
  if (done)
    return;
  if (!view) {
    view = camera.override();
    view.setPosition({ x: s.position.x, y: s.position.y + 3, z: s.position.z });
    view.setTarget(s.target);
    log.info("override: on");
    return;
  }
  frames++;
  if (frames === 10) {
    view.setPosition({ x: s.target.x + 4, y: s.target.y + 2, z: s.target.z });
    view.setFov(60);
  }
  if (frames === 20)
    log.info(`override: state overridden ${s.overridden}`);
  if (frames === 60) {
    view.release();
    view = null;
    done = true;
    log.info("override: off");
  }
});
