// Example Library's tests, run with `longshot-mod test` against the fake game. The helper is plain JavaScript, so
// the tests import it directly too.

import { count } from "../format.js";

export default {
  "says it is ready when it loads": async (game, assert) => {
    await game.start();
    assert.deepEqual(game.logs.map((l) => l.text), ["example-lib ready: 1 helper"]);
  },

  "needs no permission": async (game, assert) => {
    game.revoke("state.read");
    await game.frames(3);
    assert.equal(game.logs.length, 1);
    assert.deepEqual(game.faults, []);
  },

  "count picks the word": (game, assert) => {
    assert.equal(count(0, "rupee", "rupees"), "0 rupees");
    assert.equal(count(1, "rupee", "rupees"), "1 rupee");
    assert.equal(count(-1, "rupee", "rupees"), "-1 rupee");
    assert.equal(count(20, "rupee", "rupees"), "20 rupees");
  },
};
