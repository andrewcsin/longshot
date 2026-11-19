// TEST MOD, NEVER TO BE PUBLISHED. It breaks the API's rules on purpose, so its tests can check that each
// misdeed becomes the fault the docs promise (docs/modding/scripting.md#errors) without taking the test runner down.
// Nothing here is an example to follow.
//
// The test picks a misdeed by putting Link in a map of that name: every update, the mod does what the map's name says.

const { log, game } = longshot;

const misdeeds = {
  // more than 100 log lines in a second: LimitExceeded at the 101st
  "misbehave-flood": () => {
    for (let i = 0; i < 150; i++)
      log.info(`flood line ${i}`);
  },
  // never returns: the fake game cuts the round of listeners off after 2 s, a Timeout fault
  "misbehave-loop": () => {
    for (;;) {
      // (nothing: on purpose)
    }
  },
  // a number where the API takes a string: BadArgument
  "misbehave-wrong-type": () => longshot.has(42),
  // too few arguments: BadArgument
  "misbehave-no-argument": () => game.flags.exists(),
  // half of a UTF-16 surrogate pair, which has no UTF-8 form: BadArgument
  "misbehave-lone-surrogate": () => log.info("half a pair: \uD83D"),
  // an event the namespace does not have: BadArgument
  "misbehave-no-such-event": () => game.on("no-such-event", () => {}),
  // a listener that throws: a fault, and three in a minute stop the mod
  "misbehave-throw": () => {
    throw new Error("thrown on purpose");
  },
};

game.on("update", () => {
  const { map } = game.state();
  if (map !== null && Object.hasOwn(misdeeds, map))
    misdeeds[map]();
});
