// Flag Tracker: follows a list of the game's flags and logs the progress, "done of total", each time one of them
// changes. A flag counts as done when it reads anything but 0 (a switch reads 0 or 1, a counter more).
//
// On a game build that cannot read flags, it says so once and does nothing more, rather than keeping itself off
// (which "requires": ["game.flags"] in mod.json would do).

const { log, game } = longshot;
const { flags } = game;

// The flags to follow. These names are made up for the example: a real tracker takes its names from Longshot's
// flag name list (spec 9.2), and this one only shows how.
const GOALS: readonly string[] = ["example.first-goal", "example.second-goal", "example.third-goal"];

if (!longshot.has("game.flags.exists") || !longshot.has("game.flags.get") || !longshot.has("game.update")) {
  log.warn("flag-tracker: this game build cannot read flags; tracking is off");
} else {
  /** The goals done at the last check; null before the first. */
  let done: Set<string> | null = null;

  game.on("update", () => {
    // `get` throws UnknownName for a name the build's list lacks: ask `exists` first.
    const now = new Set(GOALS.filter((name) => flags.exists(name) && flags.get(name) !== 0));
    if (done === null) {
      const missing = GOALS.filter((name) => !flags.exists(name));
      if (missing.length)
        log.warn(`flag-tracker: not in this build's flag list: ${missing.join(", ")}`);
      log.info(`flags: ${now.size} / ${GOALS.length}${now.size === GOALS.length ? ", all done" : ""}`);
      done = now;
      return;
    }
    const changes: string[] = [];
    for (const name of GOALS) {
      if (now.has(name) && !done.has(name))
        changes.push(`+${name}`);
      else if (!now.has(name) && done.has(name))
        changes.push(`-${name}`);
    }
    if (changes.length)
      log.info(`flags: ${now.size} / ${GOALS.length} (${changes.join(" ")})${now.size === GOALS.length ? ", all done" : ""}`);
    done = now;
  });
}
