// The machine's tests, one for one the native mod's machine.rs tests (its parity): a fake Env, inputs every 16 ms,
// the waits told at the input after they began. Game-free; Longshot.exe mod test game/mods/skip-title runs them.

import type { Assert, Tests } from "longshot/testing";
import { Machine, TAP_FRAMES, type Env, type Press, type Start, type Wait } from "../src/machine.ts";

class Fake implements Env {
  on = false;
  menu = false;
  seen = false;
  isLoading = false;
  sites = false;
  taps: number[] = [];
  lines: string[] = [];
  now = 0;
  begin: Start = { kind: "newest" };
  pressed: string[] = [];
  /** Each press as the machine asked it ("aTap": A as a one-frame tap). */
  kinds: Press[] = [];
  constructor(init: Partial<Fake> = {}) {
    Object.assign(this, init);
  }
  settingOn() { return this.on; }
  start() { return this.begin; }
  menuOpen() { return this.menu; }
  playerSeen() { return this.seen; }
  loading() { return this.isLoading; }
  newestSave() { return "user/save/0/slot_00/progress.sav"; }
  hasWaitSites() { return this.sites; }
  frame() { return Math.floor(this.now / 16); }
  tap(p: Press) {
    this.taps.push(this.now);
    this.pressed.push(p === "a" || p === "aTap" ? "A" : p);
    this.kinds.push(p);
  }
  log(line: string) { this.lines.push(line); }
  has(...parts: string[]) {
    return this.lines.some((l) => parts.every((p) => l.includes(p)));
  }
}

function run(m: Machine, f: Fake, from: number, to: number, told: [number, number | null][] = []) {
  for (let t = from; t < to; t += 16) {
    f.now = t;
    const now: Wait[] = told.filter(([at]) => at > t - 16 && at <= t).map(([at, s]) => ({ screen: s, begunMs: at }));
    m.input(t, now, f);
  }
}

const tests: Tests = {
  "the menu held open past 120 s does not make it give up": async (_game, assert: Assert) => {
    const m = new Machine();
    const f = new Fake({ on: true, sites: true });
    run(m, f, 0, 10_000, [[5_000, 0]]);
    f.menu = true;
    run(m, f, 10_000, 200_000);
    f.menu = false;
    run(m, f, 200_000, 201_000);
    assert.ok(!m.finished(), f.lines.join("\n"));
    assert.ok(!f.has("gave up"));
    // and its own time still runs out after 120 s with the menu closed
    run(m, f, 201_000, 320_000);
    assert.ok(f.has("gave up"));
  },

  "a press taken by the list as it opens is the list's own": async (_game, assert) => {
    const m = new Machine();
    const f = new Fake({ on: true, sites: true });
    // the title waits at 1 s: its A at 1.3 s
    run(m, f, 0, 1_400, [[1_000, 0]]);
    assert.equal(f.taps.length, 1);
    const pressed = f.taps[0];
    // the list opens 100 ms after that press: it took it
    run(m, f, 1_400, 1_800, [[pressed + 100, 1]]);
    assert.equal(f.taps.length, 1, "no second press on top of the one it took");
    assert.ok(f.has("SystemLoadList_00", "counted as its own"));
    // its next press is a repeat, AGAIN_MS later
    run(m, f, 1_800, 2_200);
    assert.equal(f.taps.length, 2);
  },

  "the fallback press that lands as the list opens is its own": async (_game, assert) => {
    const m = new Machine();
    const f = new Fake({ on: true, sites: true });
    // no pressable wait told: the fallback from 45 s, a press every 2 s
    run(m, f, 0, 47_100);
    const taps = f.taps.length;
    assert.ok(taps >= 2);
    const last = f.taps[f.taps.length - 1];
    run(m, f, 47_100, 47_600, [[last + 200, 1]]);
    assert.equal(f.taps.length, taps, "the list is not pressed again at once");
    assert.ok(f.has("counted as its own"));
  },

  "presses stop once a load begins after the check's A": async (_game, assert) => {
    const m = new Machine();
    const f = new Fake({ on: true, sites: true });
    run(m, f, 0, 1_500, [[1_000, 2]]);
    assert.equal(f.taps.length, 1);
    f.isLoading = true;
    run(m, f, 1_500, 6_000);
    assert.equal(f.taps.length, 1);
    assert.ok(f.has("no more presses"));
  },

  "the timed path presses every 2 s from 20 s": async (_game, assert) => {
    const m = new Machine();
    const f = new Fake({ on: true, sites: false });
    run(m, f, 0, 25_000);
    assert.equal(f.taps.length, 3, "20, 22 and 24 s");
    assert.ok(f.taps[0] >= 20_000);
  },

  "a chosen slot is followed with the row off and moves before the list's A": async (_game, assert) => {
    const m = new Machine();
    const f = new Fake({ on: false, sites: true, begin: { kind: "slot", slot: 5, moves: 2 } });
    // the title waits at 1 s: one A, and no repeat before SLOT_TITLE_AGAIN_MS
    run(m, f, 0, 5_000, [[1_000, 0]]);
    assert.deepEqual(f.pressed, ["A"], f.lines.join("\n"));
    // the list opens at 5 s: two moves down, then its A
    run(m, f, 5_000, 6_600, [[5_000, 1]]);
    assert.deepEqual(f.pressed, ["A", "down", "down", "A"], f.lines.join("\n"));
    // (the check opens 200 ms after the list's A, which it took: its own press, then its repeat)
    run(m, f, 6_600, 7_400, [[6_700, 2]]);
    assert.deepEqual(f.pressed, ["A", "down", "down", "A", "A"], "the check's A: " + f.lines.join("\n"));
    assert.ok(f.has("SystemSaveLoad_00"));
    assert.ok(f.has("HOS_START_SLOT=5", "2 down"));
    assert.ok(!m.finished(), "on until the load");
  },

  "a chosen slot: the list the title's A opens is moved on, not given up": async (_game, assert) => {
    // (the game's way: the title's A opens the list within a few hundred ms, so that press is always near its wait)
    const m = new Machine();
    const f = new Fake({ on: true, sites: true, begin: { kind: "slot", slot: 2, moves: 2 } });
    run(m, f, 0, 1_400, [[1_000, 0]]);
    assert.deepEqual(f.pressed, ["A"]);
    const pressed = f.taps[0];
    run(m, f, 1_400, 3_300, [[pressed + 200, 1]]); // (to just after the list's A, before its repeat)
    assert.ok(!m.finished(), f.lines.join("\n"));
    assert.deepEqual(f.pressed, ["A", "down", "down", "A"], f.lines.join("\n"));
    assert.ok(f.has("after the title's A", "moving its cursor first"));
  },

  "a chosen slot: the title's A is a one-game-frame tap, released before the list opens, and the moves come first": async (_game, assert) => {
    // (a held A leaked into the list it opened, which took it on the newest save: the title's A is a tap with a slot)
    const m = new Machine();
    const f = new Fake({ on: true, sites: true, begin: { kind: "slot", slot: 1, moves: -1 } });
    run(m, f, 0, 9_340, [[1_000, 0]]);
    assert.ok(f.kinds.length >= 2, "the title's A repeats while the title waits: " + f.kinds.join(","));
    assert.ok(f.kinds.every((k) => k === "aTap"), "every title A a tap: " + f.kinds.join(","));
    // (the fake's input is one game frame, 16 ms: the tap is released TAP_FRAMES frames after it, and the list
    // opens 3 frames after the tap)
    const last = f.taps[f.taps.length - 1]!;
    const opens = last + 3 * 16;
    assert.ok(Math.floor(last / 16) + TAP_FRAMES < Math.floor(opens / 16), "released before the list's first frame");
    const n = f.kinds.length;
    run(m, f, 9_340, 12_000, [[opens, 1]]);
    assert.deepEqual(f.kinds.slice(n, n + 2), ["up", "a"], "the move, then the list's A (held as before)");
  },

  "a chosen slot: a check that opens before the moves gets B, back to the list, and the moves are made there": async (_game, assert) => {
    // (the list took the title's A as its own, on the newest save: B on its check goes back to the list)
    const m = new Machine();
    const f = new Fake({ on: true, sites: true, begin: { kind: "slot", slot: 2, moves: 2 } });
    run(m, f, 0, 1_400, [[1_000, 0]]);
    const pressed = f.taps[0];
    run(m, f, 1_400, 1_520, [[pressed + 100, 1], [pressed + 120, 2]]);
    run(m, f, 1_520, 2_400);
    assert.deepEqual(f.pressed, ["A", "b"], "B on the check, no A: " + f.lines.join("\n"));
    assert.ok(f.has("check opened", "B on the check, back to the list"));
    run(m, f, 2_400, 6_000, [[2_400, 1]]);
    assert.deepEqual(f.pressed.slice(2, 5), ["down", "down", "A"], "the moves on the list, then its A");
    assert.ok(!m.finished() || f.has("chosen slot"), f.lines.join("\n"));
  },

  "a chosen slot: a check that opens before the moves a second time ends the presses": async (_game, assert) => {
    const m = new Machine();
    const f = new Fake({ on: true, sites: true, begin: { kind: "slot", slot: 2, moves: 2 } });
    run(m, f, 0, 1_400, [[1_000, 0]]);
    const pressed = f.taps[0];
    run(m, f, 1_400, 1_520, [[pressed + 100, 1], [pressed + 120, 2]]);
    run(m, f, 1_520, 2_400);
    run(m, f, 2_400, 2_500, [[2_400, 1], [2_450, 2]]);
    run(m, f, 2_500, 6_000);
    assert.ok(m.finished(), f.lines.join("\n"));
    assert.deepEqual(f.pressed, ["A", "b"], "no move and no A on the second check");
    assert.ok(f.has("check opened", "chosen slot again: no more presses"));
  },

  "an earlier slot moves up": async (_game, assert) => {
    const m = new Machine();
    const f = new Fake({ on: true, sites: true, begin: { kind: "slot", slot: 0, moves: -1 } });
    run(m, f, 0, 2_000, [[1_000, 0]]);
    run(m, f, 2_000, 4_000, [[2_000, 1]]);
    assert.deepEqual(f.pressed.slice(0, 3), ["A", "up", "A"]);
  },

  "a slot without a save leaves the file list": async (_game, assert) => {
    const m = new Machine();
    const f = new Fake({ on: false, sites: true, begin: { kind: "list", asked: "3", why: "slot_03 has no save" } });
    run(m, f, 0, 4_000, [[1_000, 0]]);
    run(m, f, 4_000, 10_000, [[4_000, 1]]);
    assert.deepEqual(f.pressed, ["A"], "the title's A only: nothing chosen on the list, no new game");
    assert.ok(m.finished());
    assert.ok(f.has("HOS_START_SLOT=3: slot_03 has no save"));
    assert.ok(f.has("file list is open", "no press"));
  },

  "unset with the row off presses nothing, as before": async (_game, assert) => {
    const m = new Machine();
    const f = new Fake({ on: false, sites: true });
    run(m, f, 0, 30_000, [[1_000, 0]]);
    assert.ok(f.taps.length === 0 && m.finished());
  },

  "a chosen slot is never pressed blind": async (_game, assert) => {
    // (no sites: the timed path cannot choose a slot)
    let m = new Machine();
    let f = new Fake({ on: true, sites: false, begin: { kind: "slot", slot: 2, moves: 1 } });
    run(m, f, 0, 30_000);
    assert.ok(f.taps.length === 0 && m.finished(), f.lines.join("\n"));
    // (sites, but no wait told in 45 s: no blind fallback either)
    m = new Machine();
    f = new Fake({ on: true, sites: true, begin: { kind: "slot", slot: 2, moves: 1 } });
    run(m, f, 0, 60_000);
    assert.ok(f.taps.length === 0 && m.finished(), f.lines.join("\n"));
  },
};

export default tests;
