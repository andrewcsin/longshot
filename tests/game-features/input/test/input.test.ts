// longshot/input, and the setup API's controller (press, hold, replay, record). In the game the setup API's presses are
// a filter after every mod's (the mod's pad.state is what the player holds, before any filter), so there what they do
// is seen in the game: Link moves.

import type { FakeGame, Tests } from "@longshot/mod-tools";

const said = (game: FakeGame, prefix: string) => game.logs.filter((l) => l.text.startsWith(prefix)).map((l) => l.text);

export default {
  "pad.state is the controller as the player holds it": { fake: true, run: async (game, assert) => {
    await game.loadSave("kokiri-start");
    await game.press("a", 3);
    await game.frames(2);
    assert.deepEqual(said(game, "pad: a"), ["pad: a down", "pad: a up"]);
  } },

  "a filter: L and R together reach the game as ZL": { fake: true, run: async (game, assert) => {
    await game.loadSave("kokiri-start");
    game.input.setPad({ buttons: { l: true, r: true } });
    await game.frames(1);
    assert.equal(game.input.gameReads.buttons.zl, true);
    assert.equal(game.input.gameReads.buttons.l, false);
  } },

  "an action by its key; the mod's press and rumble": { fake: true, run: async (game, assert) => {
    await game.loadSave("kokiri-start");
    game.input.holdKey("J");
    await game.frames(1);
    game.input.releaseKey("J");
    await game.frames(1);
    assert.deepEqual(said(game, "jump: "), ["jump: pressed", "jump: released"]);
    assert.deepEqual(game.input.presses.map((p) => p.button), ["b"]);
    assert.equal(game.input.rumbles.length, 1);
  } },

  // (UNCONFIRMED in the game: the setup API's filter driving Link, the left stick held up for a second)
  "a replay of the left stick moves Link": async (game, assert) => {
    await game.loadSave("kokiri-start");
    await game.frames(2);
    const from = game.player()!.position;
    await game.replay("0:LUP/60");
    if (game.isReal) {
      const to = game.player()!.position;
      assert.ok(Math.hypot(to.x - from.x, to.z - from.z) > 0.5, `Link moved from ${JSON.stringify(from)} to ${JSON.stringify(to)}`);
    } else {
      assert.ok(said(game, "pad: connected").length >= 1);
    }
  },

  // (the fake game records what the game read; the game records what the player holds, before every filter, so a
  // hold of the setup API's own is not in it there: a route is recorded from a person's play)
  "record() gives back what was held, as a replay": { fake: true, run: async (game, assert) => {
    await game.loadSave("kokiri-start");
    const recording = game.record(20);
    game.hold("a", 5);
    const steps = await recording;
    const a = steps.find((s) => s.buttons?.includes("a"));
    assert.ok(a, JSON.stringify(steps));
    assert.ok((a.frames ?? 0) >= 4 && (a.frames ?? 0) <= 6, JSON.stringify(a));
  } },
} satisfies Tests;
