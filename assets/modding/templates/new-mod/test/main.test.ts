// {{title}}'s tests: `longshot mod test --game` runs them in the game (its test mode: your newest save, no window), and
// `longshot-mod test` against the fake game (Node, no game run). Map names are made up: tests hold no game data.

import type { FakeGame, Tests } from "@longshot/mod-tools";

const hearts = (game: FakeGame): string[] => game.logs.filter((l) => l.text.startsWith("hearts:")).map((l) => l.text);

export default {
  // in both places: Link in play (made up in the fake game), then the mod's line of his hearts
  "logs Link's hearts once he is in play": async (game, assert) => {
    if (!game.isReal)
      game.enterMap("test-field").setPlayer({ life: 12, maxLife: 12 });
    await game.waitFor(() => hearts(game).length > 0, 600);
    assert.match(hearts(game)[0], /^hearts: [0-9.]+ \/ [0-9.]+$/);
  },

  // the fake game only: it sets Link's life to what the test wants
  "logs the hearts again when they change": { fake: true, run: async (game, assert) => {
    game.enterMap("test-field").setPlayer({ life: 12, maxLife: 12 });
    await game.frames(3);
    game.setPlayer({ life: 10 });
    await game.frames(3);
    assert.deepEqual(hearts(game), ["hearts: 3 / 3", "hearts: 2.5 / 3"]);
  } },
} satisfies Tests;
