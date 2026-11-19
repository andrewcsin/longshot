// Heart Log: writes Link's hearts to the log whenever they change. The smallest useful script mod, and the example
// docs/modding/scripting.md walks through. Plain JavaScript: no build step.

const { log, game, player } = longshot;

log.info(`heart-log on API ${longshot.apiVersion}, Longshot ${game.version().longshot}`);

/** @type {number | null} */
let last = null;

// `update` fires once per game frame, where the game's state is read consistently.
game.on("update", () => {
  const p = player.state();
  if (!p.present) {        // the title screen, loading
    last = null;
    return;
  }
  if (p.life !== last) {
    log.info(`hearts: ${p.life / 4} / ${p.maxLife / 4}`);   // life is in quarter hearts
    last = p.life;
  }
});
