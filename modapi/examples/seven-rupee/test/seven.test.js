// Seven Rupee's tests, run with `longshot-mod test` against the fake game: the content stage's names and files, then the
// grant by the item's id. The fake RomFS is the test's own (names only).

const WORD = "M37444242";   // (the FNV-1a 32 of "local/seven-rupee")
const RUPEE = `Obj_${WORD}_Rupee7`;
const POT = `Obj_${WORD}_LuckyPot`;

export default {
  "the content module names the rupee and the pot by the mod's word": async (game, assert) => {
    await game.start();
    assert.equal(game.content.error, null);
    assert.deepEqual(game.content.names, { Rupee7: RUPEE, LuckyPot: POT });
    assert.ok(game.logs.some((l) => l.text === `content: ${RUPEE}, ${POT} at ${game.content.results[2].name}`));
  },

  "the rupee is a copy of the blue one, worth seven, in the purple frame": async (game, assert) => {
    await game.start();
    const out = game.content.outputs;
    assert.equal(out[`packs/${RUPEE}.txt`], `longshot content pack 1\nname ${RUPEE}\nfrom Obj_Rupee_Blue\n`
      + `component PouchContentRef packs/${RUPEE}/PouchContentRef.json\ncomponent ModelInfoRef packs/${RUPEE}/ModelInfoRef.json\n`);
    assert.deepEqual(out[`packs/${RUPEE}/PouchContentRef.json`].ops, [{ op: "set", path: "BundleActorNum", value: 7 }]);
    const pouch = out["patches/rows-PouchActorInfo.json"].rows;
    assert.deepEqual(pouch, [{ op: "add", key: RUPEE, from: "Obj_Rupee_Blue", set: { BundleActorNum: 7 } }]);
    const actorRows = out["patches/rows-ActorInfo.json"].rows.map((r) => r.key);
    assert.deepEqual(actorRows, [RUPEE, POT]);
  },

  "its name and description are in each language's text archive": async (game, assert) => {
    await game.start();
    const texts = game.content.outputs["patches/texts-USen-0.json"];
    assert.equal(texts.file, "ActorMsg/PouchContent.msbt");
    assert.deepEqual(texts.texts.map((t) => [t.label, t.text]), [
      [`${RUPEE}_Name`, "Seven Rupee"], [`${RUPEE}_Caption`, "A rupee in purple, worth seven."],
      [`${RUPEE}_GetCaption`, "A rupee in purple, worth seven."], [`${RUPEE}_GetMessage`, "You got a seven rupee!"]]);
  },

  "the pot is placed in Kokiri Forest as a child, dropping the rupee": async (game, assert) => {
    await game.start();
    const p = game.content.outputs["patches/place-0.json"];
    assert.equal(p.target, "Banc/KokiriForest/KokiriForest_Child_Dynamic.bcett.byml.zs");
    assert.equal(p.placements.length, 1);
    assert.equal(p.placements[0].hash, game.content.results[2].name);
    assert.deepEqual(p.placements[0].value.Dynamic, { Drop__DropActor: RUPEE });
    assert.deepEqual(p.placements[0].value.Translate, [-77, 117, -4]);
  },

  "a fake RomFS without the pot's pack says the pot would not be added": async (game, assert) => {
    game.romfs.actors = ["Obj_Rupee_Blue"];
    await game.start();
    assert.ok(game.content.problems.some((p) => p.startsWith(`${POT} copies Obj_Pot_A_01`)));
  },

  "the script grants the rupee by its id, once": async (game, assert) => {
    game.enterMap("test-field");
    await game.frames(2);
    assert.deepEqual(game._grants.map((g) => [g.item, g.key, g.state]), [[RUPEE, "welcome", "given"]]);
    assert.ok(game.logs.some((l) => l.text === "a seven rupee is on its way"));
  },

  "the script reads the rupee's name as the game shows it, its own text included": async (game, assert) => {
    game.contentData({ texts: { USen: { "ActorMsg/PouchContent.msbt": { Obj_Rupee_Blue_Name: "Blue Rupee" } } } });
    game.enterMap("test-field");
    await game.frames(3);
    assert.ok(game.logs.some((l) => l.text === "its name in this game: Seven Rupee"));
  },
};
