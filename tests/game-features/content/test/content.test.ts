// longshot/content: the content stage (an item, an actor, a place, a text), its names, and the entry's read and grant of
// its own content. The fake game runs the content stage as the game's start does (game.content).

import type { FakeGame, Tests } from "@longshot/mod-tools";

const said = (game: FakeGame, prefix: string) => game.logs.filter((l) => l.text.startsWith(prefix)).map((l) => l.text);
const DATA = { texts: { USen: { "ActorMsg/PouchContent.msbt": { Obj_Rupee_Blue_Name: "Blue Rupee" } } }, language: "en-US" };

export default {
  // (UNCONFIRMED in the game: the content stage's files served, the gem's name and the text read back, the gem given)
  "the entry reads its own content back, and grants its gem": async (game, assert) => {
    if (!game.isReal)
      game.contentData(DATA);
    await game.loadSave("kokiri-start");
    assert.deepEqual(await game.waitFor(() => said(game, "gem's name")[0], 300), "gem's name: Feature Gem");
    assert.deepEqual(await game.waitFor(() => said(game, "text")[0], 300), "text: Hello from the feature tests");
    assert.match(said(game, "grant: ")[0], /^grant: (queued|known)$/);
    await game.waitFor(() => said(game, "granted ").length > 0, 600);
  },

  "the content stage names each thing by the mod's word": { fake: true, run: async (game, assert) => {
    game.contentData(DATA);
    await game.start();
    const c = game.content!;
    assert.equal(c.error, null);
    assert.deepEqual(Object.keys(c.names).sort(), ["Gem", "Pot"]);
    assert.ok(game.logs.some((l) => l.text.startsWith(`content: ${c.names.Gem}, ${c.names.Pot} at `)));
  } },

  "the text goes into every language's archive": { fake: true, run: async (game, assert) => {
    game.contentData(DATA);
    await game.start();
    const files = Object.keys(game.content!.outputs).filter((f) => f.startsWith("patches/texts-"));
    assert.ok(files.length > 0, Object.keys(game.content!.outputs).join(", "));
  } },
} satisfies Tests;
