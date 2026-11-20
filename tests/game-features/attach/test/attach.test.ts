// longshot/actors' attaching in both places: the game's own model bind made at the child's update (host/game/attach.c,
// as the action OneShotModelBindSetModelBind makes it), detach, and attached(); and answer(): an Octorok's own tree told
// it is dead (host/game/queries.c, at QueryDeathIsDead's store of its answer).

import type { FakeGame, Tests } from "@longshot/mod-tools";

// (the mod's own flags in the game's list, content.ts: the game has no flag of a name its list lacks)
const ASK = "Mc2887b0a.Ask", DETACH = "Mc2887b0a.Detach", ANSWER = "Mc2887b0a.Answer";
const said = (game: FakeGame, prefix: string) => game.logs.filter((l) => l.text.startsWith(prefix)).map((l) => l.text);

export default {
  "the nearest pot is attached to Link's bone, then detached": { fake: true, run: async (game, assert) => {
    game.enterMap("KokiriForest_Child").setPlayer({ position: { x: 0, y: 0, z: 0 } })
      .setActor("link", { type: "Player", life: 12, maxLife: 12, position: { x: 0, y: 0, z: 0 } })
      .setActor("pot", { type: "Obj_Pot", position: { x: 2, y: 0, z: 0 } });
    await game.frames(2);
    game.setFlag(ASK, 1);
    await game.frames(3);
    assert.deepEqual(said(game, "attach"), ["attach Weapon_R: true", "attached: true"]);
    assert.deepEqual(game.attached.live.map((a) => [a.child, a.parent, a.bone, a.mode, a.state]),
      [["pot", "link", "Weapon_R", "trans", "made"]]);
    game.setFlag(DETACH, 1);
    await game.frames(2);
    assert.deepEqual(said(game, "detach"), ["detach: true"]);
    assert.deepEqual(said(game, "attached"), ["attached: true", "attached: false"]);
    assert.deepEqual(game.attached.ended.map((a) => a.why), ["detached"]);
  } },

  "a pot the game holds is not attached; one that goes ends its attachment": { fake: true, run: async (game, assert) => {
    game.enterMap("KokiriForest_Child").setPlayer({ position: { x: 0, y: 0, z: 0 } })
      .setActor("link", { type: "Player", life: 12, maxLife: 12, position: { x: 0, y: 0, z: 0 } })
      .setActor("pot", { type: "Obj_Pot", position: { x: 2, y: 0, z: 0 } }).holdActor("pot");
    await game.frames(2);
    game.setFlag(ASK, 1);
    await game.frames(2);
    assert.deepEqual(said(game, "attach "), ["attach Weapon_R: false"]);
    game.setActor("pot2", { type: "Obj_Pot", position: { x: 1, y: 0, z: 0 } });
    await game.frames(1);
    game.setFlag(ASK, 2);
    await game.frames(2);
    game.removeActor("pot2");
    await game.frames(2);
    assert.deepEqual(game.attached.ended.map((a) => [a.child, a.why]), [["pot2", "gone"]]);
  } },

  "answer tells the near Octoroks' trees they are dead": { fake: true, run: async (game, assert) => {
    game.enterMap("KokiriForest_Child").setPlayer({ position: { x: 0, y: 0, z: 0 } })
      .setActor("near", { type: "Enemy_Octorok", life: 8, maxLife: 8, position: { x: 3, y: 0, z: 0 } })
      .setActor("far", { type: "Enemy_Octorok", life: 8, maxLife: 8, position: { x: 30, y: 0, z: 0 } });
    await game.frames(2);
    game.setFlag(ANSWER, 1);
    await game.frames(2);
    assert.deepEqual(game.answers("isDead"), { near: true });
    game.setFlag(ANSWER, 0);
    await game.frames(2);
    assert.deepEqual(game.answers("isDead"), {});
  } },

  // (UNCONFIRMED in the game: no game run has attached an actor for a mod yet. The bind is the game's own (f_808b01e0, as
  // its action asks it), made at the pot's update; the bone's name is the game's data, and "Weapon_R" is a guess: a pot
  // that stays where it was means the name is not one of Link's bones (try the flag Mc2887b0a.Bone at 2 and 3). This
  // attaches a pot (spawned 2 m ahead when none is near), moves Link 3 m and checks the pot came with him, then detaches
  // it and moves him back: the pot stays)
  "a pot attached to Link follows him, and stays once detached": { game: true, timeout: 3600, run: async (game, assert) => {
    await game.loadSave("kokiri-start");
    const made = game.waitFor(() => said(game, "attached: true").length > 0, 1200);
    game.setFlag(ASK, 1);
    await made;
    const link = () => game.player()!.position!;
    const pot = () => game.actors({ type: "Obj_Pot" }).find((a) => a.position !== null
      && Math.hypot(a.position.x - link().x, a.position.z - link().z) < 1.5);
    await game.frames(30);
    assert.ok(pot(), "the pot is at Link's bone");
    const from = link();
    await game.setPosition({ x: from.x + 3, y: from.y, z: from.z });
    await game.frames(30);
    assert.ok(pot(), "the pot came with him");
    game.setFlag(DETACH, 1);
    await game.waitFor(() => said(game, "attached: false").length > 0, 300);
    await game.setPosition(from);
    await game.frames(30);
    assert.ok(!pot(), "once detached it stays where it was");
  } },

  // (UNCONFIRMED in the game: no game run has answered a query for a mod yet. QueryDeathIsDead's store is the site; what
  // an Octorok's tree does when told it is dead is its own (its death, then gone, is what the notes expect). This spawns
  // an Octorok 3 m ahead of Link, answers isDead true for it, and waits for it to be removed)
  "an Octorok told it is dead by its own tree goes": { game: true, timeout: 3600, run: async (game, assert) => {
    await game.loadSave("kokiri-start");
    const made = game.waitFor(() => said(game, "octorok: ").length > 0, 1200);
    game.setFlag(ANSWER, 2);
    await made;
    assert.deepEqual(said(game, "octorok: "), ["octorok: true"]);
    await game.waitFor(() => said(game, "removed Enemy_Octorok").length > 0, 1800);
    assert.ok(said(game, "removed Enemy_Octorok").length > 0);
  } },
} satisfies Tests;
