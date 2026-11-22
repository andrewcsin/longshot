// longshot/actors' spawning in both places: the game's own create from Link's update (host/game/spawn.c, taken from
// co-op's #68), the key the Promise settles with, remove(), and what the game takes away itself.

import type { FakeGame, Tests } from "@longshot/mod-tools";

// (the mod's own flags in the game's list, content.ts: the game has no flag of a name its list lacks)
const ASK = "Ma405dbba.Ask", TYPE = "Ma405dbba.Type", REMOVE = "Ma405dbba.Remove";
const said = (game: FakeGame, prefix: string) => game.logs.filter((l) => l.text.startsWith(prefix)).map((l) => l.text);

export default {
  "spawn makes an actor at the place, settles with its key, and remove takes it away": { fake: true, run: async (game, assert) => {
    game.enterMap("KokiriForest_Child").setPlayer({ position: { x: 1, y: 0, z: 2 } });
    game.setFlag(ASK, 1);
    await game.frames(3);
    assert.deepEqual(said(game, "spawn"), ["spawn Enemy_Octorok: made"]);
    assert.deepEqual(game.spawned.live[0].position, { x: 1, y: 0, z: 6 });
    game.setFlag(REMOVE, 1);
    await game.frames(2);
    assert.deepEqual(said(game, "remove"), ["remove: true", "removed Enemy_Octorok"]);
  } },

  "a type the game has none of settles with null; a map change takes what was spawned": { fake: true, run: async (game, assert) => {
    game.enterMap("KokiriForest_Child").refuseSpawn("Enemy_NoSuchActor");
    game.setFlag(TYPE, 3).setFlag(ASK, 1);
    await game.frames(3);
    assert.deepEqual(said(game, "spawn "), ["spawn Enemy_NoSuchActor: null"]);
    game.setFlag(TYPE, 2).setFlag(ASK, 2);
    await game.frames(3);
    assert.deepEqual(game.actors({ file: "Obj_Pot_A_01" }).map((a) => a.file), ["Obj_Pot_A_01"]);
    game.enterMap("LostWood_Child");
    await game.frames(1);
    assert.deepEqual(game.spawned.ended.map((s) => s.why), ["refused", "closed"]);
  } },

  // (UNCONFIRMED in the game: no game run has spawned an actor for a mod yet. #68 made its bodies with these calls in
  // two-game runs; this asks an Octorok of the game 4 m ahead of Link in Kokiri Forest, then a type it has no actor file
  // for, then takes the Octorok away, and checks the actor list each time)
  "an Octorok spawned in Kokiri Forest, listed, removed; a type the game lacks settles with null": { game: true, timeout: 3600,
    run: async (game, assert) => {
      await game.loadSave("kokiri-start");
      const made = game.waitFor(() => said(game, "spawn Enemy_Octorok").length > 0, 1200);
      game.setFlag(TYPE, 1).setFlag(ASK, 1);
      await made;
      assert.deepEqual(said(game, "spawn Enemy_Octorok"), ["spawn Enemy_Octorok: made"]);
      const me = game.player()!.position!;
      const near = game.actors({ file: "Enemy_Octorok" }).filter((a) => a.position !== null
        && Math.hypot(a.position.x - me.x, a.position.z - (me.z + 4)) < 1.5);
      assert.ok(near.length >= 1, "the Octorok stands where it was asked for");
      const gone = game.waitFor(() => said(game, "removed Enemy_Octorok").length > 0, 600);
      game.setFlag(REMOVE, 1);
      await gone;
      const none = game.waitFor(() => said(game, "spawn Enemy_NoSuchActor").length > 0, 1500);
      game.setFlag(TYPE, 3).setFlag(ASK, 2);
      await none;
      assert.deepEqual(said(game, "spawn Enemy_NoSuchActor"), ["spawn Enemy_NoSuchActor: null"]);
    } },
} satisfies Tests;
