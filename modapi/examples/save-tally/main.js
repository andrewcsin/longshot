// Save Tally: remembers, for each save, the frame of play at which each of a few goals was first done, and, across
// every save on this PC, how many times each goal has been first done. It shows the three storage scopes, each a
// Store (the same functions):
//
//   save     "firstDone": { goal: frame } for this playthrough. It goes with the save slot: committed when the game
//            saves, and back to the last save when the game loads it again (`save.loaded` says so).
//   global   "times": { goal: count }, for all play on this PC. It does not go back with a reload, so a goal done,
//            reloaded away and done again counts twice: what "times first done" means.
//   profile  "announce": false to keep the log quiet, for the mod list it was set in.
//
// And a migration: version 0.1.0 of this mod kept a list of names under "done" (data version 1); 0.2.0 keeps the
// frames (data version 2). A save from 0.1.0 is moved to the new shape when 0.2.0 first sees it: when the mod starts
// with a slot loaded, and each time `save.loaded` fires. Plain JavaScript.

import { flags, update } from "longshot/game";
import { global, profile, save } from "longshot/storage";
import log from "longshot/log";

// Made-up names, as in flag-tracker: a real mod takes them from Longshot's flag name list (spec 9.2).
const GOALS = ["example.first-goal", "example.second-goal", "example.third-goal"];
const DATA_VERSION = 2;

/** The save's data in this version's shape: data version 2. */
function migrateSave() {
  const from = save.dataVersion();
  if (from === DATA_VERSION)
    return;
  if (from === 1) {
    // 0.1.0 knew which goals were done, not when: they keep frame 0
    const done = /** @type {string[] | null} */ (save.get("done")) ?? [];
    save.set("firstDone", Object.fromEntries(done.map((name) => [name, 0])));
    save.remove("done");
  }
  save.setDataVersion(DATA_VERSION);
}

migrateSave();              // (a slot may be loaded already when the mod starts)
save.loaded.on(migrateSave); // (fires before that frame's update, so update sees the new shape)

update.on((e) => {
  const firstDone = /** @type {Record<string, number> | null} */ (save.get("firstDone")) ?? {};
  let changed = false;
  for (const name of GOALS) {
    if (name in firstDone || !flags.has(name) || flags.get(name) === 0)
      continue;
    firstDone[name] = e.frame;
    changed = true;
    const times = /** @type {Record<string, number> | null} */ (global.get("times")) ?? {};
    times[name] = (times[name] ?? 0) + 1;
    global.set("times", times);
    if (profile.get("announce") !== false)
      log.info(`save-tally: ${name} done at frame ${e.frame} (first done ${times[name]} time(s) on this PC)`);
  }
  if (changed)
    save.set("firstDone", firstDone);
});
