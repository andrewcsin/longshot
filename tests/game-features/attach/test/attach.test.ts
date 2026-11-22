// longshot/actors' attaching in both places: the game's own model bind made at the child's update (host/game/attach.c,
// as the action OneShotModelBindSetModelBind makes it), detach, and attached(); and answer(): an Octorok's own tree
// given the mod's isDead answer (host/game/queries.c, at QueryDeathIsDead's store of its answer).

import type { FakeGame, Tests } from "@longshot/mod-tools";

// (the mod's own flags in the game's list, content.ts: the game has no flag of a name its list lacks)
const ASK = "Mc2887b0a.Ask", BONE = "Mc2887b0a.Bone", DETACH = "Mc2887b0a.Detach", ANSWER = "Mc2887b0a.Answer",
  FOUND = "Mc2887b0a.Found", CHILD = "Mc2887b0a.Child";
// (main.ts's BONES: the flag Mc2887b0a.Bone's values 1 to 4; its CHILDREN's files: Mc2887b0a.Child's 1 and 2)
const BONES = ["", "Weapon_R", "Head", "Spine_2", "Root"];
const CHILDREN = ["", "Weapon_DekuStick", "Obj_Pot_A_01"];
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

  "each child bound as its row says: the Deku stick at the bone, the pot clear of it": { fake: true, run: async (game, assert) => {
    game.enterMap("KokiriForest_Child").setPlayer({ position: { x: 0, y: 0, z: 0 } })
      .setActor("link", { type: "Player", life: 12, maxLife: 12, position: { x: 0, y: 0, z: 0 } })
      .setActor("stick", { type: "Weapon_DekuStick", file: "Weapon_DekuStick", position: { x: 1, y: 0, z: 0 } })
      .setActor("pot", { type: "Pot", file: "Obj_Pot_A_01", position: { x: 2, y: 0, z: 0 } });
    await game.frames(2);
    game.setFlag(CHILD, 1);
    game.setFlag(BONE, 2);
    game.setFlag(ASK, 1);
    await game.frames(3);
    game.setFlag(CHILD, 2);
    game.setFlag(ASK, 2);
    await game.frames(3);
    assert.deepEqual(game.attached.live.map((a) => [a.child, a.bone, a.mode, a.offset.y]),
      [["stick", "Head", "rotTrans", 0], ["pot", "Head", "trans", 0.6]]);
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

  // (The bind is the game's own (f_808b01e0, as its action asks it), made at the child's update: the first game run that
  // made one, 2026-11-20, logged "attached Pot to Player's Weapon_R: the game's bind made", and then the pot died at once
  // (1,000,000,000 damage, not Link's: a green rupee dropped, the game removed it): the bind put the breakable pot into
  // Link's hand, inside his body. So this binds two children, each tried on each bone in turn (Link's child model has
  // bones named Weapon_R, Head, Spine_2 and Root; which one a bind follows is not known without a run): a Deku stick
  // (Weapon_DekuStick, the equipment actor the game binds in his hand itself, which does not break) at the bone, and a
  // pot 0.6 m from it (in the bone's own axes), clear of his body. Each is found within 10 m or spawned 1 m ahead,
  // attached, Link moved 3 m, and the child at his bone after; the first bone that holds is told to the mod
  // (Mc2887b0a.Found: "the <file> followed Link's <bone>" in the log), then it is detached and Link moved again: it stays.
  // It passes when one child held and every one that held stayed. A failure names what each child did on each bone
  // (how far from Link, how high above his feet, or that it died); the host's "actors.attach of ...: false (...)",
  // "attached ...: the bone ..." and "an attachment ended (...)" lines say why)
  "a child attached to Link follows his bone, and stays once detached": { game: true, timeout: 14400, run: async (game, assert) => {
    await game.loadSave("kokiri-start");
    const asks = () => game.logs.filter((l) => /^attach( |:)/.test(l.text)).map((l) => l.text);
    const key = () => said(game, "child ").slice(-1).map((l) => l.split(" ")[1])[0] ?? "";
    const link = () => game.player()!.position!;
    const where = () => {   // (the child's place, or null when it is not listed)
      const [p] = key() ? game.actors({ key: key() }) : [];
      return p?.position ?? null;
    };
    const apart = () => {   // (its distance from Link on the ground)
      const p = where();
      return p ? Math.hypot(p.x - link().x, p.z - link().z) : null;
    };
    const m = (v: number | null) => v?.toFixed(1) ?? "-";
    const tried: string[] = [], held: string[] = [], moved: string[] = [];
    let ask = 0;
    for (let k = 1; k < CHILDREN.length; k++) {
      const file = CHILDREN[k];
      game.setFlag(CHILD, k);
      await game.frames(2);
      let bone = 0;
      for (let i = 1; i < BONES.length && !bone; i++) {
        const n = asks().length, deaths = said(game, `died ${file}`).length;
        game.setFlag(BONE, i);
        game.setFlag(ASK, ++ask);
        await game.waitFor(() => asks().length > n, 1200);
        const line = asks()[asks().length - 1];
        if (!line.endsWith(": true")) {
          tried.push(`${file}: ${line}`);
          if (line.startsWith("attach:"))
            break;   // (none found nor made, or no Link: no bone would do)
          continue;
        }
        await game.frames(30);
        const at = apart(), up = where() && where()!.y - link().y;
        const from = link();
        await game.setPosition({ x: from.x + 3, y: from.y, z: from.z });
        await game.frames(30);
        const after = apart();
        const died = said(game, `died ${file}`).length > deaths;
        if (!died && at !== null && at < 1.5 && after !== null && after < 1.5)
          bone = i;
        else
          tried.push(`${file} on ${BONES[i]}: ${died ? "it died" : `${m(at)} m from Link and ${m(up)} m above his feet, `
            + `${m(after)} m after he moved`}`);
        await game.setPosition(from);
        await game.frames(10);
      }
      if (!bone)
        continue;
      held.push(`${file} on ${BONES[bone]}`);
      game.setFlag(FOUND, 10 * k + bone);
      const ends = said(game, "attached: false").length;
      game.setFlag(DETACH, k);
      await game.waitFor(() => said(game, "attached: false").length > ends, 300);
      const from = link();
      await game.setPosition({ x: from.x + 3, y: from.y, z: from.z });
      await game.frames(30);
      const left = apart();
      if (left !== null && left < 1.5)
        moved.push(`${file}: ${m(left)} m from Link once detached`);
      await game.setPosition(from);
      await game.frames(10);
    }
    assert.ok(held.length, `no bone of Link's took a child along: ${tried.join("; ")}`);
    assert.deepEqual(moved, [], `once detached it stays where it was (held: ${held.join(", ")}; tried: ${tried.join("; ")})`);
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
