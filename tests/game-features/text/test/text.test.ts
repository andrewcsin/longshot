// The texts: textShown's filter (the fake game shows a text with showText; in the game, Link talks to someone), and
// content.read's actorName and text (the fake game's data is the test's: contentData).

import type { FakeGame, Tests } from "@longshot/mod-tools";

const said = (game: FakeGame, prefix: string) => game.logs.filter((l) => l.text.startsWith(prefix)).map((l) => l.text);
const DATA = { texts: { USen: { "ActorMsg/Enemy.msbt": { Enemy_Octorok_Name: "Octorok" } } }, language: "en-US" };

export default {
  "textShown's filter sees the draft and changes what is shown": { fake: true, run: async (game, assert) => {
    game.allowTextShown();
    game.contentData(DATA);
    await game.loadSave("kokiri-start");
    game.showText("Hey! Listen!");
    await game.frames(2);
    assert.deepEqual(said(game, "text shown: "), ["text shown: Hey! Listen!"]);
    assert.equal(game.texts[0].shown, "Hey! Listen! (seen)");
  } },

  "without textShown in the build the mod says so": { fake: true, run: async (game, assert) => {
    game.contentData(DATA);
    await game.start();
    assert.deepEqual(said(game, "textShown"), ["textShown: not in this build"]);
  } },

  // (UNCONFIRMED in the game: textShown. Link walks out of his house's door and talks at what is in front of him; the
  // filter must fire and see the draft. Not in this build yet: has("game.textShown") is false)
  "textShown in the game: a text Link is shown passes the filter": { game: true, timeout: 3600, run: async (game, assert) => {
    if (!game.hasFeature("game.textShown"))
      return game.skip("has(\"game.textShown\") is false: the game's point where a message box takes its text is not built");
    await game.loadSave("kokiri-start");
    const seen = game.waitFor("game.textShown", 1500);
    await game.replay("0:LDOWN/90,100:A/6,130:A/6,160:A/6,190:A/6");
    const draft = await seen;
    assert.equal(typeof draft.text, "string");
    await game.waitFor(() => said(game, "text shown: ").length > 0, 60);
  } },

  // (UNCONFIRMED in the game: the actor names' file and the language)
  "read.actorName and read.text give the game's texts": async (game, assert) => {
    if (!game.isReal)
      game.contentData(DATA);
    await game.loadSave("kokiri-start");
    const name = await game.waitFor(() => said(game, "actorName")[0], 300);
    assert.match(name, /^actorName: \S/);
    const text = await game.waitFor(() => said(game, "read.text")[0], 300);
    assert.match(text, /^read\.text: /);
    if (!game.isReal)
      assert.deepEqual([name, text], ["actorName: Octorok", "read.text: Octorok"]);
  },
} satisfies Tests;
