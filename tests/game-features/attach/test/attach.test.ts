// longshot/actors' attaching in both places: the game's own model bind made at the child's update (host/game/attach.c,
// as the action OneShotModelBindSetModelBind makes it), detach, and attached(); and answer(): an Octorok's own tree
// given the mod's isDead answer (host/game/queries.c, at QueryDeathIsDead's store of its answer).

import type { FakeGame, Tests } from "@longshot/mod-tools";

// (the mod's own flags in the game's list, content.ts: the game has no flag of a name its list lacks)
const ASK = "Mc2887b0a.Ask", BONE = "Mc2887b0a.Bone", DETACH = "Mc2887b0a.Detach", ANSWER = "Mc2887b0a.Answer",
  FOUND = "Mc2887b0a.Found";
// (main.ts's BONES: the flag Mc2887b0a.Bone's values 1 to 4)
const BONES = ["", "Weapon_R", "Head", "Spine_2", "Root"];
const said = (game: FakeGame, prefix: string) => game.logs.filter((l) => l.text.startsWith(prefix)).map((l) => l.text);

export default {
  "the nearest pot is attached to Link's bone, then detached": { fake: true, run: async (game, assert) => {
    game.enterMap("KokiriForest_Child").setPlayer({ position: { x: 0, y: 0, z: 0 } })
      .setActor("link", { type: "Player", life: 12, maxLife: 12, position: { x: 0, y: 0, z: 0 } })
      .setActor("pot", { type: "Pot", file: "Obj_Pot_A_01", position: { x: 2, y: 0, z: 0 } });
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
      .setActor("pot", { type: "Pot", file: "Obj_Pot_A_01", position: { x: 2, y: 0, z: 0 } }).holdActor("pot");
    await game.frames(2);
    game.setFlag(ASK, 1);
    await game.frames(2);
    assert.deepEqual(said(game, "attach "), ["attach Weapon_R: false"]);
    game.setActor("pot2", { type: "Pot", file: "Obj_Pot_A_01", position: { x: 1, y: 0, z: 0 } });
    await game.frames(1);
    game.setFlag(ASK, 2);
    await game.frames(2);
    game.removeActor("pot2");
    await game.frames(2);
    assert.deepEqual(game.attached.ended.map((a) => [a.child, a.why]), [["pot2", "gone"]]);
  } },

  "answer gives the near Octoroks' trees its isDead answer": { fake: true, run: async (game, assert) => {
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
  // its action asks it), made at the pot's update. The bone's name is the game's data: Link's child model has bones named
  // Weapon_R, Head, Spine_2 and Root, and which one the bind follows is not known without a run, so this tries each in
  // turn: the pot (the nearest within 10 m, or one spawned 2 m ahead) attached to it, Link moved 3 m, the pot at his bone
  // after; the first that holds is the answer, told to the mod (Mc2887b0a.Found: "the pot followed Link's <bone>" in the
  // log). Then it is detached and Link moved again: the pot stays. A failure names what each bone did; the host's
  // "actors.attach of ...: false (...)" and "attached ...: the bone ..." lines say why)
  "a pot attached to Link follows him, and stays once detached": { game: true, timeout: 7200, run: async (game, assert) => {
    await game.loadSave("kokiri-start");
    const asks = () => game.logs.filter((l) => /^attach( |:)/.test(l.text)).map((l) => l.text);
    const key = () => said(game, "pot ").slice(-1).map((l) => l.slice(4))[0] ?? "";
    const link = () => game.player()!.position!;
    const apart = () => {   // (the pot's distance from Link on the ground, or null when it is not listed)
      const [p] = key() ? game.actors({ key: key() }) : [];
      return p?.position ? Math.hypot(p.position.x - link().x, p.position.z - link().z) : null;
    };
    const tried: string[] = [];
    let bone = 0;
    for (let i = 1; i < BONES.length && !bone; i++) {
      const n = asks().length;
      game.setFlag(BONE, i);
      game.setFlag(ASK, i);
      await game.waitFor(() => asks().length > n, 1200);
      const line = asks()[asks().length - 1];
      if (!line.endsWith(": true")) {
        tried.push(line);
        if (line.startsWith("attach:"))
          break;   // (no pot, or no Link: no bone would do)
        continue;
      }
      await game.frames(30);
      const at = apart();
      const from = link();
      await game.setPosition({ x: from.x + 3, y: from.y, z: from.z });
      await game.frames(30);
      const after = apart();
      if (at !== null && at < 1.5 && after !== null && after < 1.5)
        bone = i;
      else
        tried.push(`${BONES[i]}: the pot ${at?.toFixed(1) ?? "-"} m from Link, ${after?.toFixed(1) ?? "-"} m after he moved`);
      await game.setPosition(from);
      await game.frames(10);
    }
    assert.ok(bone, `no bone of Link's took the pot along: ${tried.join("; ")}`);
    game.setFlag(FOUND, bone);
    game.setFlag(DETACH, 1);
    await game.waitFor(() => said(game, "attached: false").length > 0, 300);
    const from = link();
    await game.setPosition({ x: from.x + 3, y: from.y, z: from.z });
    await game.frames(30);
    const left = apart();
    assert.ok(left === null || left >= 1.5, `once detached it stays where it was (${left?.toFixed(1)} m from Link)`);
  } },

  // (What an answer does, and all it does: the query's output, in the trees that ask it. The first game run, on
  // 2026-11-20, showed the site reached and the mod's answer taken in place of the game's for the Octorok, and the
  // Octorok fighting on: its tree asks QueryDeathIsDead but does not die of a true by itself. So this checks the hook,
  // not what the enemy does: an Octorok spawned 3 m ahead of Link, the mod's hook answering isDead true for it, and the
  // host telling the mod (in its log) that the game's trees asked it of an answered actor and took an answer not the
  // game's. A failure says how far it got; the host's "mods: answers: isDead" lines say more)
  "an Octorok's own tree takes the mod's isDead answer": { game: true, timeout: 3600, run: async (game, assert) => {
    await game.loadSave("kokiri-start");
    const made = game.waitFor(() => said(game, "octorok: ").length > 0, 1200);
    game.setFlag(ANSWER, 2);
    await made;
    assert.deepEqual(said(game, "octorok: "), ["octorok: true"]);
    const took = () => said(game, "answers: isDead: ")
      .map((l) => Number(/took an answer not the game's (\d+) times/.exec(l)?.[1] ?? 0)).find((n) => n > 0);
    const seen = await game.waitFor(took, 1800).then(() => true, () => false);
    const hooked = said(game, "answered isDead true").length > 0;
    assert.ok(seen, `no tree took the answer in 30 s: ${hooked ? "the hook answered true for it" : "the hook never "
      + "answered true (it was not within 4 m of Link, or not asked)"}; ${said(game, "answers: isDead: ").slice(-1)[0]
      ?? "the host told the mod nothing (no tree asked it of an answered actor)"}`);
    assert.ok(hooked, "the hook answered true for the Octorok");
  } },
} satisfies Tests;
