// Area names, a system mod: a banner at the top of the screen with the name of the place, for a few seconds as Link
// enters a new area (the names: places.ts, ported from host/oot_area_names.c). TypeScript, through the public API
// alone: the game's state (state.read), a HUD root (ui.hud) holding a Canvas, and one setting.
//
// While its setting (area_name_banner, the Gameplay tab, off by default: "store": "options" keeps it in
// longshot_options.ini, its "place" puts its row where it was) is on, the mod reads the game's state each frame and,
// when play begins on a map other than the last one it saw, shows the map's name at the top centre, whole for 3 seconds
// and then faded out over 1 (banner.ts). A load screen, a movie and the pause screen never show one; the title screen
// forgets the last map, so a save loaded shows its place. Turning the mod off takes the banner down with everything else
// it made.
//
// The Discord status's {location} names the place as the player's own game does (content.read.mapName, the discord
// system mod), so the English names here are the banner's.

import game, { frame, update } from "longshot/game";
import settings, { changed } from "longshot/settings";
import { Canvas, Hud, mount } from "longshot/ui";
import type { Mounted } from "longshot/ui";
import { Banner, HEIGHT, TEXT_SIZE, colours, seenOf, widthOf } from "./banner.js";
import type { Step } from "./banner.js";
import { areaName } from "./places.js";

function View({ name, alpha }: { name: string; alpha: number }) {
  const w = widthOf(name);
  const { back, ink } = colours(alpha);
  return (
    <Hud id="banner" title="Area name" region="top" anchor="center" margin={40}>
      <Canvas width={w} height={HEIGHT} onDraw={(d) => {
        d.rect({ x: 0, y: 0, w, h: HEIGHT, radius: 14, fill: back });
        d.text(name, { x: w / 2, y: (HEIGHT - TEXT_SIZE) / 2, color: ink, size: TEXT_SIZE, weight: "bold",
          align: "center" });
      }} />
    </Hud>
  );
}

const banner = new Banner(areaName);
let shown: Mounted | null = null;
let name = "";

function apply(step: Step) {
  switch (step.kind) {
    case "show":
      name = step.name;
      shown?.unmount();
      shown = mount(<View name={name} alpha={255} />);
      break;
    case "alpha":
      shown?.update(<View name={name} alpha={step.alpha} />);
      break;
    case "hide":
      shown?.unmount();
      shown = null;
      break;
  }
}

let now = 0;   // (seconds of real time since the mod started)
frame.on((f) => {
  now += f.dt;
});
update.on(() => {
  const s = game.state();
  apply(banner.step(seenOf(s.mode), s.map, now, settings.get("area_name_banner")));
});
changed.on(({ id }) => {
  if (id === "area_name_banner" && !settings.get("area_name_banner"))
    apply(banner.hide());
});
