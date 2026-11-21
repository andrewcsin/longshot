// Pot Hat: a few seconds after Link enters a map, the nearest pot (of the file Obj_Pot_A_01) within 5 m of him goes on
// his head, as the game holds what he carries (actors.attach: the game's own model bind, to a bone of his model); the
// first time he is hurt, it falls off (detach). docs/modding/actors.md#attaching. TypeScript: the game compiles src/ as it loads it.

import type { Actor } from "longshot";
import { attach, attached, detach, list } from "longshot/actors";
import { after, mapLoaded, update } from "longshot/game";
import log from "longshot/log";
import { state } from "longshot/player";

/** Link's head bone, by its name in his model ("Head" is one of his child model's bones; that the bind follows it is
 *  what a game run confirms: tests/game-features/attach tries it and others). */
const BONE = "Head";
/** The pot, by its actor file: every pot's type is "Pot", whatever its file, so the file names the one kind. */
const POT = "Obj_Pot_A_01";
/** Seconds of play after the map is entered. */
const DELAY = 2;

let hat: Actor | null = null;
let life: number | null = null;

mapLoaded.on(() => {
  hat = null;   // (the game took the last one with its map)
  after(DELAY, () => {
    const me = state();
    const at = me?.position ?? null;
    const [link] = list({ type: "Player", limit: 1 });
    const [pot] = at ? list({ file: POT, near: { position: at, within: 5 }, nearest: true, limit: 1 }) : [];
    if (!link || !pot)
      return;
    // (a little above the bone, turned to face where he faces; "trans" would keep the pot's own turn)
    if (attach(pot.actor, link.actor, { bone: BONE, offset: { x: 0, y: 0.15, z: 0 }, mode: "rotTrans" })) {
      hat = pot.actor;
      life = me?.life ?? null;
      log.info("a pot hat");
    }
  });
});

update.on(() => {
  const me = state();
  if (hat === null || !me)
    return;
  if (!attached(hat)) {   // (the game took it: Link lifted it, or it broke)
    hat = null;
    return;
  }
  if (life !== null && me.life !== null && me.life < life && detach(hat)) {
    log.info("the hat falls off");
    hat = null;
  }
  life = me.life;
});
