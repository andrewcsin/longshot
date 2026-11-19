// Built from src/main.ts by longshot-mod build (typescript 6.0.3). Do not edit: change the source and build again.
// Example Dependent: logs the rupees Link gains and spends. It depends on local/example-lib (>= 1.1.0, in mod.json),
// so the resolver loads the library first and keeps this mod off without it.
//
// It would take the library's helper with `import { count } from "mod:local/example-lib"` once mods can call each
// other (the spec's `mods` namespace, M7). API 0.1 has no such calls and the fake game refuses "mod:" imports, so it
// keeps its own copy for now.
const { log, game, player } = longshot;
const count = (n, one, many) => `${n} ${Math.abs(n) === 1 ? one : many}`;
// The wallet's size is a feature of its own (player.wallet), which a build can lack while it has the rupees: shown when
// this build has it, never as a 0 that reads like an empty wallet.
const wallet = (p) => (longshot.has("player.wallet") ? ` / ${p.wallet}` : "");
/** The rupees at the last update, while Link is present. */
let last = null;
game.on("update", () => {
    const p = player.state();
    if (!p.present) {
        last = null;
        return;
    }
    if (last !== null && p.rupees !== last) {
        const change = p.rupees - last;
        log.info(`${change > 0 ? "+" : ""}${count(change, "rupee", "rupees")} (${p.rupees}${wallet(p)})`);
    }
    last = p.rupees;
});
export {};
