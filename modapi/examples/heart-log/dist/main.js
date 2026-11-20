// Built from src/main.ts by longshot-mod build (typescript 7.0.2). Do not edit: change the source and build again.
// Heart Log: writes Link's hearts to the log whenever they change. The smallest useful script mod, and the example
// docs/modding/scripting.md walks through. TypeScript, built to dist/main.js by `longshot-mod build`.
import { update } from "longshot/game";
import player from "longshot/player";
import log from "longshot/log";
let last = null;
// `update` fires once per game frame, where the game's state is read consistently.
update.on(() => {
    const p = player.state();
    if (!p) { // no Link: the title screen, loading
        last = null;
        return;
    }
    // (never null here: mod.json requires player.state.life and player.state.maxLife, and longshot-env.d.ts, which
    //  longshot-mod build writes from "requires", tells TypeScript so)
    if (p.life !== last) {
        log.info(`hearts: ${p.life / 4} / ${p.maxLife / 4}`); // life is in quarter hearts
        last = p.life;
    }
});
