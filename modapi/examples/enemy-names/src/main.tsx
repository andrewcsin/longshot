// Enemy Names: each enemy's name over its head in the world, with its health, for the enemies within 25 m of Link.
// Built on <World>, longshot/ui's labels over the world: a World follows an actor itself, every frame, with no script
// running, so this mod only says which enemies have a label. TSX, compiled by the game as it loads it.

import type { ActorInfo, QuarterHearts } from "longshot";
import { list } from "longshot/actors";
import game from "longshot/game";
import log from "longshot/log";
import player from "longshot/player";
import { Column, Progress, Text, World, mount } from "longshot/ui";
import type { Mounted } from "longshot/ui";

const ENEMY = /^Enemy_/;   // (the game names its enemies' actors Enemy_<name>)
const RANGE = 25;          // metres from Link
const MOST = 32;           // labels at once (a mod may have 64 World roots)
const HEAD = { x: 0, y: 1.5, z: 0 };   // (over an enemy's feet, where its position is)

// A few names read better spelt otherwise than the type's parts; every other type is cut into its words
const NICER: { readonly [part: string]: string } = { ReDead: "ReDead", BigOcto: "Big Octo" };

/** "Enemy_Peahat_Larva" -> "Peahat Larva", "Enemy_DekuBaba" -> "Deku Baba" */
function nameOf(type: string): string {
  const bare = type.replace(ENEMY, "");
  if (Object.hasOwn(NICER, bare))
    return NICER[bare];
  return bare.split("_").filter((part) => part !== "")
    .map((part) => Object.hasOwn(NICER, part) ? NICER[part]
      : part.replace(/([a-z])([A-Z0-9])/g, "$1 $2").replace(/([A-Z]+)([A-Z][a-z])/g, "$1 $2").replace(/([0-9])([A-Za-z])/g, "$1 $2"))
    .join(" ");
}

/** The live enemies within RANGE of Link, nearest first (at most MOST): this frame's snapshots. The host chooses them
    (type, distance, order, count) before any object is made, so the hundreds of other actors in a map cost nothing;
    and whether Link was there to measure from (for the line once a second) */
function nearby() {
  const position = player.state()?.position;
  if (!position)
    return { near: [], link: false };
  const near = list({ typePrefix: "Enemy_", near: { position, within: RANGE }, nearest: true, limit: MOST })
    .filter((a) => a.life === null || a.life > 0);
  return { near, link: true };
}

function Label({ enemy }: { enemy: ActorInfo }) {
  const life = enemy.life !== null && enemy.maxLife
    ? <Progress value={enemy.life} max={enemy.maxLife} width={120} color={enemy.life * 4 <= enemy.maxLife ? "danger" : "accent"} />
    : null;
  return (
    // (occlude "depth": drawn in the scene, so a tree or a pillar in front of the enemy cuts its label at the edge, and a
    // label over an enemy behind a low wall shows above the wall)
    <World at={enemy.actor} offset={HEAD} maxDistance={40} fade={8} occlude="depth">
      <Column gap={4} align="center">
        <Text size="small" weight="bold" outline>{nameOf(enemy.type)}</Text>
        {life}
      </Column>
    </World>
  );
}

// key -> { handle, life, maxLife }: one World root each, mounted when the enemy comes near and unmounted when it goes.
// Each frame costs one list() of at most MOST; a root is sent again only when its enemy's health changes (its place is the host's)
const shown = new Map<string, { handle: Mounted; life: QuarterHearts | null; maxLife: QuarterHearts | null }>();

// What the mod sees, in the log once a second while it runs: the enemies listed, those near Link, the labels mounted (the
// host's "mods: world:" line says which of those are drawn, and why the others are not). log.info, so it shows outside dev
// mode too
const SAY_EVERY = 1;   // seconds
let since = SAY_EVERY;

game.update.on((f) => {
  const { near: now, link } = nearby();
  const keep = new Set(now.map((a) => a.key));
  for (const [key, label] of shown)
    if (!keep.has(key)) {
      label.handle.unmount();
      shown.delete(key);
    }
  for (const a of now) {
    const was = shown.get(a.key);
    if (!was)
      shown.set(a.key, { handle: mount(<Label enemy={a} />), life: a.life, maxLife: a.maxLife });
    else if (was.life !== a.life || was.maxLife !== a.maxLife) {
      was.handle.update(<Label enemy={a} />);
      was.life = a.life, was.maxLife = a.maxLife;
    }
  }
  since += f && f.dt > 0 ? f.dt : 0;
  if (since >= SAY_EVERY) {
    since = 0;
    const listed = list({ typePrefix: "Enemy_" }).length;   // (every enemy the list has: once a second, not a frame)
    log.info(`enemies: listed ${listed}, near ${now.length}, labels ${shown.size}${link ? "" : " (no position for Link)"}`);
  }
});
