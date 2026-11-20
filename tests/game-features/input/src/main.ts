// Feature tests: longshot/input. An action from a keybind setting (jump: J), the controller as the player holds it
// (pad.state: A's changes logged), a filter (pad.intercept: L and R together reach the game as ZL), the mod's own
// presses (press: B tapped when the action is pressed) and rumble.

import { action, pad, press, rumble } from "longshot/input";
import { update } from "longshot/game";
import log from "longshot/log";

pad.intercept((draft) => {
  if (draft.buttons.l && draft.buttons.r) {
    draft.buttons.l = draft.buttons.r = false;
    draft.buttons.zl = true;
  }
});

const jump = action("jump");
jump.pressed.on(() => {
  log.info("jump: pressed");
  press("b", { seconds: 0.1 });
  rumble({ strength: 0.5, seconds: 0.1 });
});
jump.released.on(() => log.info("jump: released"));

let a = false, connected: boolean | null = null;
update.on(() => {
  const s = pad.state();
  if (s.connected !== connected) {
    connected = s.connected;
    log.info(`pad: connected ${s.connected}`);
  }
  if (s.buttons.a !== a) {
    a = s.buttons.a;
    log.info(`pad: a ${a ? "down" : "up"}`);
  }
});
