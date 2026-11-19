// Link HUD's tests, run with `longshot-mod test` against the fake game, which applies the mod's UI batches with the
// game's rules and lets a test read the tree and act as the player (game.ui: lib/fake-ui.js). Map names are made up.
// The UI shows from the end of the first frame (the batch is sent at the end of each frame's update), so a test steps
// a frame before it reads; a change an effect makes (the window's list) shows a frame later.

const windowText = (game) => game.ui.text(game.ui.window("rupee-log").root);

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

  "the window lists each change of rupees, and Clear empties it": async (game, assert) => {
    game.enterMap("test-field").setPlayer({ life: 12, maxLife: 12, rupees: 5 });
    await game.frames(1);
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

  "choosing an entry logs it": async (game, assert) => {
    game.enterMap("test-field").setPlayer({ life: 12, maxLife: 12, rupees: 5 });
    await game.frames(1);
    game.setPlayer({ rupees: 6 });
    await game.frames(2);
    game.ui.press({ type: "List" }, 0);
    await game.frames(1);
    assert.deepEqual(game.logs.map((l) => l.text), ["change 1: 1"]);
  },

  "the player closes the window": async (game, assert) => {
    await game.frames(1);
    assert.equal(game.ui.windows().length, 1);
    game.ui.close("rupee-log");
    assert.equal(game.ui.windows().length, 0);
    await game.frames(1);
    assert.deepEqual(game.logs.map((l) => l.text), ["rupee log closed"]);
  },

  "the HUD takes no input": async (game, assert) => {
    game.enterMap("test-field").setPlayer({ life: 12, maxLife: 12, rupees: 5 });
    await game.frames(1);
    assert.throws(() => game.ui.focus("5 rupees"), /takes no focus events/);
  },
};
