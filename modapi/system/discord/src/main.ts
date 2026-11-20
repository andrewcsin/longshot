// The Discord status: Longshot's built-in mod that says what the player is doing in their Discord status ("Playing
// Longshot", the time played, and under it the place Link is and his age over his hearts; the version on the title).
// A system mod (docs/modding/system-mods.md#the-discord-status): it chooses the words, from longshot/game and
// longshot/player, with the player's own templates of longshot_options.ini (status.ts); the host owns the connection to
// Discord and its rate (host/discord_rpc.c), through longshot/presence, which only Longshot's own mods may hold.
//
// It costs nothing while Discord is not running: the game starts it only once a Discord client answers on this PC, with
// Gameplay > Discord status on, and stops it when either goes. While it runs it looks every 2 s and at each map loaded,
// and hands the host an activity only when it changed (the host sends a change within 15 s, at most once in 15 s).
import { version } from "longshot";
import type { Age } from "longshot";
import game from "longshot/game";
import player from "longshot/player";
import presence from "longshot/presence";
import { every } from "longshot/time";
import { activity, IN_MAP_MS } from "./status.js";

/** What player.state() last said of Link, null each when not known */
interface Stats {
  readonly life: number | null;
  readonly maxLife: number | null;
  readonly rupees: number | null;
  readonly skulltulas: number | null;
  readonly heartPieces: number | null;
}

const LOOK_EVERY = 2;   // seconds between looks, as the engine's own status looked

let clock = 0;                      // ms since the mod started, as its looks count them
// the map Link was last in (it stays through the title, as the game's own name of it does), and his age there
let map: string | null = null;
let age: Age | null = null;
// when player.state() last had Link (the pause menu, a cutscene and a load keep him out a while)
let seenAt: number | null = null;
let stats: Stats = { life: null, maxLife: null, rupees: null, skulltulas: null, heartPieces: null };
let shown = "";                     // the activity last handed over, as JSON

function look(): void {
  const s = game.state();
  if (s.map) map = s.map, age = s.age;
  const p = player.state();
  if (p) {
    seenAt = clock;
    stats = { life: p.life, maxLife: p.maxLife, rupees: p.rupees, skulltulas: p.skulltulas, heartPieces: p.heartPieces };
  }
  const inMap = map !== null && seenAt !== null && clock - seenAt < IN_MAP_MS;
  const a = activity({ map, inMap, age, ...stats, version: version.longshot, options: presence.options() });
  const json = JSON.stringify(a);
  if (json !== shown) {
    shown = json;
    presence.set(a);
  }
}

look();
every(LOOK_EVERY, () => {
  clock += LOOK_EVERY * 1000;
  look();
});
game.mapLoaded.on(() => look());
