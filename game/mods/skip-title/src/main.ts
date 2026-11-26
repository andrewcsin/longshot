// Skip title screen, a system mod: a launch starts with the most recent saved game instead of the title screen, and
// Skip opening skips the new-game opening. TypeScript over the public API (the native mod it replaced was
// game/mods/skip-title/src, Rust; its machine is machine.ts, its tests test/machine.test.ts one for one):
//
// - the game's button waits: a capture rule (RULES) at the mod's own sites menu.buttonWait and
//   menu.buttonWaitNoDecideAnim (sites.toml) takes each wait's screen name as it begins, natively; the script reads
//   them at its next frame (hooks.captures);
// - the presses: input.press, A held 200 ms (or a move down or up the file list); with a slot chosen, the title's A
//   a one-frame tap through input.pad.intercept;
// - the clock: the frames' real time; the Insert menu: gfx.renderer().menuOpen; the game: game.state()'s mode and its
//   loading flag; the save: storage.saves.start(), the newest save and the launcher's slot (HOS_START_SLOT);
// - Skip opening: two rules.skips of the opening's events, Opening_Introduction and Opening_LoadingKokiriForest, the
//   events whose timelines Skip opening left unstarted.
//
// Its settings keep the Insert menu's keys, skip_title_screen and skip_opening ("store": "options"), and their rows'
// places. The row applies after a restart: off at the start (and no slot chosen), nothing is read and the machine ends
// at its first frame. Turning the mod off takes its rules and its skips away.

import { frame, state } from "longshot/game";
import gfx from "longshot/gfx";
import { captures, setRules, sites } from "longshot/hooks";
import { pad, press } from "longshot/input";
import log from "longshot/log";
import { skips } from "longshot/rules";
import settings, { changed } from "longshot/settings";
import { saves } from "longshot/storage";
import { Machine, TAP_FRAMES, screenOf, type Env, type Press, type Start, type Wait } from "./machine.js";
import { CAPTURES, KEY, OPENING_EVENTS, OPENING_KEY, PRESS_SECONDS, RULES, SITES } from "./skip.js";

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
changed.on(({ id }) => {
  if (id === OPENING_KEY)
    updateOpening();
});

// ---- Skip title screen ----

const machine = new Machine();
/** The clock, in ms: the frames' real time. */
let nowMs = 0;
let frameNo = 0;
let watching = false;

/** The run's start, as the machine has it. */
function startOf(): Start {
  const s = saves.start();
  if (s.kind === "slot" && s.slot !== null)
    return { kind: "slot", slot: s.slot, moves: s.moves };
  if (s.kind === "list")
    return { kind: "list", asked: s.asked ?? "", why: s.why ?? "" };
  return { kind: "newest" };
}

const BUTTONS: { [p in Press]: "a" | "dpadDown" | "dpadUp" } = { a: "a", aTap: "a", down: "dpadDown", up: "dpadUp" };

/** A for exactly TAP_FRAMES game frames: a filter sets it in the frames it reads, and is let go at the next (the
 *  button released there), so the game samples it once at any frame rate. */
function tapA(): void {
  let left = TAP_FRAMES;
  const filter = pad.intercept((draft) => {
    if (left <= 0) {
      filter.off();
      return;
    }
    left--;
    draft.buttons.a = true;
  });
}

const env: Env = {
  settingOn: () => settings.get(KEY) === true,
  start: startOf,
  // (the Insert menu alone: a mod's window that has the input holds the player's keys and pads, and these presses
  // are the mod's)
  menuOpen: () => gfx.renderer().menuOpen,
  playerSeen: () => {
    const mode = state().mode;
    return mode === "play" || mode === "movie";
  },
  loading: () => state().loading,
  newestSave: () => saves.start().newest,
  hasWaitSites: () => {
    const built = sites();
    return SITES.every((name) => built.some((s) => s.name === name && s.built));
  },
  frame: () => frameNo,
  tap: (p) => (p === "aTap" ? tapA() : press(BUTTONS[p], { seconds: PRESS_SECONDS })),
  log: (line) => log.info(line),
};

/** The waits the game told since the last frame, each logged. */
function told(): Wait[] {
  if (!watching)
    return [];
  const out: Wait[] = [];
  // (one capture a site: the waits of a frame, the first site's then the second's)
  for (const name of CAPTURES) {
    for (const r of captures(name).records) {
      const screen = screenOf(r.text);
      out.push({ screen, begunMs: nowMs });
      log.info(`skip title: the game waits for a button of ${r.text.slice(0, 40)} at frame ${frameNo}`
        + (screen === null ? ": not pressed there" : ""));
    }
  }
  return out;
}

// (the row applies after a restart: off at the start, the sites are never read; a slot the launcher chose is
// followed for this run alone, the row left as it is)
if (settings.get(KEY) === true || startOf().kind !== "newest") {
  setRules(RULES);
  watching = true;
}

frame.on(({ frame: f, dt }) => {
  if (machine.finished())
    return;
  frameNo = f;
  nowMs += dt * 1000;
  machine.input(nowMs, told(), env);
  if (machine.finished() && watching) {
    // (the skip is over: the sites read nothing more)
    watching = false;
    setRules("");
  }
});
