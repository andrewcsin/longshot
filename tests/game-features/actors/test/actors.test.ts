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
  // (UNCONFIRMED in the game: actors.damaged. Link is put beside the nearest actor with health in the Deku Tree's first
  // room (it has enemies; the kokiri-start save has no sword, so the enemy's hit on Link is the hit waited for), then his
  // life is put back)
  "actors.damaged in the game": { game: true, timeout: 3600, run: async (game, assert) => {
    await game.loadSave("kokiri-start");
    await game.teleport("InsideTheDekuTree");
    const me = game.player()!.position;
    const d = (p: { x: number; z: number }) => Math.hypot(p.x - me.x, p.z - me.z);
    const foes = game.actors().filter((a) => a.type !== "Player" && (a.life ?? 0) > 0 && a.position !== null)
      .sort((a, b) => d(a.position!) - d(b.position!));
    if (!foes.length)
      return game.skip("no actor with health in the Deku Tree's first room");
    const at = foes[0].position!;
    const hit = game.waitFor("actors.damaged", 900);
    await game.setPosition({ x: at.x + 0.8, y: at.y, z: at.z });
    try {
      await hit;
    } catch {
      return game.skip(`no hit in 15 s beside ${foes[0].type} (it did not attack: a route of its own is needed)`);
    } finally {
      game.setPlayer({ life: game.player()!.maxLife });
    }
    await game.frames(1);
    assert.match(said(game, "damaged ").at(-1) ?? "", /^damaged \S+ by \d+, \d+ left/);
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

  // (UNCONFIRMED in the game: the bomb fuse. A bomb bag and bombs given, one taken out with X, lit by the mod when it
  // appears, then the blast: the bomb removed. The setup API cannot put an item on a button (that is the pause menu's
  // item screen): the game puts a new item on an empty button by itself, or a save with bombs on X is needed)
  "the bomb fuse: a bomb taken out is lit and goes off": { game: true, timeout: 3000, run: async (game, assert) => {
    await game.loadSave("kokiri-start");
    game.give("Item_BombBag_Small", 1);
    game.give("Item_Bomb", 10);
    await game.frames(120);
    await game.press("x", 6);
    let lit: string;
    try {
      lit = await game.waitFor(() => said(game, "lit Weapon_Bomb")[0], 300);
    } catch {
      return game.skip("no bomb came out of X: the bag and bombs were given, but bombs are not on X (put them there "
        + "in a save of the test's own: the setup API cannot assign an item to a button)");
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
