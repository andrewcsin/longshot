// Example Dependent: logs the rupees Link gains and spends. It depends on local/example-lib (>= 1.1.0, in mod.json),
// so the resolver loads the library first and keeps this mod off without it.
//
// It would take the library's helper with `import { count } from "mod:local/example-lib"` once mods can call each
// other (the spec's `mods` namespace, M7). API 0.1 has no such calls and the fake game refuses "mod:" imports, so it
// keeps its own copy for now.

const { log, game, player } = longshot;

const count = (n, one, many) => `${n} ${Math.abs(n) === 1 ? one : many}`;

/** @type {number | null} the rupees at the last update, while Link is present */
let last = null;

game.on("update", () => {
  const p = player.state();
  if (!p.present) {
    last = null;
    return;
  }
  if (last !== null && p.rupees !== last) {
    const change = p.rupees - last;
    log.info(`${change > 0 ? "+" : ""}${count(change, "rupee", "rupees")} (${p.rupees} / ${p.wallet})`);
  }
  last = p.rupees;
});
