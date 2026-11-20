// Native Hello's tests, against the fake game: its C stood in for by the add() a test registers (game.native.register),
// so its script runs without its library or the game.

const infos = (game) => game.logs.filter((l) => l.level === "info").map((l) => l.text);

export default {
  "the script calls its native add() and logs the sum": async (game, assert) => {
    game.native.register("add", (a, b) => a + b);
    await game.frames(1);
    assert.deepEqual(infos(game), ["add(2, 3) = 5"]);
    assert.deepEqual(game.native.calls.map((c) => [c.name, c.args, c.result]), [["add", [2, 3], 5]]);
  },

  "without its native code the call fails, and the mod says why": async (game, assert) => {
    await game.frames(1);
    assert.deepEqual(infos(game), []);
    assert.match(game.logs.find((l) => l.level === "warn").text, /^no native add\(\): .*exports no native function "add"/);
  },

  "a native mod turned off answers nothing": async (game, assert) => {
    game.native.register("add", (a, b) => a + b).off();
    await game.frames(1);
    assert.match(game.logs.find((l) => l.level === "warn").text, /turned off/);
    assert.equal(game.native.calls.length, 0);
  },
};
