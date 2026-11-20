// Enemy Names: each enemy's name over its head in the world, with its health, for the enemies within 25 m of Link.
// Built on <World>, longshot/ui's labels over the world: a World follows an actor itself, every frame, with no script
// running, so this mod only says which enemies have a label. Plain JavaScript with h(): no build step.

import { list } from "longshot/actors";
import game from "longshot/game";
import player from "longshot/player";
import { Column, Progress, Text, World, h, mount } from "longshot/ui";

const ENEMY = /^Enemy_/;   // (the game names its enemies' actors Enemy_<name>)
const RANGE = 25;          // metres from Link
const MOST = 64;           // World roots a mod may have
const HEAD = { x: 0, y: 1.5, z: 0 };   // (over an enemy's feet, where its position is)

// A few names read better spelt otherwise than the type's parts; every other type is cut into its words
const NICER = { ReDead: "ReDead", BigOcto: "Big Octo" };

/** "Enemy_Peahat_Larva" -> "Peahat Larva", "Enemy_DekuBaba" -> "Deku Baba" */
function nameOf(type) {
  const bare = type.replace(ENEMY, "");
  if (Object.hasOwn(NICER, bare))
    return NICER[bare];
  return bare.split("_").filter((part) => part !== "")
    .map((part) => Object.hasOwn(NICER, part) ? NICER[part]
      : part.replace(/([a-z])([A-Z0-9])/g, "$1 $2").replace(/([A-Z]+)([A-Z][a-z])/g, "$1 $2").replace(/([0-9])([A-Za-z])/g, "$1 $2"))
    .join(" ");
}

const far = (a, b) => (a.x - b.x) ** 2 + (a.y - b.y) ** 2 + (a.z - b.z) ** 2 > RANGE * RANGE;

/** The live enemies within RANGE of Link, nearest first (at most MOST): this frame's snapshots */
function nearby() {
  const me = player.state()?.position;
  if (!me)
    return [];
  const d = (a) => (a.position.x - me.x) ** 2 + (a.position.y - me.y) ** 2 + (a.position.z - me.z) ** 2;
  return list().filter((a) => ENEMY.test(a.type) && a.position && (a.life === null || a.life > 0) && !far(a.position, me))
    .sort((a, b) => d(a) - d(b)).slice(0, MOST);
}

function Label({ enemy }) {
  const life = enemy.life !== null && enemy.maxLife ? h(Progress, { value: enemy.life, max: enemy.maxLife, width: 120,
    color: enemy.life * 4 <= enemy.maxLife ? "danger" : "accent" }) : null;
  return h(World, { at: enemy.actor, offset: HEAD, maxDistance: 40, fade: 8 },
    h(Column, { gap: 4, align: "center" },
      h(Text, { size: "small", weight: "bold", outline: true }, nameOf(enemy.type)),
      life));
}

// key -> { handle, life, maxLife }: one World root each, mounted when the enemy comes near and unmounted when it goes.
// Each frame costs one list(); a root is sent again only when its enemy's health changes (its place is the host's)
const shown = new Map();

game.update.on(() => {
  const now = nearby();
  const keep = new Set(now.map((a) => a.key));
  for (const [key, label] of shown)
    if (!keep.has(key)) {
      label.handle.unmount();
      shown.delete(key);
    }
  for (const a of now) {
    const was = shown.get(a.key);
    if (!was)
      shown.set(a.key, { handle: mount(h(Label, { enemy: a })), life: a.life, maxLife: a.maxLife });
    else if (was.life !== a.life || was.maxLife !== a.maxLife) {
      was.handle.update(h(Label, { enemy: a }));
      was.life = a.life, was.maxLife = a.maxLife;
    }
  }
});
