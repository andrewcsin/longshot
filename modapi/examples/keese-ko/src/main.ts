// Keese KO: a Keese that comes within 2 m of Link is told by its own behaviour that it is dead, and its tree does what
// it does with that (its death). actors.answer: the mod answers the game's query QueryDeathIsDead for the Keese only,
// once a frame, synchronously; null leaves the game's own answer. docs/modding/actors.md#answers. TypeScript: the game
// compiles src/ as it loads it.

import { answer, removed } from "longshot/actors";
import log from "longshot/log";
import { state } from "longshot/player";

/** Metres from Link. */
const REACH = 2;

// (called once a frame for each listed Keese, with its snapshot: true, or null for the game's own answer; it must return
// at once: it has 1 ms)
answer("isDead", { type: "Enemy_Keese" }, (keese) => {
  const me = state()?.position, at = keese.position;
  if (!me || !at)
    return null;
  return Math.hypot(at.x - me.x, at.y - me.y, at.z - me.z) <= REACH ? true : null;
});

removed.on((e) => log.info(`${e.type} gone`), { type: "Enemy_Keese" });
