// First Mod's tests, run with `Longshot.exe mod test` on the game's engine over a fake game: no game needed. Map names are made up.
// The HUD shows from the end of the first frame, so a test steps a frame before it reads it.

import type { Tests } from "longshot/testing";

export default {
  "logs the hearts once, then when they change": async (game, assert) => {
    game.enterMap("test-field").setPlayer({ life: 12, maxLife: 12 });
    await game.frames(3);
    game.setPlayer({ life: 10 });
    await game.frames(3);
    assert.deepEqual(game.logs.map((l) => l.text), ["hearts: 3 / 3", "hearts: 2.5 / 3"]);
  },

  "shows the hearts on the HUD": async (game, assert) => {
    game.enterMap("test-field").setPlayer({ life: 12, maxLife: 12 });
    await game.frames(1);
    const [hud] = game.ui.hud();
    assert.equal(game.ui.text(hud), "3 / 3 hearts");
    assert.equal(game.ui.find("3 / 3 hearts").props.color, "ink");
  },

  "shows nothing on the title screen": async (game, assert) => {
    await game.frames(2);
    const [hud] = game.ui.hud();
    assert.equal(game.ui.text(hud), "");
  },

  "turns red at one heart, the setting's default": async (game, assert) => {
    game.enterMap("test-field").setPlayer({ life: 12, maxLife: 12 });
    await game.frames(1);
    game.setPlayer({ life: 4 });
    await game.frames(1);
    const text = game.ui.find("1 / 3 hearts");
    assert.equal(text.props.color, "danger");
    assert.equal(text.props.weight, "bold");
  },

  "turns red at the hearts the player chose": async (game, assert) => {
    game.enterMap("test-field").setPlayer({ life: 8, maxLife: 12 });
    await game.frames(1);
    assert.equal(game.ui.find("2 / 3 hearts").props.color, "ink");
    game.setSetting("warn_at", 2);   // as the player sets it in the Mods tab
    await game.frames(2);
    assert.equal(game.ui.find("2 / 3 hearts").props.color, "danger");
  },

  "does not start without state.read": async (game, assert) => {
    game.revoke("state.read");
    await assert.rejects(game.start(), /PermissionError/);
  },
} satisfies Tests;
