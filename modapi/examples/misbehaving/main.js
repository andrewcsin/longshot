// TEST MOD, NEVER TO BE PUBLISHED. It breaks the API's rules on purpose, so its tests can check that each
// misdeed becomes the fault the docs promise (docs/modding/scripting.md#errors) without taking the test runner down.
// Nothing here is an example to follow. Plain JavaScript on purpose, unlike the other examples: TypeScript would mark
// its wrong-typed calls, which are the point (README.md).
//
// The test picks a misdeed by putting Link in a map of that name: every update, the mod does what the map's name says.

import { has } from "longshot";
import game, { update, state, flags } from "longshot/game";
import player from "longshot/player";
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
  // a name that is no feature of this API (a newer API's, or a typo TypeScript would catch): false, not an error, so a
  // mod for a newer API runs on an older game and asks
  "misbehave-unknown-feature": () => log.info("mana:", has("player.state.mana")),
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
  // a flag on the deny list (Link's age): WriteRefusedError (reason "deny"), and the flag untouched
  "misbehave-write-denied": () => flags.set("Sequence_IsChildhood", 0),
  // more life than Link's heart containers: ArgumentError (refused, not clamped), and the rupees given beside it are
  // not written either (all or nothing)
  "misbehave-write-too-much": () => player.set({ rupees: 1, life: (player.state()?.maxLife ?? 0) + 4 }),
  // a field PlayerChanges does not have: ArgumentError
  "misbehave-write-no-field": () => player.set(/** @type {any} */ ({ mana: 1 })),
  // a flag of a kind no mod writes (the test makes it an enum): WriteRefusedError (reason "kind")
  "misbehave-write-enum": () => flags.set("example.option", 1),
  // a counter past its 32 bits: ArgumentError
  "misbehave-write-overflow": () => flags.set("example.counter", 2 ** 31),
  // a write outside play (the test pauses the game in this map): no error, the call says false and writes nothing
  "misbehave-write-paused": () => log.info(`write while paused: ${flags.set("example.switch", 1)}`),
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
