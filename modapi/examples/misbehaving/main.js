// TEST MOD, NEVER TO BE PUBLISHED. It breaks the API's rules on purpose, so its tests can check that each
// misdeed becomes the fault the docs promise (docs/modding/scripting.md#errors) without taking the test runner down.
// Nothing here is an example to follow.
//
// The test picks a misdeed by putting Link in a map of that name: every update, the mod does what the map's name says.

import { has } from "longshot";
import game, { update, state, flags } from "longshot/game";
import log from "longshot/log";

const misdeeds = {
  // more than 100 log lines in a second: not an error, the rest of the second's lines are dropped and counted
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
  // a number where the API takes a feature's name: ArgumentError
  "misbehave-wrong-type": () => has(42),
  // a name that is no feature of the API: ArgumentError, not false (the list is closed)
  "misbehave-unknown-feature": () => has("player.state.mana"),
  // too few arguments: ArgumentError
  "misbehave-no-argument": () => flags.has(),
  // half of a UTF-16 surrogate pair, which has no UTF-8 form: ArgumentError
  "misbehave-lone-surrogate": () => log.info("half a pair: \uD83D"),
  // an option on() does not have: ArgumentError
  "misbehave-bad-option": () => update.on(() => {}, { once: true }),
  // the API's objects are frozen: a TypeError of the language, thrown in the mod
  "misbehave-assign": () => {
    game.state = () => null;
  },
  // a listener that throws: a fault, and three in a minute stop the mod
  "misbehave-throw": () => {
    throw new Error("thrown on purpose");
  },
};

update.on(() => {
  const { map } = state();
  if (map !== null && Object.hasOwn(misdeeds, map))
    misdeeds[map]();
});
