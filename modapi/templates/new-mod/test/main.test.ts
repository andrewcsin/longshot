// {{title}}'s tests: `longshot-mod test` runs them against the fake game (no game needed), and `longshot-mod test
// --game` in the real one. Map names are made up: tests hold no game data.

import type { FakeGame, Tests } from "@longshot/mod-tools";

const hearts = (game: FakeGame): string[] => game.logs.filter((l) => l.text.startsWith("hearts:")).map((l) => l.text);

export default {
  "says nothing on the title screen": async (game, assert) => {
    await game.frames(5);
    assert.deepEqual(hearts(game), []);
  },

  "logs the hearts once, then when they change": async (game, assert) => {
    game.enterMap("test-field").setPlayer({ life: 12, maxLife: 12 });
    await game.frames(3);
    game.setPlayer({ life: 10 });
    await game.frames(3);
    assert.deepEqual(hearts(game), ["hearts: 3 / 3", "hearts: 2.5 / 3"]);
  },
} satisfies Tests;
