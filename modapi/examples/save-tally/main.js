// Save Tally: remembers, for each save, the frame of play at which each of a few goals was first done, and, across
// every save on this PC, how many times each goal has been first done. It shows the three storage scopes:
//
//   storage.save     "firstDone": { goal: frame } for this playthrough. It goes with the save slot: committed when the
//                    game saves, and back to the last save when the game loads it again.
//   storage.global   "times": { goal: count }, for all play on this PC. It does not go back with a reload, so a goal
//                    done, reloaded away and done again counts twice: what "times first done" means.
//   storage.profile  "announce": false to keep the log quiet, for the mod list it was set in.
//
// And a migration: version 0.1.0 of this mod kept a list of names under "done" (schema 1); 0.2.0 keeps the frames
// (schema 2). A save from 0.1.0 is moved to the new shape the first time 0.2.0 sees it. Plain JavaScript.

const { log, game, storage } = longshot;
const { flags } = game;

// Made-up names, as in flag-tracker: a real mod takes them from Longshot's flag name list (spec 9.2).
const GOALS = ["example.first-goal", "example.second-goal", "example.third-goal"];
const SCHEMA = 2;

/** storage.save in this version's shape: schema 2. Asked every update: a slot can be loaded at any frame. */
function migrateSave() {
  const from = storage.save.schema();
  if (from === SCHEMA)
    return;
  if (from === 1) {
    // 0.1.0 knew which goals were done, not when: they keep frame 0
    const done = storage.save.get("done") ?? [];
    storage.save.set("firstDone", Object.fromEntries(done.map((name) => [name, 0])));
    storage.save.remove("done");
  }
  storage.save.setSchema(SCHEMA);
}

game.on("update", (e) => {
  migrateSave();
  const firstDone = storage.save.get("firstDone") ?? {};
  let changed = false;
  for (const name of GOALS) {
    if (name in firstDone || !flags.exists(name) || flags.get(name) === 0)
      continue;
    firstDone[name] = e.frame;
    changed = true;
    const times = storage.global.get("times") ?? {};
    times[name] = (times[name] ?? 0) + 1;
    storage.global.set("times", times);
    if (storage.profile.get("announce") !== false)
      log.info(`save-tally: ${name} done at frame ${e.frame} (first done ${times[name]} time(s) on this PC)`);
  }
  if (changed)
    storage.save.set("firstDone", firstDone);
});
