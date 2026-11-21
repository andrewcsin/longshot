// longshot/rules: damageTaken and damageDealt (the fake game deals the hits: game.damage), actorLife (the maximum life
// at set-up: the fake game's spawnMaxLife; in the game, the actors near a destination read), rewards, remove.

import type { FakeGame, Tests } from "@longshot/mod-tools";

const said = (game: FakeGame, prefix: string) => game.logs.filter((l) => l.text.startsWith(prefix)).map((l) => l.text);

export default {
  "the rules are added at the start": async (game, assert) => {
    await game.loadSave("kokiri-start");
    await game.frames(1);
    // (with features/placements on too, it leaves rewards to that mod and says so first: tests/game-features runs both)
    assert.deepEqual(said(game, "rules: ").filter((t) => !t.startsWith("rules: rewards left to another mod")), ["rules: added"]);
    assert.deepEqual(game.faults, []);
  },

  "damageTaken halves Link's hits, damageDealt doubles his": { fake: true, run: async (game, assert) => {
    game.enterMap("HyruleField_Child").setPlayer({ life: 12, maxLife: 12 });
    game.setActor("o", { type: "Enemy_Octorok", life: 80, maxLife: 80 });
    await game.frames(1);
    assert.deepEqual(game.damage({ hit: 4 }), { life: 10, hit: 2 });
    assert.equal(game.damage({ target: "o", hit: 3, sourceKind: "player" }).hit, 6);
    assert.equal(game.damage({ target: "o", hit: 3, sourceKind: "other" }).hit, 3);
  } },

  "remove() takes a rule out from the next frame": { fake: true, run: async (game, assert) => {
    game.enterMap("HyruleField_Child");
    game.setActor("o", { type: "Enemy_Octorok", life: 80, maxLife: 80 });
    game.setFlag("features.rules.remove", 0);
    await game.frames(1);
    const before = game.rules.length;
    game.setFlag("features.rules.remove", 1);
    await game.frames(2);
    assert.deepEqual(said(game, "rules: dealt"), ["rules: dealt removed true"]);
    assert.equal(game.rules.length, before - 1);
    assert.equal(game.damage({ target: "o", hit: 3, sourceKind: "player" }).hit, 3);
  } },

  "actorLife: an actor set up gets at least the rule's maximum": { fake: true, run: async (game, assert) => {
    await game.frames(1);
    assert.equal(game.spawnMaxLife("Enemy_Octorok", 8), 50);
    assert.equal(game.spawnMaxLife("Enemy_BigOcto", 64), 64);
  } },

  // (UNCONFIRMED in the game: rules.actorLife. Lost Woods' actors with health are set up after the rule reached the
  // game, so each has 50 or more; skipped when none there has health)
  // (UNCONFIRMED in the game: rules.actorLife. The rule is added at the mod's start, before the save loads, so every actor
  // the Deku Tree's first room sets up has 50 or more)
  "actorLife in the game: the actors set up after the rule have 50 or more": { game: true, timeout: 3000, run: async (game, assert) => {
    await game.loadSave("kokiri-start");
    await game.teleport("InsideTheDekuTree");
    const big = game.actors().filter((a) => a.type !== "Player" && a.maxLife !== null);
    if (!big.length)
      return game.skip("no actor with health in the Deku Tree's first room");
    for (const a of big)
      assert.ok(a.maxLife! >= 50, `${a.type} ${a.maxLife}`);
  } },

  "rewards: a placement's drop is the reward for its location": { fake: true, run: async (game, assert) => {
    await game.frames(1);
    assert.equal(game.dropFor("KokiriForest/00a1b2c3d4e5f607", "Item_Rupee"), "Item_Bomb");
    assert.equal(game.dropFor("KokiriForest/0123456789abcdef", "Item_Rupee"), "Item_Rupee");
  } },
} satisfies Tests;
