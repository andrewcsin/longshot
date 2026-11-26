// Area names' tests, on the fake game (Longshot.exe mod test game/mods/area-names; cargo test -p modtool runs them
// too): the names (the Rust mod's table and rules, case for case), when the banner shows, fades and goes (banner.ts,
// stepped alone and through the game's state), what it draws, and its row and its line in longshot_options.ini.

import type { FakeGame, Tests } from "longshot/testing";
import { Banner, FADE_S, SHOWN_S, opacityOf } from "../src/banner.ts";
import type { Step } from "../src/banner.ts";
import { areaName } from "../src/places.ts";

const show = (name: string): Step => ({ kind: "show", name });
const NOTHING: Step = { kind: "nothing" };
const HIDE: Step = { kind: "hide" };

/** The HUD roots shown (UI2's). */
const huds = (game: FakeGame) => game.ui2.tree().filter((r) => r.surface === "hud" && !r.closed);

/** The banner's text, or null while none is shown. */
function bannerText(game: FakeGame): string | null {
  const [hud] = huds(game);
  return hud ? game.ui2.text(hud.node) : null;
}

async function seconds(game: FakeGame, s: number) {
  await game.frames(Math.round(s * 60));
}

export default {
  "names by the table and its suffixes": async (_game, assert) => {
    assert.equal(areaName("KokiriForest_Child"), "Kokiri Forest");
    assert.equal(areaName("KakarikoVillage_Adult"), "Kakariko Village");
    assert.equal(areaName("Market_Adult"), "Market Ruins", "named by the age");
    assert.equal(areaName("KakarikoVillage_Adult_Alternative"), "Kakariko Village");
    assert.equal(areaName("ZoraDomain_Adult_Alternative"), "Zora's Domain (frozen)");
    assert.equal(areaName("ForestTemple_MQ"), "Forest Temple (Master Quest)");
    assert.equal(areaName("GohmaStage"), "Fighting Queen Gohma");
    assert.equal(areaName("HountedWasteland"), "Haunted Wasteland", "the game's spelling");
    assert.equal(areaName(""), null);
  },

  "a map not in the table is spelt out": async (_game, assert) => {
    assert.equal(areaName("SomeNewPlace_Child"), "Some New Place");
    assert.equal(areaName("Test_Map"), "Test Map");
    assert.equal(areaName("Odd__Name_"), "Odd Name");
    assert.equal(areaName("_MQ"), " MQ", "a suffix alone is no suffix (its space kept, as the C)");
    assert.equal(areaName("A".repeat(100) + "_MQ"), "A".repeat(95), "the C's 95 bytes looked at");
  },

  "a new map shows it, the same map again does not": async (_game, assert) => {
    const b = new Banner(areaName);
    assert.deepEqual(b.step("play", "KokiriForest_Child", 0, true), show("Kokiri Forest"));
    assert.ok(b.shown);
    assert.deepEqual(b.step("play", "KokiriForest_Child", 0.5, true), NOTHING);
    // (a pause and back: the same map, not shown again)
    b.step("other", "KokiriForest_Child", 1, true);
    assert.deepEqual(b.step("play", "KokiriForest_Child", 1.5, true), NOTHING);
    assert.deepEqual(b.step("play", "LostWood_Child", 10, true), show("Lost Woods"));
  },

  "a load screen takes it down, the title screen forgets the map": async (_game, assert) => {
    const b = new Banner(areaName);
    assert.deepEqual(b.step("loading", "HyruleField", 0, true), NOTHING);
    b.step("play", "HyruleField", 1, true);
    assert.deepEqual(b.step("loading", "HyruleField", 1.2, true), HIDE);
    assert.deepEqual(b.step("play", "HyruleField", 2, true), NOTHING, "the same map after the load");
    b.step("title", null, 3, true);
    assert.deepEqual(b.step("play", "HyruleField", 4, true), show("Hyrule Field"));
  },

  "it fades out and goes; switched off it shows nothing": async (_game, assert) => {
    const b = new Banner(areaName);
    b.step("play", "HyruleField", 0, true);
    assert.deepEqual(b.step("play", "HyruleField", SHOWN_S - 0.1, true), NOTHING);
    const half = b.step("play", "HyruleField", SHOWN_S + FADE_S / 2, true);
    assert.ok(half.kind === "alpha" && half.alpha >= 120 && half.alpha <= 135, JSON.stringify(half));
    assert.deepEqual([opacityOf(255), opacityOf(128), opacityOf(0)], [1, 0.5, 0], "drawn in whole steps of the fade");
    assert.deepEqual(b.step("play", "HyruleField", SHOWN_S + FADE_S, true), HIDE);
    const off = new Banner(areaName);
    assert.deepEqual(off.step("play", "HyruleField", 0, false), NOTHING);
    off.step("play", "LakeHylia", 1, true);
    assert.deepEqual(off.step("play", "LakeHylia", 1.5, false), HIDE);
  },

  "off by default: nothing on the HUD": async (game, assert) => {
    game.enterMap("HyruleField");
    await game.frames(3);
    assert.equal(huds(game).length, 0);
  },

  "on, entering an area shows its name at the top centre, then it fades and goes": async (game, assert) => {
    game.setSetting("area_name_banner", true);
    await game.frames(1);
    assert.equal(game.optionsLine("area_name_banner"), "1", "kept as area_name_banner= in longshot_options.ini");
    game.enterMap("KokiriForest_Child");
    await game.frames(2);
    assert.equal(bannerText(game), "Kokiri Forest");
    const [hud] = huds(game);
    // (at the top centre, 40 virtual px down: the HUD root's region, anchor and margin)
    const box = game.ui2.layout({ ...hud.node, mod: hud.mod });
    assert.ok(Math.abs(box.x + box.width / 2 - 960) < 1 && box.y === 40, JSON.stringify(box));
    assert.ok(box.width >= 320 && box.width <= 1200, "as wide as the name, within its bounds");
    await seconds(game, SHOWN_S + FADE_S / 2);
    assert.equal(bannerText(game), "Kokiri Forest", "fading, still shown");
    await seconds(game, FADE_S);
    assert.equal(bannerText(game), null, "gone");
    game.enterMap("LostWood_Child");
    await game.frames(2);
    assert.equal(bannerText(game), "Lost Woods");
  },

  "a player's area_name_banner=1 line turns it on; the setting off takes one down": async (game, assert) => {
    game.setOptionsLine("area_name_banner", "1");
    game.enterMap("DeathMountainTrail");
    await game.frames(2);
    assert.equal(bannerText(game), "Death Mountain Trail");
    game.setSetting("area_name_banner", false);
    await game.frames(2);
    assert.equal(bannerText(game), null);
  },

  "its row is where the menu had it": async (game, assert) => {
    await game.frames(1);
    const row = game.menuRow("area_name_banner");
    assert.ok(row);
    assert.deepEqual([row!.tab, row!.order, row!.before], ["gameplay", 510, "bug_report"]);
    assert.ok(row!.presetExempt);
  },
  "turned off, its banner goes": async (game, assert) => {
    game.setSetting("area_name_banner", true);
    game.enterMap("HyruleField");
    await game.frames(2);
    assert.equal(bannerText(game), "Hyrule Field");
    await game.turnOff();
    await game.frames(1);
    assert.equal(huds(game).length, 0);
  },
} satisfies Tests;
