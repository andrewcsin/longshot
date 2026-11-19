// The misbehaving test mod's tests: each misdeed becomes the fault the docs promise, and the fake game (and the test
// runner) go on afterwards. Map names are the mod's own made-up ones.
//
// `longshot-mod test` hands each test a strict fake game, where a fault fails the frames() that met it: that is how
// the first tests see each fault's name. The last ones need the game's own rule (a mod that faults 3 times in a minute
// is stopped), so they make a lenient game for the same mod.

/** Runs body with a lenient fake game (strict: false) for this mod, and stops it afterwards. */
async function lenient(game, body) {
  const g = new game.constructor({ modDir: game.modDir, manifest: game.manifest, strict: false });
  try {
    await body(g);
  } finally {
    g.stop();
  }
}

export default {
  // ---- each misdeed, by name (strict) ----

  "a call without its permission: PermissionDenied, and the mod does not start": async (game, assert) => {
    game.revoke("state.read");
    await assert.rejects(game.start(), /PermissionDenied: longshot\.game\.on\("update"\) needs the permission "state\.read"/);
    assert.deepEqual(game.logs, []);
  },

  "flooding the log: LimitExceeded at the 101st line": async (game, assert) => {
    game.enterMap("misbehave-flood");
    await assert.rejects(game.frames(1), /LimitExceeded: more than 100 log lines in a second/);
    assert.equal(game.logs.filter((l) => l.text.startsWith("flood line ")).length, 100);
  },

  "a listener that never returns: Timeout, and the game goes on": async (game, assert) => {
    game.enterMap("misbehave-loop");
    await assert.rejects(game.frames(1), /the mod threw in game\.update at frame 1: Timeout/);
    game.enterMap("calm-room");
    await game.frames(3);                          // the realm still works: no new fault
    assert.deepEqual(game.faults.map((f) => f.name), ["Timeout"]);
    assert.equal(game.stopped, false);
  },

  "a number for a string: BadArgument": async (game, assert) => {
    game.enterMap("misbehave-wrong-type");
    await assert.rejects(game.frames(1), /BadArgument: longshot\.has's feature must be a string/);
  },

  "a missing argument: BadArgument": async (game, assert) => {
    game.enterMap("misbehave-no-argument");
    await assert.rejects(game.frames(1), /BadArgument: longshot\.game\.flags\.exists takes 1 argument\(s\), given 0/);
  },

  "a lone surrogate: BadArgument, and nothing logged": async (game, assert) => {
    game.enterMap("misbehave-lone-surrogate");
    await assert.rejects(game.frames(1), /BadArgument: longshot\.log\.info's parts\[0\] must be well-formed text/);
    assert.deepEqual(game.logs, []);
  },

  "an event the namespace lacks: BadArgument": async (game, assert) => {
    game.enterMap("misbehave-no-such-event");
    await assert.rejects(game.frames(1), /BadArgument: longshot\.game has no event "no-such-event"/);
  },

  "a non-finite number is refused (API 0.1 takes none from a mod: the test's own setters show the check)":
    async (game, assert) => {
      assert.throws(() => game.setPlayer({ pos: { x: Number.NaN } }), /setPlayer\.pos\.x must be a finite number/);
      assert.throws(() => game.setState({ mode: "play", map: "calm-room", age: "child", timeOfDay: Infinity }),
        /setState\.timeOfDay must be a finite number/);
    },

  "a listener that throws: the fault carries the mod's error": async (game, assert) => {
    game.enterMap("misbehave-throw");
    await assert.rejects(game.frames(1), /the mod threw in game\.update at frame 1: Error: thrown on purpose/);
    assert.equal(game.faults[0].where, "game.update");
  },

  // ---- the fault count (lenient, as in the game) ----

  "three faults in a minute stop the mod, and a stopped mod hears nothing": async (game, assert) => {
    await lenient(game, async (g) => {
      g.enterMap("misbehave-throw");
      await g.frames(10);                          // no rejection: faults are counted, not thrown
      assert.equal(g.faults.length, 3);
      assert.equal(g.stopped, true);
      assert.equal(g.frame, 3, "no frame runs after the stop");
      assert.deepEqual(g.logs.at(-1), { level: "error", text: "stopped after 3 faults in a minute", frame: 3 });
      g.enterMap("calm-room");
      await g.frames(5);
      assert.equal(g.frame, 3);
    });
  },

  "faults further apart than a minute do not stop it": async (game, assert) => {
    await lenient(game, async (g) => {
      g.enterMap("misbehave-throw");
      await g.frames(5, { dt: 30 });               // one fault every 30 s: never 3 within 60 s
      assert.equal(g.faults.length, 5);
      assert.equal(g.stopped, false);
    });
  },

  "every kind of fault counts toward the stop": async (game, assert) => {
    await lenient(game, async (g) => {
      for (const map of ["misbehave-flood", "misbehave-wrong-type", "misbehave-lone-surrogate"]) {
        g.enterMap(map);
        await g.frames(1);
      }
      assert.deepEqual(g.faults.map((f) => f.name), ["LimitExceeded", "BadArgument", "BadArgument"]);
      assert.equal(g.stopped, true);
    });
  },
};
