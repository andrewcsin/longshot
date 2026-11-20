// Enemy HUD: the enemies around Link with their health, on the HUD, and a count of those defeated. Built on longshot/actors:
// a frozen list of the live actors each frame, filtered events, and handles. (Labels over each enemy in the world are
// modapi/examples/enemy-names: this is the HUD's version.) Plain JavaScript with h(): no build step.

import { died, list, spawned } from "longshot/actors";
import { Badge, Column, Hud, Row, Text, h, mount, useGame } from "longshot/ui";
import log from "longshot/log";

const ENEMY = /^Enemy_/;   // (the game names its enemies' actors Enemy_<name>)
const SHOWN = 8;

let defeated = 0;
died.on((e) => {
  if (!ENEMY.test(e.type))
    return;
  defeated++;
  log.info(`defeated ${e.type} (${defeated} so far)`);
});

// one event with a filter: the game tells the mod only of this type
spawned.on((e) => log.info(`a Big Octo appeared (${e.key})`), { type: "Enemy_BigOcto" });

/** The enemies with health, as this frame's snapshots: what the HUD shows, compared by value between frames. */
function enemies() {
  // (the host keeps the enemies only, before any object is made; health is the script's to look at)
  return list({ typePrefix: "Enemy_" }).filter((a) => a.life !== null && a.life > 0)
    .slice(0, SHOWN)
    .map((a) => ({ key: a.key, type: a.type.slice(6), life: a.life, maxLife: a.maxLife }));
}
const sameList = (a, b) => a.length === b.length && a.every((x, i) => x.key === b[i].key && x.life === b[i].life);

function EnemyRow({ enemy }) {
  const low = enemy.maxLife && enemy.life * 4 <= enemy.maxLife;
  return h(Row, { gap: 8 },
    h(Text, { grow: true }, enemy.type),
    h(Badge, { color: low ? "danger" : "accent" }, enemy.maxLife ? `${enemy.life} / ${enemy.maxLife}` : `${enemy.life}`));
}

function EnemyHud() {
  const shown = useGame(enemies, sameList);
  const count = useGame(() => defeated);
  return h(Hud, { region: "top-right", margin: 24 },
    h(Column, { gap: 4 },
      shown.map((enemy) => h(EnemyRow, { key: enemy.key, enemy })),
      h(Text, { color: "muted" }, `${count} defeated`)));
}

mount(h(EnemyHud, null));
