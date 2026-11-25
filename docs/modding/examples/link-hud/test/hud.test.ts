// Link HUD's tests, run with `Longshot.exe mod test` on the game's engine over a fake game, which applies the mod's UI batches with the
// game's rules and lets a test read the tree and act as the player (game.ui: lib/fake-ui.js). Map names are made up.
// The UI shows from the end of the first frame (the batch is sent at the end of each frame's update), so a test steps
// a frame before it reads; a change an effect makes (the window's list) shows a frame later. The rupee log starts closed:
// its key (F7, the keybind setting "rupee_log") opens it, as the player would.

import type { FakeGame, Tests } from "longshot/testing";

function windowText(game: FakeGame) {
  const w = game.ui.window("rupee-log");
  if (!w)
    throw new Error("no rupee-log window");
  return game.ui.text(w.root);
}

/** The player presses the rupee log's key (F7) once, a frame on (the mod is running then): the window opens, or closes,
 *  at that frame's end */
async function pressKey(game: FakeGame) {
  await game.frames(1);
  game.input.holdKey("F7");
  await game.frames(1);
  game.input.releaseKey("F7");
  await game.frames(1);
}

export default {
  "shows the hearts and the rupees on the HUD": async (game, assert) => {
    game.enterMap("test-field").setPlayer({ life: 12, maxLife: 12, rupees: 5 });
    await game.frames(1);
    const [hud] = game.ui.hud();
    assert.equal(game.ui.text(hud), "3 / 3 hearts 5 rupees");
    assert.equal(game.ui.find("5 rupees").props.color, "accent");
  },

  "shows nothing of Link on the title screen": async (game, assert) => {
    await game.frames(2);
    const [hud] = game.ui.hud();
    assert.equal(game.ui.text(hud), "");
  },

  "a low heart count is danger, and bold": async (game, assert) => {
    game.enterMap("test-field").setPlayer({ life: 12, maxLife: 12, rupees: 0 });
    await game.frames(1);
    game.setPlayer({ life: 3 });
    await game.frames(1);
    const text = game.ui.find("0.75 / 3 hearts");
    assert.equal(text.props.color, "danger");
    assert.equal(text.props.weight, "bold");
  },

  "sends nothing while nothing changes": async (game, assert) => {
    game.enterMap("test-field").setPlayer({ life: 12, maxLife: 12, rupees: 5 });
    await game.frames(1);
    const commits = game.ui.commits;
    await game.frames(30);
    assert.equal(game.ui.commits, commits);
    game.setPlayer({ life: 8 });
    await game.frames(1);
    assert.equal(game.ui.commits, commits + 1);
    assert.deepEqual(game.ui.lastBatch, [["text", game.ui.find("2 / 3 hearts").id, "2 / 3 hearts"]]);
  },

  "the rupee log starts closed, and its key opens and closes it": async (game, assert) => {
    await game.frames(2);
    assert.equal(game.ui.windows().length, 0);
    await pressKey(game);
    assert.deepEqual(game.ui.windows().map((w) => w.id), ["rupee-log"]);
    await pressKey(game);
    assert.equal(game.ui.windows().length, 0);
  },

  "opened, it leaves the game its input until the player clicks it, and a click outside gives it back": async (game,
    assert) => {
    game.input.setPad({ buttons: { a: true } });
    await pressKey(game);
    assert.equal(game.ui.focused(), null);
    assert.equal(game.input.gameReads.buttons.a, true);
    game.ui.click("rupee-log");
    await game.frames(1);
    assert.equal(game.ui.focused(), "rupee-log");
    assert.equal(game.input.gameReads.buttons.a, false);
    await pressKey(game);   // (the key is the window's while it has the input: it stays open)
    assert.equal(game.ui.windows().length, 1);
    game.ui.clickOutside();
    await game.frames(1);
    assert.equal(game.ui.focused(), null);
    assert.equal(game.input.gameReads.buttons.a, true);
    assert.equal(game.ui.windows().length, 1);
  },

  "the window lists each change of rupees, and Clear empties it": async (game, assert) => {
    game.enterMap("test-field").setPlayer({ life: 12, maxLife: 12, rupees: 5 });
    await pressKey(game);
    assert.equal(windowText(game), "No change yet Clear");
    assert.equal(game.ui.find("Clear").props.disabled, true);
    game.setPlayer({ rupees: 25 });
    await game.frames(2);
    game.setPlayer({ rupees: 15 });
    await game.frames(2);
    assert.equal(windowText(game), "2 changes -10 15 +20 25 Clear");
    assert.equal(game.ui.find("15").props.color, "danger");
    game.ui.press("Clear");
    await game.frames(1);
    assert.equal(windowText(game), "No change yet Clear");
  },

  "it lists the changes made while it was closed": async (game, assert) => {
    game.enterMap("test-field").setPlayer({ life: 12, maxLife: 12, rupees: 5 });
    await game.frames(1);
    game.setPlayer({ rupees: 8 });
    await game.frames(2);
    await pressKey(game);
    assert.equal(windowText(game), "1 change +3 8 Clear");
  },

  "choosing an entry logs it": async (game, assert) => {
    game.enterMap("test-field").setPlayer({ life: 12, maxLife: 12, rupees: 5 });
    await pressKey(game);
    game.setPlayer({ rupees: 6 });
    await game.frames(2);
    game.ui.press({ type: "List" }, 0);
    await game.frames(1);
    assert.deepEqual(game.logs.map((l) => l.text), ["change 1: 1"]);
  },

  "the player closes the window: closed at once, onClose only hears it, and the key opens it again": async (game,
    assert) => {
    await pressKey(game);
    game.ui.click("rupee-log");
    assert.equal(game.ui.windows().length, 1);
    game.ui.close("rupee-log");
    assert.equal(game.ui.windows().length, 0);
    assert.equal(game.ui.focused(), null);
    await game.frames(1);
    assert.deepEqual(game.logs.map((l) => l.text), ["rupee log closed"]);
    assert.equal(game.ui.windows().length, 0);
    await pressKey(game);   // (the handle says closed: one press opens it)
    assert.deepEqual(game.ui.windows().map((w) => w.id), ["rupee-log"]);
  },

  "the HUD takes no input": async (game, assert) => {
    game.enterMap("test-field").setPlayer({ life: 12, maxLife: 12, rupees: 5 });
    await game.frames(1);
    assert.throws(() => game.ui.focus("5 rupees"), /takes no focus events/);
  },
} satisfies Tests;
