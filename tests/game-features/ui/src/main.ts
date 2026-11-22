// Feature tests: longshot/ui. A HUD of Link's hearts (useGame), a window opened when the test's flag
// "features.ui.window" is 1, closed at 0 (fake game), and the mount's state logged.

import { Button, Column, Hud, Text, Window, h, mount, useGame } from "longshot/ui";
import { flags, update } from "longshot/game";
import player from "longshot/player";
import log from "longshot/log";

function Hearts() {
  const life = useGame(() => player.state()?.life ?? null);
  return h(Hud, { region: "top-left", margin: 16 }, life === null ? h(Text, null, "no Link") : h(Text, null, `${life / 4} hearts`));
}

const hud = mount(h(Hearts, null));
log.info(`hud mounted: ${hud.isMounted}`);

let clicks = 0;
const panel = () => h(Window, { id: "features", title: "Features" },
  h(Column, { gap: 8 }, h(Text, null, `clicks: ${clicks}`), h(Button, { onPress: () => { clicks++; win.update(panel()); log.info(`clicked ${clicks}`); } }, "Click")));
const win = mount(panel());   // (a window starts closed)

let open = 0;
update.on(() => {
  const want = flags.has("features.ui.window") ? flags.get("features.ui.window") : 0;
  if (want !== open) {
    open = want;
    if (want) win.open();
    else win.close();
    log.info(`window open: ${win.isOpen}`);
  }
});
