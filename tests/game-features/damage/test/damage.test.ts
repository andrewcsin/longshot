import type { Tests } from "@longshot/mod-tools";
export default {
  "native damage lowers life, reports death, and the engine removes the corpse": {
    game: true, timeout: 3600,
    run: async (game, assert) => {
      await game.waitFor(() => game.logs.some((e) => e.text.startsWith("native probe PASS")), 3000);
      assert.ok(game.logs.some((e) => e.text.startsWith("native probe nonlethal life")));
      assert.ok(game.logs.some((e) => e.text.startsWith("native probe damaged")));
      assert.ok(game.logs.some((e) => e.text === "native probe died: game event"));
    },
  },
} satisfies Tests;
