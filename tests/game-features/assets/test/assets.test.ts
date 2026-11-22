// The mod's assets: a skin (the copied cucco's model with the mod's PNG as its body texture) and an animation file put
// first in its AnimationResources (assets/modding/docs/assets.md). The fake game checks the content stage's files; the game, what
// its copy of the cucco names.

import type { FakeGame, Tests } from "@longshot/mod-tools";

const WORD = "Mb76e235e";   // (the FNV-1a 32 of "features/assets")
const RED = `Animal_${WORD}_Red`;
const said = (game: FakeGame, prefix: string) => game.logs.filter((l) => l.text.startsWith(prefix)).map((l) => l.text);

export default {
  // UNCONFIRMED in the game: that the copy names the skin's model and the mod's clip first; and, for a look at the screen
  // (not checked here), that it shows the red body and puffs (docs/dev/reference/assets.md, what a game run has to confirm)
  "the cucco's copy names the skin's model and the mod's clip": { game: true, run: async (game, assert) => {
    await game.loadSave("kokiri-start");
    assert.equal(await game.waitFor(() => said(game, "model")[0], 300), `model: ${WORD}_Red`);
    const anims = await game.waitFor(() => said(game, "anims")[0], 300);
    assert.ok(anims.startsWith(`anims: ${WORD}_Red_A0,`), anims);
  } },

  "the content stage makes the skin's and the animation's files": { fake: true, run: async (game, assert) => {
    await game.start();
    const c = game.content!;
    assert.equal(c.error, null);
    assert.equal(c.names.Red, RED);
    assert.deepEqual(c.outputs[`skins/${RED}/0.png`], { from: "skins/red.png" });
    assert.deepEqual(c.outputs[`romfs/Model/${WORD}_Red_A0.anim.bfres.zs`], { from: "zs:anims/puff.anim.bfres" });
    assert.ok(String(c.outputs[`packs/${RED}.txt`]).includes(`skin-model ${WORD}_Red\n`));
  } },
} satisfies Tests;
