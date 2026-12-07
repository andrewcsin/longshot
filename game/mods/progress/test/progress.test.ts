// The Progress window's tests, run with `Longshot.exe mod test game/mods/progress` over the fake game (also run by
// `cargo test -p modtool`): its rules alone (view.ts), and the window as the player opens and reads it, its lines read
// from the fake game's flags and placements through flags.getMany and flags.placements.

import type { FakeGame, Tests } from "longshot/testing";
import log from "longshot/log";
import { ageless, areaOf, catalogueSteps, brief, cell, check, conditions, groups, hash, kindCount, marks, nearestArea, parts, placementIds, readCatalogue, stateOf, zones } from "../src/view";
import type { Show, Values } from "../src/view";

const TITLE = "Done and left";

/** The player presses the window's key (F2) once */
async function pressKey(game: FakeGame): Promise<void> {
  await game.frames(1);
  game.input.holdKey("F2");
  await game.frames(1);
  game.input.releaseKey("F2");
  await game.frames(2);
  await drawn(game);
}

/** Frames until the window is drawn whole and a read of the game reached it */
async function drawn(game: FakeGame): Promise<void> {
  for (let i = 0; i < 90; i++) {
    const c = game.ui.commits;
    await game.frames(1);
    if (game.ui.commits === c && !game.ui.pending && i > 20)
      return;
  }
}

/** Frames until the text on screen has `part`, which the window or the corner panel shows once the catalogue is read: the
 *  read is paced by the real clock (READ_MS a frame), so no fixed count of frames is enough on every PC. Fails after 3000 */
async function untilText(game: FakeGame, part: string): Promise<void> {
  for (let i = 0; i < 3000; i++) {
    if (game.ui.text().includes(part))
      return;
    await game.frames(1);
  }
  throw new Error(`"${part}" not on screen in 3000 frames: ` + game.ui.text().slice(0, 300));
}

/** Frames until the catalogue is read, which the corner panel shows by naming the area's lines */
const catalogueRead = (game: FakeGame): Promise<void> => untilText(game, "feasible");

/** A chest of Gerudo Valley's in the shipped catalogue, with nothing needed: Piece of Heart, Cliff Chest */
const CLIFF_CHEST = "IsTreasureBoxOpen.15856256242099990922";
const none = (): Values => ({ flags: new Map(), ids: new Map() });

/** One catalogue line (chapter 0), read as the window reads it */
function one(test: string, needs = "", note = "", kind = ""): ReturnType<typeof readCatalogue> {
  return readCatalogue(`#chapter\t0\tUn\tOne\n0\tField\tL\t${note}\t${test}\t${needs}\tL\t${note}\t\t${kind}\n`);
}

export default {
  "the hash is MurmurHash3 x86 32 with seed 0, as the game's and the Rust reader's": async (_game, assert) => {
    assert.equal(hash(""), 0);
    assert.equal(hash("hello"), 0x248bfa47);
    assert.equal(hash("The quick brown fox jumps over the lazy dog"), 0x2e4ff723);
  },

  "a catalogue lists each flag and placement it reads once": async (_game, assert) => {
    const c = readCatalogue("#chapter\t0\tUn\tOne\n0\tA\tL\t\tbool F 0\tbool G 0/key 255\n0\tA\tM\t\tbool F 0/gs 16\tbool G 0\n");
    assert.deepEqual(c.flags, ["F", "G"]);
    assert.deepEqual(c.ids, ["00000000000000ff", "0000000000000010", "0000000000000012"]);
  },

  "a catalogue reads a part at a time, the same as whole": async (_game, assert) => {
    const lines = ["#chapter\t0\tUn\tOne"];
    for (let i = 0; i < 25; i++)
      lines.push(`0\tA\tL${i}\t\tbool F${i} 0\t`);
    const text = lines.join("\n");
    const steps = catalogueSteps(text, 10);
    let parts = 0;
    let r = steps.next();
    while (!r.done) {
      parts++;
      r = steps.next();
    }
    assert.equal(parts, 2, "26 lines, 10 a part: two pauses");
    assert.deepEqual(r.value.flags, readCatalogue(text).flags);
    assert.equal(r.value.lines.length, 25);
  },

  "a missing flag reads as its default, an unknown placement as not done": async (_game, assert) => {
    const v = none();
    assert.equal(check(one("bool Missing 0").lines[0].test, v), false);
    assert.equal(check(one("bool Missing 1").lines[0].test, v), true);
    assert.equal(check(one("key 12345678901234").lines[0].test, v), false);
  },

  "an enum is done at its last value, by the value's name; a Gold Skulltula by its key or the key + 2": async (_game, assert) => {
    const v = none();
    v.flags.set("Step_Example", hash("Done"));
    assert.ok(check(one("enum Step_Example Start Done").lines[0].test, v));
    assert.ok(!check(one("enum Step_Example Start Later").lines[0].test, v));
    const gs = one("gs 100").lines[0].test;
    v.ids.set((102).toString(16).padStart(16, "0"), true);
    assert.ok(check(gs, v));
  },

  "a line is feasible when one path meets all its needs, and its cell says what it needs": async (_game, assert) => {
    const c = one("bool Chest 0", "bool Sword 0;bool Boots 0|bool Bow 0", "║iron boots║In the lake");
    const v = none();
    v.flags.set("Sword", 1);
    const s = stateOf(c.lines[0], v);
    assert.ok(!s.feasible);
    assert.equal(cell(c.lines[0], s, 1, { done: "Done", later: "Later" }).text, "Iron boots");
    v.flags.set("Boots", 1);
    assert.ok(stateOf(c.lines[0], v).feasible);
    v.flags.set("Chest", 1);
    assert.equal(cell(c.lines[0], stateOf(c.lines[0], v), 1, { done: "Done", later: "Later" }).tone, "done");
  },

  "a value cell says a line's needs short: its first way, nothing in brackets, nothing an adult has already": async (_game, assert) => {
    assert.equal(brief("Ocarina · as an adult (to learn the Song of Storms)"), "As an adult");
    assert.equal(brief("ocarina · adulte (pour apprendre le chant des tempêtes)"), "Adulte");
    assert.equal(brief("Song of Time, Iron Boots, Zora Tunic, Gerudo Pass · adult"), "Iron Boots, Zora Tunic, Gerudo Pass",
      "the boots tell the age");
    assert.equal(brief("Zelda's Lullaby (on the boat), bombs, Lenses of Truth · as an adult"), "Bombs, Lenses of Truth · As an adult");
    assert.equal(brief("Goron Bracelet (or Gauntlets) · as an adult"), "As an adult");
    assert.equal(brief("bombs (or Bombchus, or Megaton Hammer), Zelda's Lullaby"), "Bombs, Zelda's Lullaby",
      "a child needs the lullaby said");
    assert.equal(brief("Boomerang (as a child) or Hookshot (as an adult)"), "Boomerang");
    assert.equal(brief("Zelda's Lullaby, Saria's Song, Epona's Song, Sun's Song, Song of Time, Song of Storms"),
      "Zelda's Lullaby, Saria's Song, Epona's Song, Sun's Song +2", "one line, and how many more");
  },

  "each condition of a line's needs starts with a capital, what is in brackets as written": async (_game, assert) => {
    assert.equal(conditions("nocturne de l'ombre, lunettes de vérité, feu de Din, grappin"),
      "Nocturne de l'ombre, Lunettes de vérité, Feu de Din, Grappin");
    assert.equal(conditions("chant d'Épona · adulte"), "Chant d'Épona · Adulte");
    assert.equal(conditions("bombes (ou masse des Titans, ou missiles teigneux), berceuse de Zelda · ou adulte"),
      "Bombes (ou masse des Titans, ou missiles teigneux), Berceuse de Zelda · ou Adulte");
    assert.equal(conditions("Hookshot (or bombs) · as an adult"), "Hookshot (or bombs) · As an adult");
    assert.equal(conditions(""), "");
  },

  "inside Hyrule Field, Link's area is the one of the line nearest him, else the lake or the ranch the save last named": async (_game, assert) => {
    assert.equal(areaOf("HyruleField_Child", null), "HyruleField");
    assert.equal(areaOf("HyruleField", "LakeHylia"), "LakeHylia");
    assert.equal(areaOf("Market_Adult", "LakeHylia"), "Market");
    const c = readCatalogue("#chapter\t0\tUn\tOne\n0\tHyruleField\tF\t\tkey 1\t\n0\tLakeHylia\tL\t\tkey 2\t\n"
      + "0\tLonLonRanch\tR\t\tkey 3\t\n0\tStory\tS\t\tkey 4\t\n");
    const at = new Map<string, [number, number, number]>([["0000000000000001", [0, 0, 0]], ["0000000000000002", [-200, 0, 560]],
      ["0000000000000003", [-90, 0, 245]], ["0000000000000004", [-200, 0, 555]]]);
    const near = (x: number, z: number): string | null => nearestArea(c, at, [x, 0, z]);
    assert.equal(near(-100, 250), "LonLonRanch");
    assert.equal(near(-190, 540), "LakeHylia", "a story line is no area's");
    assert.equal(near(20, -30), "HyruleField");
    assert.equal(nearestArea(c, new Map(), [0, 0, 0]), null, "the map's placements not read yet");
    assert.equal(areaOf("HyruleField_Adult", "LakeHylia", "LonLonRanch"), "LonLonRanch", "the nearest line wins");
    assert.equal(areaOf("Market_Adult", null, "LonLonRanch"), "Market");
  },

  "the atlas lists the story, then the areas in the story's order, each with its counts": async (_game, assert) => {
    const c = readCatalogue("#chapter\t0\tUn\tOne\n0\tStory\tS\t\tbool S 0\t\n0\tGerudoValley\tG\t\tbool G 0\t\n"
      + "0\tKokiriForest\tK\t\tbool K 0\t\n0\tKokiriForest\tK2\t\tbool K2 0\tbool Never 0\n");
    const v = none();
    v.flags.set("K", 1);
    const z = zones(c, c.lines.map((l) => stateOf(l, v)));
    assert.deepEqual(z.map((x) => x.key), ["Story", "KokiriForest", "GerudoValley"]);
    assert.deepEqual(z[1], { key: "KokiriForest", done: 1, feasible: 0, total: 2 });
  },

  "an area's lines come kind by kind, feasible first, then not yet, then done; a reward switched off is left out": async (_game, assert) => {
    const c = readCatalogue("#chapter\t0\tUn\tOne\n"
      + "0\tA\tDone chest\t\tbool D 0\t\t\t\t\tchest\t\titem\n"
      + "0\tA\tLocked chest\t\tbool L 0\tbool Never 0\t\t\t\tchest\t\titem\n"
      + "0\tA\tFeasible chest\t\tbool F 0\t\t\t\t\tchest\t\trupees\n"
      + "0\tA\tHeart\t\tbool H 0\t\t\t\t\theart\t\theart\n");
    const v = none();
    v.flags.set("D", 1);
    const states = c.lines.map((l) => stateOf(l, v));
    const names = (show: Show, off: string[] = []): string[][] =>
      groups(c, states, "A", show, new Set(off)).map((g) => g.lines.map((i) => c.lines[i].name[0]));
    assert.deepEqual(names("all"), [["Feasible chest", "Locked chest", "Done chest"], ["Heart"]]);
    assert.deepEqual(names("feasible"), [["Feasible chest"], ["Heart"]]);
    assert.deepEqual(names("left"), [["Feasible chest", "Locked chest"], ["Heart"]]);
    assert.deepEqual(names("all", ["heart", "rupees"]), [["Locked chest", "Done chest"]]);
    assert.deepEqual(kindCount(c, states, "chest"), { done: 1, total: 3 });
  },

  "a line's needs leave out the age an item it needs already says": async (_game, assert) => {
    assert.equal(ageless("arc des fées · adulte"), "arc des fées");
    assert.equal(ageless("Iron Boots, Zora Tunic · as an adult"), "Iron Boots, Zora Tunic");
    assert.equal(ageless("Gerudo Pass, Hookshot · as an adult"), "Gerudo Pass, Hookshot");
    assert.equal(ageless("boomerang · enfant"), "boomerang");
    assert.equal(ageless("lunettes de vérité · adulte"), "lunettes de vérité · adulte", "no item of one age");
    assert.equal(ageless("bombes (ou masse des titans) · adulte"), "bombes (ou masse des titans) · adulte", "one way of two");
    assert.equal(ageless("Fairy Bow or Din's Fire · as an adult"), "Fairy Bow or Din's Fire · as an adult", "one way of two");
    assert.equal(ageless("grappin · enfant"), "grappin · enfant", "the other age's item");
    assert.equal(ageless("adulte"), "adulte");
    assert.deepEqual(parts(one("bool A 0", "", "rubis rouge║arc des fées · adulte║au lever du soleil").lines[0], 0),
      ["Rubis rouge", "Arc des fées", "Au lever du soleil"], "each part starts with a capital");
  },
  "a line's placements are its keys, its Gold Skulltula's and its chest's; the marks are the feasible ones, nearest first": async (_game, assert) => {
    const c = readCatalogue("#chapter\t0\tUn\tOne\n"
      + "0\tA\tChest\t\tbool IsTreasureBoxOpen.255 0\t\n"
      + "0\tA\tHeart\t\tkey 16\t\n"
      + "0\tA\tLocked\t\tkey 17\tbool Never 0\n"
      + "0\tA\tFlag\t\tbool Step_X 0\t\n"
      + "0\tA\tSkulltula\t\tgs 32\t\n");
    assert.deepEqual(c.lines.map(placementIds), [["00000000000000ff"], ["0000000000000010"], ["0000000000000011"], [],
      ["0000000000000020", "0000000000000022"]]);
    const states = c.lines.map((l) => stateOf(l, none()));
    // a Gold Skulltula's placement in the map is its id + 2 (Lake Hylia's pipe: 8655370827943125875)
    const at = new Map<string, [number, number, number]>([["00000000000000ff", [10, 0, 0]], ["0000000000000010", [2, 0, 0]],
      ["0000000000000011", [1, 0, 0]], ["0000000000000022", [5, 0, 0]]]);
    assert.deepEqual(marks(c, states, at, [0, 0, 0], 5).map((m) => m.line), [1, 4, 0], "the locked one has no mark");
    assert.deepEqual(marks(c, states, at, [0, 0, 0], 1).map((m) => m.line), [1]);
  },

  "F2 opens the window, which asks for a save on the title screen": async (game, assert) => {
    game.toTitle();
    await pressKey(game);
    await untilText(game, "Load a save");
    assert.ok(game.ui.window(TITLE)?.open, "the window is open");
    assert.ok(game.ui.text().includes("Load a save"), game.ui.text());
    await pressKey(game);
    assert.ok(!game.ui.window(TITLE)?.open, "its key again closes it");
  },

  "in play, the window lists the story and the areas, and a chest opened shows done": async (game, assert) => {
    game.enterMap("GerudoValley");
    game.setFlag(CLIFF_CHEST, 0, { kind: "bool" });
    await catalogueRead(game);
    await drawn(game);
    assert.ok(/Gerudo Valley[\s\S]*feasible/.test(game.ui.text()), "the corner panel on entering the area: " + game.ui.text().slice(0, 300));
    // (the corner panel off: it names the same lines, so the window alone answers what follows)
    game.setSetting("progress_corner", 0);
    await game.frames(90);
    assert.ok(!game.ui.text().includes("feasible"), "the corner panel gone with its setting off");
    await pressKey(game);
    const before = game.ui.text();
    assert.ok(before.includes("Gerudo Valley"), before.slice(0, 1400));
    assert.ok(before.includes("Cliff Chest"), "Link's area chosen, its feasible chest listed");
    game.setFlag(CLIFF_CHEST, 1, { kind: "bool" });
    await game.frames(30);
    await drawn(game);
    assert.ok(!game.ui.text().includes("Cliff Chest"), "opened, it leaves what is feasible");
    game.ui.activate("All");
    await drawn(game);
    assert.ok(game.ui.text().includes("Cliff Chest"), "All shows it again, done");
  },

  "a place checked shows at once, and an area takes the game's own name when it has one": async (game, assert) => {
    game.contentData({ texts: { USen: { "LocationMsg/Location.msbt": { GerudoValley: "Valley of the Gerudo" } } } });
    game.enterMap("GerudoValley");
    game.setFlag(CLIFF_CHEST, 0, { kind: "bool" });
    await catalogueRead(game);
    game.setSetting("progress_corner", 0);
    await game.frames(1);
    await pressKey(game);
    const before = game.ui.text();
    assert.ok(before.includes("Valley of the Gerudo"), "the game's name: " + before.slice(0, 600));
    assert.ok(before.includes("Cliff Chest"), before.slice(0, 600));
    // (the kit draws a list's scroll bar 12 px wide at its right end: the rows end before it, as the Insert menu's do)
    for (const focusKey of ["zones", "lines"]) {
      const list = game.ui.find({ focusKey }), box = game.ui.layout(list);
      const ends = game.ui.findAll({ kind: "Box" }, { within: list }).map((n) => {
        const r = game.ui.layout(n);
        return r.x + r.width;
      });
      assert.ok(ends.length > 0 && Math.max(...ends) <= box.x + box.width - 12,
        `${focusKey}: rows end at ${Math.max(...ends)}, the scroll bar starts at ${box.x + box.width - 12}`);
    }
    // (the window reads the game every READ_EVERY, 15 frames: items.checked has it drop the chest before that)
    game.setFlag(CLIFF_CHEST, 1, { kind: "bool" });
    game.checkPlace("dc0cbd0ac9f0b18a", { map: "GerudoValley" });
    await game.frames(3);
    assert.ok(!game.ui.text().includes("Cliff Chest"), "checked, it leaves what is feasible on the next frames");
  },

  "a flag of the catalogue's that changes shows on the next frames, the game read whole only at a check or a load": async (game, assert) => {
    game.enterMap("GerudoValley");
    game.setFlag(CLIFF_CHEST, 0, { kind: "bool" });
    await catalogueRead(game);
    game.setSetting("progress_corner", 0);
    await game.frames(1);
    await pressKey(game);
    assert.ok(game.ui.text().includes("Cliff Chest"), game.ui.text().slice(0, 600));
    // (no check told: flagsChanged alone, well before the window's next read)
    game.setFlag(CLIFF_CHEST, 1, { kind: "bool" });
    await game.frames(3);
    assert.ok(!game.ui.text().includes("Cliff Chest"), "the chest's flag set, it leaves what is feasible");
    game.setFlag(CLIFF_CHEST, 0, { kind: "bool" });
    await game.frames(3);
    assert.ok(game.ui.text().includes("Cliff Chest"), "and comes back with it cleared");
  },

  "a flag that changes on the frame after the first read shows without a check or a load": async (game, assert) => {
    game.enterMap("GerudoValley");
    game.setFlag(CLIFF_CHEST, 0, { kind: "bool" });
    await catalogueRead(game);
    game.setSetting("progress_corner", 0);
    game.setSetting("progress_marks", false);
    await game.frames(1);
    // (the window's first read comes as it opens; the game's watch of the flags is set a frame after it)
    await game.frames(1);
    game.input.holdKey("F2");
    await game.frames(1);
    game.input.releaseKey("F2");
    game.setFlag(CLIFF_CHEST, 1, { kind: "bool" });
    await game.frames(60);
    await drawn(game);
    assert.ok(game.ui.window(TITLE)?.open, "the window is open");
    assert.ok(!game.ui.text().includes("Cliff Chest"), "the chest's flag set a frame after the first read leaves what is feasible");
  },

  // (HUD roots are drawn under the windows and the window's card is 90% opaque: the panel showed through it)
  "the corner panel always shown goes while the window is open, and comes back once it closes": async (game, assert) => {
    game.enterMap("GerudoValley");
    game.setFlag(CLIFF_CHEST, 0, { kind: "bool" });
    game.setSetting("progress_corner", 2);
    await catalogueRead(game);
    await game.frames(1);
    const corner = (): boolean => game.ui.tree().some((r) => r.surface === "hud");
    assert.ok(corner(), "the corner panel shown in play");
    await pressKey(game);
    assert.ok(game.ui.window(TITLE)?.open, "the window is open");
    assert.ok(!corner(), "no corner panel under the window");
    await game.frames(120);
    assert.ok(!corner(), "nor after the panel's next ticks");
    await pressKey(game);
    assert.ok(!game.ui.window(TITLE)?.open, "the window is closed");
    await game.frames(90);
    assert.ok(corner(), "the panel back once the window is closed");
  },

  // (a callback past 5 ms ends its every() for good: in play, the panel and the marks stopped for the session)
  "in play, the corner panel always shown and the marks on, a second's work stays far under a callback's 5 ms": async (game, assert) => {
    game.enterMap("GerudoValley");
    game.setSetting("progress_corner", 2);
    game.setSetting("progress_marks", true);
    await game.frames(240);
    const from = game.scriptTime.frames.length;
    await game.frames(900);
    // (the frames that did something: each second's tick and its marks; the middle one, a busy PC's slow frame left out)
    const ticks = (game.scriptTime.frames as number[]).slice(from).filter((ms) => ms > 0.05).sort((a, b) => a - b);
    const ms = ticks[ticks.length >> 1] ?? 0;
    // (1.8 ms at a cpuScale of 1.5 when each tick worked every line's state out again; 0.5 since)
    const cpuScale = game.cpuScale;
    log.info(`progress cost: a tick ${ms.toFixed(2)} ms (median; ceiling 1 ms) x${cpuScale.toFixed(2)} (cpuScale)`);
    // (a debug build's script engine and flag reads are several times slower than the release's (2.9 ms here on
    //  Windows): the ceiling is the release's cost, so it holds only in an optimised build; the number is logged either way)
    if (game.optimized)
      assert.ok(ms < 1 * cpuScale, `a tick ${ms.toFixed(2)} ms (ceiling ${cpuScale.toFixed(2)} ms)`);
  },
} satisfies Tests;
