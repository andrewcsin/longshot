// Example Dependent's tests, run with `longshot-mod test` against the fake game. The fake game runs one mod and does
// not resolve dependencies: that this mod loads after local/example-lib, and not without it, is checked against the
// resolver by tests/mod_vectors/resolve.json (tests/test_mod_examples.py checks those cases use these manifests).

import type { FakeGame, Tests } from "@longshot/mod-tools";

const texts = (game: FakeGame): string[] => game.logs.map((l) => l.text);

export default {
  "runs alone in the fake game: dependencies are the resolver's": async (game, assert) => {
    assert.deepEqual(game.manifest.dependencies, ["local/example-lib >= 1.1.0"]);
    await game.frames(3);
    assert.deepEqual(game.faults, []);
  },

  "logs each gain and spend, not the rupees Link starts with": async (game, assert) => {
    game.enterMap("test-shop").setPlayer({ rupees: 20, maxRupees: 99 });
    await game.frames(2);
    game.setPlayer({ rupees: 25 });
    await game.frames(2);
    game.setPlayer({ rupees: 24 });
    await game.frames(1);
    game.setPlayer({ rupees: 4 });
    await game.frames(1);
    assert.deepEqual(texts(game), ["+5 rupees (25 / 99)", "-1 rupee (24 / 99)", "-20 rupees (4 / 99)"]);
  },

  "starts again after the title screen": async (game, assert) => {
    game.enterMap("test-shop").setPlayer({ rupees: 20, maxRupees: 99 });
    await game.frames(1);
    game.toTitle();
    await game.frames(1);
    game.enterMap("test-shop").setPlayer({ rupees: 50, maxRupees: 99 });
    await game.frames(1);
    assert.deepEqual(texts(game), []);
  },

  "without player.state.maxRupees the line leaves the wallet out, rather than showing a 0": async (game, assert) => {
    game.removeFeature("player.state.maxRupees");
    game.enterMap("test-shop").setPlayer({ rupees: 20, maxRupees: 99 });
    await game.frames(2);
    game.setPlayer({ rupees: 25 });
    await game.frames(1);
    assert.deepEqual(texts(game), ["+5 rupees (25)"]);
  },

  "without player.state.rupees the rupees read null, which is why mod.json requires it": async (game, assert) => {
    game.removeFeature("player.state.rupees");
    game.enterMap("test-shop").setPlayer({ rupees: 20, maxRupees: 99 });
    await game.frames(1);
    game.setPlayer({ rupees: 30 });
    await game.frames(1);
    assert.deepEqual(texts(game), []);
  },
} satisfies Tests;
