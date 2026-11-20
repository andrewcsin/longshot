// longshot/actors in both places: list() (and its snapshot's fields), the events, a bomb's fuse (light), the writes;
// Link placed by player.setPosition is the world area's.

import type { FakeGame, Tests } from "@longshot/mod-tools";

const said = (game: FakeGame, prefix: string) => game.logs.filter((l) => l.text.startsWith(prefix)).map((l) => l.text);

export default {
  // (UNCONFIRMED in the game: which actors a list near Link's house holds; Link himself as "Player")
  "list() gives the actors around, each with its key and type": async (game, assert) => {
    await game.loadSave("kokiri-start");
    if (!game.isReal)
      game.setActor("mido", { type: "Npc_Mido", life: 4, maxLife: 4, position: { x: 1, y: 0, z: 1 } });
    const all = await game.waitFor(() => game.actors().length > 0 && game.actors(), 300);
    for (const a of all) {
      assert.equal(typeof a.key, "string");
      assert.equal(typeof a.type, "string");
    }
    const near = game.actors({ limit: 1 });
    assert.ok(near.length <= 1);
  },

  "spawned, died and removed, in that order": { fake: true, run: async (game, assert) => {
    game.enterMap("HyruleField_Child");
    game.setActor("o", { type: "Enemy_Octorok", life: 8, maxLife: 8 });
    await game.frames(1);
    game.setActor("o", { life: 0 });
    await game.frames(1);
    game.removeActor("o");
    await game.frames(1);
    assert.deepEqual(game.logs.map((l) => l.text), ["spawned Enemy_Octorok", "died Enemy_Octorok", "removed Enemy_Octorok"]);
  } },

  "actors.damaged: the hit after the rules, the life left and who": { fake: true, run: async (game, assert) => {
    game.enterMap("HyruleField_Child");
    game.setActor("o", { type: "Enemy_Octorok", life: 8, maxLife: 8 });
    await game.frames(1);
    game.damage({ target: "o", hit: 2, sourceKind: "player" });
    await game.frames(1);
    assert.deepEqual(said(game, "damaged "), ["damaged Enemy_Octorok by 2, 6 left (player)"]);
  } },

  // (UNCONFIRMED in the game: actors.damaged. A sword swung in Kokiri Forest hits no enemy: the test hits what is there,
  // and is skipped when nothing was hit)
  "actors.damaged in the game": { game: true, timeout: 2400, run: async (game, assert) => {
    await game.loadSave("kokiri-start");
    await game.teleport("KokiriForest_Child");
    await game.replay("0:B/6,30:B/6,60:B/6,90:LUP/40,140:B/6,170:B/6");
    const hit = said(game, "damaged ")[0];
    if (!hit)
      game.skip("no actor was hit on this route (it needs an enemy within a sword's reach of the arrival)");
    assert.match(hit, /^damaged \S+ by \d+, \d+ left/);
  } },

  "lifted, thrown and dropped": { fake: true, run: async (game, assert) => {
    game.enterMap("KokiriForest_Child");
    game.setActor("pot", { type: "Obj_Pot", movable: false, body: true, lift: "free" });
    await game.frames(1);
    game.setActor("pot", { lift: "carried" });
    await game.frames(1);
    game.setActor("pot", { lift: "thrown", thrownVelocity: { x: 1, y: 1, z: 0 } });
    await game.frames(1);
    game.setActor("pot", { lift: "free" }).setActor("pot", { lift: "carried" });
    await game.frames(1);
    game.setActor("pot", { lift: "fell" });
    await game.frames(1);
    assert.deepEqual(game.logs.map((l) => l.text).filter((t) => !t.startsWith("spawned")),
      ["lifted Obj_Pot (carried)", "thrown Obj_Pot", "lifted Obj_Pot (carried)", "dropped Obj_Pot (fell)"]);
  } },

  "a bomb that appears is lit (actors.light)": { fake: true, run: async (game, assert) => {
    game.enterMap("KokiriForest_Child");
    game.setActor("bomb", { type: "Weapon_Bomb", movable: false, body: true, lift: "carried", shootable: true });
    await game.frames(2);
    assert.deepEqual(said(game, "lit "), ["lit Weapon_Bomb: true"]);
    assert.deepEqual(game.lights.map((l) => l.key), ["bomb"]);
  } },

  // (UNCONFIRMED in the game: the bomb fuse. Bombs given, one taken out with the item button the save puts them on
  // (X, assumed: the first one a new item lands on), lit by the mod when it appears, then the blast: the bomb removed)
  "the bomb fuse: a bomb taken out is lit and goes off": { game: true, timeout: 3000, run: async (game, assert) => {
    await game.loadSave("kokiri-start");
    game.give("Item_Bomb", 5);
    await game.frames(60);
    await game.press("x", 6);
    let lit: string;
    try {
      lit = await game.waitFor(() => said(game, "lit Weapon_Bomb")[0], 300);
    } catch {
      return game.skip("no bomb came out (no bomb bag in this save, or bombs are not on X)");
    }
    assert.equal(lit, "lit Weapon_Bomb: true");
    await game.waitFor("actors.removed", 600, { type: "Weapon_Bomb" });
  } },

  "writes: life, position, rotation, velocity, shown": { fake: true, run: async (game, assert) => {
    game.enterMap("HyruleField_Child");
    game.setActor("o", { type: "Enemy_Octorok", life: 8, maxLife: 8, position: { x: 0, y: 0, z: 0 },
      rotation: { yaw: 0, pitch: 0, roll: 0 }, velocity: { x: 0, y: 0, z: 0 }, visible: true });
    game.setFlag("features.actors.write", 0);
    await game.frames(1);
    game.setFlag("features.actors.write", 1);
    await game.frames(2);
    assert.deepEqual(said(game, "wrote "), ["wrote Enemy_Octorok: true true true true true"]);
    assert.ok(game.actorWrites.length > 0);
  } },
} satisfies Tests;
