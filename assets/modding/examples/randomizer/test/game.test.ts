// The mod in the fake game: the game's checks read from its maps (made-up placements: ids and drops invented for the
// test, none from the game), bound to OoTR's locations, the seed made by the worker, the rewards set, the starting
// items granted to a new playthrough, the spoiler log kept (not in a race), and the checks logged by OoTR's names.

import type { FakeGame, Tests } from "@longshot/mod-tools";
import { ITEM_ACTORS } from "../src/game/names.js";

const SWORD = "0000000000000a01", BLUE1 = "0000000000000a02", BLUE2 = "0000000000000a03", GREEN = "0000000000000a04",
  HEART = "0000000000000a05";
const chest = (id: string, drop: string) => ({ id, actor: "Obj_TreasureBox", params: { Drop__DropActor: drop } });
// (Kokiri Forest's six chests in OoTR: the Kokiri Sword's, Mido's four, the storms grotto's; this game is given five:
//  the grotto's red rupee is missing, so it does not bind)
const KF = [chest(SWORD, "Weapon_Sword_Kokiri"), chest(BLUE1, "Obj_Rupee_Blue"), chest(BLUE2, "Obj_Rupee_Blue"),
  chest(GREEN, "Obj_Rupee_Green"), chest(HEART, "Obj_Heart")];

// (two made-up Gossip Stones in Kokiri Forest, their labels invented for the test)
const STONES = [{ id: "0000000000000b01", actor: "Obj_GossipStone_A_01", name: "TEST_STONE_A", position: [10, 0, 0] },
  { id: "0000000000000b02", actor: "Obj_GossipStone_A_01", name: "TEST_STONE_B", position: [-10, 0, 0] }];

async function seeded(game: FakeGame, settings: Record<string, string | number | boolean> = {}): Promise<void> {
  game.contentData({ placements: { KokiriForest_Child: [...KF, ...STONES], KokiriForest_Adult: KF.slice(1) } });
  game.setSetting("seed", "fake game seed");
  for (const [k, v] of Object.entries(settings)) game.setSetting(k, v);
  await game.start();
  try {
    await game.waitFor(() => game.logs.some((l) => l.text.startsWith("seed ") || l.level === "error"), 3000);
  } catch (e) {
    throw new Error(`${(e as Error).message}; the log: ${game.logs.slice(-8).map((l) => l.level + " " + l.text.slice(0, 200)).join(" | ")}; faults: ${JSON.stringify(game.faults)}`);
  }
}

export default {
  "no seed text: nothing is changed, no claim is taken": { fake: true, run: async (game, assert) => {
    await game.start();
    await game.frames(5);
    assert.deepEqual(game.rewards, {});   // (the fake game's view of the rules: the game has none to read)
    assert.equal(game.claims["items.rewards"], undefined);
  } },

  "the game's chests are bound to OoTR's by map and kind, and get the seed's items": { fake: true, run: async (game, assert) => {
    await seeded(game);
    assert.deepEqual(game.logs.filter((l) => l.level === "error"), []);
    assert.ok(game.logs.some((l) => /^bound 5 of \d+ OoTR drop locations .*\(1 groups\)$/.test(l.text)), "five bound, Mido's blue two together");
    assert.equal(game.claims["items.rewards"], "local/randomizer");
    const ids = Object.keys(game.rewards).sort();
    assert.ok(ids.length >= 1 && ids.every((id) => [SWORD, BLUE1, BLUE2, GREEN, HEART].includes(id)), JSON.stringify(game.rewards));
    // what the sword's chest drops now is the seed's item there (the spoiler names it, kept a part a frame)
    await game.waitFor(() => game.logs.some((l) => l.text.startsWith("spoiler log kept")), 600);
    const spoiler = JSON.parse(spoilerOf(game)) as { locations: Record<string, string> };
    const item = spoiler.locations["KF Kokiri Sword Chest"];
    assert.ok(item, "the spoiler names the sword chest's item");
    // (S9 Tournament shuffles the Kokiri Sword: the chest drops the seed's item, as the game's actor of it)
    const actor = ITEM_ACTORS[item.replace(/ \(\d+ rupees\)$/, "")]?.[0];
    if (actor) assert.equal(game.dropFor(SWORD, "Weapon_Sword_Kokiri"), actor, `${item} as ${actor}`);
  } },

  "a race seed keeps no spoiler log": { fake: true, run: async (game, assert) => {
    await seeded(game, { race: true });
    assert.ok(game.logs.some((l) => l.text.startsWith("seed ")));
    const g = (game.storedData("global") ?? {}) as Record<string, unknown>;
    assert.equal(Object.keys(g).filter((k) => k.startsWith("spoiler/")).length, 0);
  } },

  "a new playthrough gets the preset's starting items once": { fake: true, run: async (game, assert) => {
    await seeded(game);                                   // (S9 Tournament: an ocarina and a Deku shield, and Zelda's letter)
    game.loadSlot(0);
    game.enterMap("KokiriForest_Child");
    await game.frames(10);
    const items = game.grants.map((g) => g.item);
    assert.ok(items.includes("Item_Ocarina_Fairy") && items.includes("Weapon_Shield_Deku"), JSON.stringify(items));
    const n = game.grants.length;
    game.loadSlot(0);
    await game.frames(10);
    assert.equal(game.grants.length, n, "not granted again");
  } },

  "songs are an event's give, the world's state is set, the stones get the seed's hints": { fake: true, run: async (game, assert) => {
    // (S9 Tournament with songs among the song locations, the Door of Time open and the forest's exit open)
    for (const [f, v] of [["Market_Child_TimeTempleDoor_Opened", 0], ["KokiriForest_Npc_Kokiri_007_Child_Blocker_00", 1],
      ["KokiriForest_Npc_Kokiri_007_Child_Blocker", 1]] as const)
      game.setFlag(f, v, { kind: "bool" });
    await seeded(game, { songs: 2, door: 1, forest: 2 });
    await game.waitFor(() => game.logs.some((l) => l.text.startsWith("gossip stones: ")), 600);
    // a song's teacher gives the seed's item for that song location: some song gives something else, or the same song
    const songs = Object.values(ITEM_ACTORS).flat().filter((a) => a.startsWith("Item_Melody_"));
    assert.ok(songs.some((a) => game.giftFor(a) !== a), "a song's give is changed");
    game.loadSlot(0);
    game.enterMap("KokiriForest_Child");
    await game.frames(10);
    assert.equal(game.flag("Market_Child_TimeTempleDoor_Opened"), 1, "the Door of Time is open");
    assert.equal(game.flag("KokiriForest_Npc_Kokiri_007_Child_Blocker_00"), 0, "the forest's exit is open");
    // the stones' texts kept for the content module, by their labels
    const kept = JSON.parse(String(game.setting("stone_texts"))) as Record<string, string>;
    assert.deepEqual(Object.keys(kept).sort(), ["TEST_STONE_A", "TEST_STONE_B"]);
    assert.ok(Object.values(kept).every((t) => t.length > 0));
  } },

  "a check is logged by its OoTR name and the item placed there": { fake: true, run: async (game, assert) => {
    await seeded(game);
    game.enterMap("KokiriForest_Child");
    await game.frames(2);
    game.checkPlace(SWORD);
    await game.frames(2);
    assert.ok(game.logs.some((l) => l.text.startsWith("check: KF Kokiri Sword Chest: ")), game.logs.map((l) => l.text).join("\n"));
  } },

  // (UNCONFIRMED in the game: the whole mod. With a seed typed in the Mods tab before the run (a test cannot set a
  //  setting in the game), the game's maps are read, OoTR's drop locations bound to them, the seed made by the worker
  //  in QuickJS within its message budget, and its rewards set. README "What a game run must confirm" lists the rest)
  "in the game: the maps bind, the seed is made and its rewards set": { game: true, timeout: 36000, run: async (game, assert) => {
    await game.loadSave("kokiri-start");
    await game.frames(60);
    if (!game.logs.some((l) => l.text.startsWith("bound ") || l.text.includes("reading")) && !game.logs.some((l) => l.text.startsWith("seed ")))
      game.skip("no seed: type one in the Mods tab (the mod's Seed setting) before the run");
    await game.waitFor(() => game.logs.some((l) => l.text.startsWith("seed ") || l.level === "error"), 36000);
    assert.deepEqual(game.logs.filter((l) => l.level === "error").map((l) => l.text), []);
    const bound = game.logs.find((l) => l.text.startsWith("bound "))!.text;
    assert.ok(Number(bound.split(" ")[1]) > 0, bound);
    const made = game.logs.find((l) => l.text.startsWith("seed "))!.text;
    assert.ok(/ [1-9]\d* rewards/.test(made), made);
  } },
} satisfies Tests;

function spoilerOf(game: FakeGame): string {
  const g = (game.storedData("global") ?? {}) as Record<string, unknown>;
  const key = g["spoiler/last"] as string;
  const parts = g[`${key}/parts`] as number;
  let text = "";
  for (let i = 0; i < parts; i++) text += g[`${key}/${i}`] as string;
  return text;
}
