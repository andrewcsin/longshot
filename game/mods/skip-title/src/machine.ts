// When Skip title screen presses A: the state machine, with nothing of the game in it (main.ts gives it the clock,
// the waits the game tells, and what it needs to know through Env). A port of the native mod's machine.rs; its tests
// are test/machine.test.ts, the native tests one for one.
//
// The presses are added to whatever the player and a test's script do, and they stop as soon as the player is
// running, or after 120 s of the skip's own time. When they come:
//
// - The hook path (the supported build): the game says when it waits. Its title sequence waits for a button of the
//   title screen (Title_00), whose first button is the way on to the saves when there is one; then the file list
//   waits (SystemLoadList_00, open on the newest save), and then its check (SystemSaveLoad_00), whose Yes ends in the
//   game's own load of that save. The sites menu.buttonWait and menu.buttonWaitNoDecideAnim tell each wait's screen as
//   it begins (a capture rule, read at the next frame). On those three screens alone A is pressed, 300 ms after the
//   wait begins, again every 600 ms for the first 4 and every 2 s after, until the next wait begins; a wait on any
//   other screen gets nothing, and a screen waiting a 4th time (a press that leads back) ends the presses. Once the
//   check has had its A and a load begins after it (the loading flag seen down since the press, then up once the A is
//   released), no more: the press was taken, and more would land on the load and the spawn.
// - The timed path: on another build, whose table does not have the sites, A from 20 s after the game's first frame,
//   every 2 s, blind to what the game shows. On the supported build, when no wait on those three screens was told by
//   45 s, the same every 2 s from then (the fallback), until one is told: then the hook path again.
//
// Each screen gets exactly its own press (game/DESIGN.md, "Fixed on the way" 2). A press is held 200 ms; a wait that
// begins within TAKEN_MS of one of the skip's presses may have taken it, so that press is counted as the new screen's
// (and logged so), and the screen is pressed again only as a repeat of it.
//
// The skip's clock stops while the Insert menu holds it ("Fixed on the way" 1): the 120 s give-up, the 45 s grace and
// the timed path's first 20 s count only the time the menu is closed.

/** The switch the launcher sets for a run's save slot. */
export const SWITCH = "HOS_START_SLOT";

/** The screens whose button waits get A on the hook path, in the order the game shows them. */
export const PRESS_ON = ["Title_00", "SystemLoadList_00", "SystemSaveLoad_00"] as const;

/** The timed path: the wait before the first press (the intro and title take about 23 s on the supported build). */
export const FIRST_MS = 20_000;
/** The timed path's gap between presses, and the hook path's after the first 4 of a wait. */
export const EVERY_MS = 2_000;
/** When the skip gives up, in its own time (the menu's time not counted). */
export const GIVE_UP_MS = 120_000;
/** The hook path: a wait's first press this long after it began (its screen's opening). */
export const SETTLE_MS = 300;
/** The hook path: a wait's next presses this often, for the first PRESSES_PER_WAIT. */
export const AGAIN_MS = 600;
/** Presses of one wait at AGAIN_MS before they slow to EVERY_MS. */
export const PRESSES_PER_WAIT = 4;
/** No wait on the three screens told by this long (the skip's own time): the fallback. */
export const HOOK_GRACE_MS = 45_000;
/** A screen that waits more than this many times ends the presses. */
export const BEGINS_MOST = 3;
/** A press's A (held 200 ms) is released by this long after its tap. */
export const RELEASED_MS = 250;
/** A wait that begins within this long after one of the skip's presses may have taken it: the press is that wait's. */
export const TAKEN_MS = RELEASED_MS + SETTLE_MS;
/** With a slot chosen, the title's A again only after this long with the title still the latest wait: a repeat that
 *  landed as the file list opened would be the list's A, on the newest save. */
export const SLOT_TITLE_AGAIN_MS = 8_000;

/** A press: A (held PRESS_SECONDS), A as a one-game-frame tap, a move on the file list, or B (back from a check that
 *  opened too soon). */
export type Press = "a" | "aTap" | "down" | "up" | "b";

/** A tap's hold, in game frames: with a slot chosen the title's A is pressed in one frame and released in the next,
 *  whatever the frame rate, so the file list it opens never takes it as its own A (a held one did: the list chose
 *  the newest save). */
export const TAP_FRAMES = 1;

/** The run's start (storage.saves.start): the newest save, a chosen slot with a save, or a choice left to the list. */
export type Start =
  | { kind: "newest" }
  | { kind: "slot"; slot: number; moves: number }
  | { kind: "list"; asked: string; why: string };

/** What the machine asks of the game and the host. */
export interface Env {
  /** Whether the Skip title screen setting is on. */
  settingOn(): boolean;
  /** The run's start: the launcher's slot (HOS_START_SLOT), else the newest save. */
  start(): Start;
  /** Whether the Insert menu is open (its presses are its own: the skip holds still meanwhile). */
  menuOpen(): boolean;
  /** Whether the player is running (the game is loaded). */
  playerSeen(): boolean;
  /** Whether the game is loading a map. */
  loading(): boolean;
  /** The most recent save's path, null when the game has none yet. */
  newestSave(): string | null;
  /** Whether this build has menu.buttonWait's sites. */
  hasWaitSites(): boolean;
  /** The frame the log's lines name. */
  frame(): number;
  /** Presses a button. */
  tap(press: Press): void;
  /** A line of the log. */
  log(line: string): void;
}

/** A wait the game told: its screen (its index in PRESS_ON, null another) and when it began (ms of the clock). */
export interface Wait {
  screen: number | null;
  begunMs: number;
}

/** The screen's index in PRESS_ON, null for any other. */
export function screenOf(name: string): number | null {
  const i = (PRESS_ON as readonly string[]).indexOf(name);
  return i < 0 ? null : i;
}

/** The skip's state, one input a game frame. */
export class Machine {
  private started = false;
  private active = false;
  private done = false;
  private hooked = false;
  private blind = false;
  private pressable = false;
  private checked = false;
  private downSince = false;
  private releasedMs = 0;
  private donePressing = false;
  /** The skip's own clock: ms counted while the menu was closed. */
  private ownMs = 0;
  /** The clock at the last input, to count the skip's own time. */
  private lastNow: number | null = null;
  /** The next press is due when the skip's own clock reaches this. */
  private nextOwn = 0;
  /** The latest wait taken. */
  private wait: Wait | null = null;
  private waitPresses = 0;
  private begins = [0, 0, 0];
  /** The skip's last press: the clock when tapped. */
  private lastPressMs: number | null = null;
  private firstMs = 0;
  /** The launcher chose the start (HOS_START_SLOT): followed with the row off, and no blind presses. */
  private explicit = false;
  /** The chosen slot cannot be followed: the file list is left for the player. */
  private listOnly = false;
  /** The file list's cursor moves still to make before its A (down when positive). */
  private movesLeft = 0;
  /** The check opened before the moves: B on it once, back to the list, whose cursor is still on the newest save. */
  private backing = false;
  private backs = 0;

  /** Whether the skip is over: the sites read nothing more. */
  finished(): boolean {
    return this.done;
  }

  private finish() {
    this.active = false;
    this.done = true;
  }

  /** One input, at `now` (the clock, ms), with the waits the game told since the last (oldest first: the latest is
   *  the one that counts). */
  input(now: number, told: readonly Wait[], env: Env): void {
    // (the skip's own clock: the time since the last input, unless the menu holds it)
    const held = this.started && env.menuOpen();
    if (this.lastNow !== null && !held)
      this.ownMs += Math.max(0, now - this.lastNow);
    this.lastNow = now;
    if (!this.started) {
      this.started = true;
      this.firstMs = now;
      this.nextOwn = FIRST_MS;
      const start = env.start();
      this.explicit = start.kind !== "newest";
      if (!this.explicit && !env.settingOn()) {
        this.finish();
        return;
      }
      const save = env.newestSave();
      if (save === null) {
        env.log("skip title: no saved game yet: the title screen stays");
        this.finish();
        return;
      }
      this.active = true;
      this.hooked = env.hasWaitSites();
      const frame = env.frame();
      if (this.explicit && !this.hooked) {
        env.log(`skip title: ${SWITCH} is set, but this build has no menu.buttonWait sites, so no slot can be `
          + "chosen: the title screen stays");
        this.finish();
        return;
      }
      if (start.kind === "slot") {
        this.movesLeft = start.moves;
        const moves = start.moves === 0 ? "no move" : start.moves > 0 ? `${start.moves} down` : `${-start.moves} up`;
        env.log(`skip title: ${SWITCH}=${start.slot}: the launcher's slot_${String(start.slot).padStart(2, "0")}, `
          + `${moves} on the file list from the newest save (${save}): pressing A on the title, moving on its list and `
          + `A on its check, as the game waits on each, from frame ${frame}`);
      } else if (start.kind === "list") {
        this.listOnly = true;
        env.log(`skip title: ${SWITCH}=${start.asked}: ${start.why}: pressing A on the title only; its file list is `
          + `left for you to choose, from frame ${frame}`);
      }
      if (!this.explicit && this.hooked) {
        env.log(`skip title: ${save} is the most recent save: pressing A on the title, its file list and its check `
          + `as the game waits on each (menu.buttonWait), from frame ${frame}`);
      } else if (!this.explicit) {
        env.log(`skip title: ${save} is the most recent save: this build has no menu.buttonWait sites: pressing A `
          + `from ${FIRST_MS / 1000} s, every ${EVERY_MS / 1000} s`);
      }
    }
    if (!this.active)
      return;
    if (!this.explicit && !env.settingOn()) {
      env.log("skip title: the row was turned off while waiting");
      this.finish();
      return;
    }
    if (held)
      return; // (the Insert menu is open: its presses are its own, and the skip's clock stands still)
    if (env.playerSeen()) {
      env.log(`skip title: loaded, the player is running at frame ${env.frame()}, `
        + `${((now - this.firstMs) / 1000).toFixed(1)} s after the first controller read`);
      this.finish();
      return;
    }
    if (this.ownMs >= GIVE_UP_MS) {
      env.log(`skip title: gave up after ${GIVE_UP_MS / 1000} s`);
      this.finish();
      return;
    }
    if (this.hooked) {
      this.hookInput(now, told, env);
      return;
    }
    if (this.ownMs < this.nextOwn)
      return;
    this.press(now, env);
    this.nextOwn = this.ownMs + EVERY_MS;
  }

  private press(now: number, env: Env, press: Press = "a") {
    env.tap(press);
    this.lastPressMs = now;
  }

  /** A wait the game told begins: the last press counted as its own when it may have taken it. */
  private takeWait(w: Wait, env: Env): boolean {
    this.wait = w;
    this.waitPresses = 0;
    // (a new wait's first press is SETTLE_MS after it began, whatever came before)
    this.nextOwn = -Infinity;
    const screen = w.screen;
    if (screen === null)
      return true;
    this.begins[screen]++;
    if (this.begins[screen] > BEGINS_MOST) {
      env.log(`skip title: the game waits on ${PRESS_ON[screen]} for the ${this.begins[screen]}th time: no more presses`);
      this.finish();
      return false;
    }
    this.pressable = true;
    const frame = env.frame();
    if (this.listOnly && screen === 1) {
      env.log(`skip title: the file list is open at frame ${frame}: it is yours to choose a save on (no press)`);
      this.finish();
      return false;
    }
    if (this.blind) {
      this.blind = false;
      env.log(`skip title: the game waits on ${PRESS_ON[screen]} at frame ${frame}: pressing as it waits again`);
    }
    // (one of the skip's presses tapped just before this wait began may be the one this screen took: it is this
    // screen's own press, and the screen is pressed again only as its repeat)
    if (this.explicit && screen === 2 && this.movesLeft !== 0) {
      // (the check opened before the list's cursor reached the chosen slot: the list took an A on the newest save,
      // not the launcher's. B on the check once goes back to the list, its cursor still on the newest save, and the
      // moves are made there; a second time the check is left for the player, who can go back)
      if (this.backs < 1) {
        this.backs++;
        this.backing = true;
        env.log(`skip title: the check opened at frame ${frame} before the file list's cursor reached the chosen `
          + "slot: the list took an A on the newest save: B on the check, back to the list");
        return true;
      }
      env.log(`skip title: the check opened at frame ${frame} before the file list's cursor reached the chosen `
        + "slot again: no more presses");
      this.finish();
      return false;
    }
    const p = this.lastPressMs;
    if (p !== null && w.begunMs >= p && w.begunMs - p <= TAKEN_MS) {
      if (this.explicit && screen === 1 && this.movesLeft !== 0) {
        // (the title's A opened the list: that press is the title's, so the list's cursor is moved first; were the
        // list to take it too, its check would open before the moves are made, above)
        env.log(`skip title: the file list opened at frame ${frame} after the title's A: moving its cursor first`);
        return true;
      }
      this.waitPresses = 1;
      this.nextOwn = this.ownMs + AGAIN_MS;
      env.log(`skip title: A on ${PRESS_ON[screen]} at frame ${frame} (the press made as it opened: counted as its own)`);
      this.noteCheck(screen, p, env);
    }
    return true;
  }

  /** After the check's press: the loading flag as it was then, and when the A is released. */
  private noteCheck(screen: number, pressedAt: number, env: Env) {
    if (screen === PRESS_ON.length - 1) {
      this.checked = true;
      this.downSince = !env.loading();
      this.releasedMs = pressedAt + RELEASED_MS;
    }
  }

  private hookInput(now: number, told: readonly Wait[], env: Env) {
    const w = told.length > 0 ? told[told.length - 1] : undefined;
    if (w !== undefined && !this.takeWait(w, env))
      return;
    if (this.donePressing)
      return;
    if (this.checked) {
      // (the check's A taken: a load that begins after its press, seen once the A is released)
      if (!env.loading()) {
        this.downSince = true;
      } else if (this.downSince && now >= this.releasedMs) {
        this.donePressing = true;
        env.log(`skip title: the game is loading at frame ${env.frame()}, after the check's A: no more presses`);
        return;
      }
    }
    if (!this.pressable && !this.blind) {
      if (this.ownMs < HOOK_GRACE_MS)
        return;
      if (this.explicit) {
        env.log(`skip title: the game told no button wait on the title, its list or its check in ${HOOK_GRACE_MS / 1000} `
          + "s: with a slot chosen nothing is pressed blind: the title screen stays");
        this.finish();
        return;
      }
      this.blind = true;
      this.nextOwn = this.ownMs;
      env.log(`skip title: the game told no button wait on the title, its list or its check in ${HOOK_GRACE_MS / 1000} `
        + `s: pressing A every ${EVERY_MS / 1000} s until it does`);
    }
    if (this.blind) {
      if (this.ownMs < this.nextOwn)
        return;
      this.press(now, env);
      this.nextOwn = this.ownMs + EVERY_MS;
      return;
    }
    const wait = this.wait;
    if (wait === null || wait.screen === null)
      return;
    const screen = wait.screen;
    if (now < wait.begunMs + SETTLE_MS || this.ownMs < this.nextOwn)
      return;
    if (this.backing) {
      // (B, back from the check to the list: not an A, so no screen takes it as its choice)
      this.backing = false;
      this.wait = null;
      env.tap("b");
      env.log(`skip title: B on ${PRESS_ON[screen]} at frame ${env.frame()}`);
      this.nextOwn = this.ownMs + AGAIN_MS;
      return;
    }
    if (this.explicit && screen === 1 && this.movesLeft !== 0) {
      // (the chosen slot: the list's cursor moved first, one slot a press; not an A, so not a press a next screen
      // could take)
      const down = this.movesLeft > 0;
      env.tap(down ? "down" : "up");
      this.movesLeft -= down ? 1 : -1;
      env.log(`skip title: ${down ? "down" : "up"} on ${PRESS_ON[screen]} at frame ${env.frame()}`
        + (this.movesLeft === 0 ? " (the chosen slot)" : ""));
      this.nextOwn = this.ownMs + AGAIN_MS;
      return;
    }
    // (with a slot chosen, the title's A is a one-frame tap: the list it opens never sees it held)
    this.press(now, env, this.explicit && screen === 0 ? "aTap" : "a");
    if (this.waitPresses === 0)
      env.log(`skip title: A on ${PRESS_ON[screen]} at frame ${env.frame()}`);
    this.waitPresses++;
    this.noteCheck(screen, now, env);
    this.nextOwn = this.ownMs
      + (this.explicit && screen === 0 ? SLOT_TITLE_AGAIN_MS : this.waitPresses < PRESSES_PER_WAIT ? AGAIN_MS : EVERY_MS);
  }
}
