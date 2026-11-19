// Built from src/main.ts by longshot-mod build (typescript 6.0.3). Do not edit: change the source and build again.
// Heart Log: writes Link's hearts to the log whenever they change. The smallest useful script mod, and the example
// docs/modding/scripting.md walks through. TypeScript, built to dist/main.js by `longshot-mod build`.
const { log, game, player } = longshot;
log.info(`heart-log on API ${longshot.apiVersion}, Longshot ${game.version().longshot}`);
let last = null;
// `update` fires once per game frame, where the game's state is read consistently.
game.on("update", () => {
    const p = player.state();
    if (!p.present) { // the title screen, loading
        last = null;
        return;
    }
    if (p.life !== last) {
        log.info(`hearts: ${p.life / 4} / ${p.maxLife / 4}`); // life is in quarter hearts
        last = p.life;
    }
});
export {};
