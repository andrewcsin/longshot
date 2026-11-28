// Skip title screen, a system mod: a launch goes straight from the start into the newest save, with no title screen,
// file list or check and no presses; and Skip opening skips the new-game opening.
//
// - Skip title screen: storage.saves.skipTitle(), asked as the mod starts. The game's title graph is served changed so
//   that it goes from the title's setup straight to the saved-game load, and the save is picked as the file list's
//   card picks it (game/crates/api/src/title_skip.rs). The launcher's slot (HOS_START_SLOT) is followed with the row
//   off too. With no save the list can load, the row turns itself off and the title shows.
// - Skip opening: two rules.skips of the opening's events, Opening_Introduction and Opening_LoadingKokiriForest.
//
// Its settings keep the Insert menu's keys, skip_title_screen and skip_opening ("store": "options"), and their rows'
// places. The title row applies after a restart. Turning the mod off takes its skips away.

import { frame } from "longshot/game";
import log from "longshot/log";
import { skips } from "longshot/rules";
import settings, { changed } from "longshot/settings";
import { saves } from "longshot/storage";
import { KEY, OPENING_EVENTS, OPENING_KEY } from "./skip.ts";

// ---- Skip opening ----

let opening: { remove(): boolean }[] = [];

function updateOpening() {
  const on = settings.get(OPENING_KEY) === true;
  if (on === (opening.length > 0))
    return;
  for (const r of opening)
    r.remove();
  opening = on ? OPENING_EVENTS.map((event) => skips.add({ event })) : [];
}

updateOpening();
changed.on(OPENING_KEY, updateOpening);

// ---- Skip title screen ----

const slotChosen = saves.start().kind !== "newest";
if (settings.get(KEY) === true || slotChosen) {
  const skip = saves.skipTitle();
  if (skip.state === "refused" && !slotChosen) {
    // (no save the list can load, or the title could not be changed: the row goes off, so the next start is the
    // title as always and says nothing again)
    log.warn(`skip title: ${skip.why}: Skip title screen is turned off`);
    settings.set(KEY, false);
  }
  // (the end of the skip, said once: the game picked the save, or could not)
  const told = frame.on(() => {
    const now = saves.titleSkip();
    if (now.state === "picked" || now.state === "refused" || now.state === "failed") {
      if (now.state === "failed" && !slotChosen)
        settings.set(KEY, false);
      log.info(`skip title: ${now.state}${now.why ? `: ${now.why}` : ""}`);
      told.off();
    }
  });
}
