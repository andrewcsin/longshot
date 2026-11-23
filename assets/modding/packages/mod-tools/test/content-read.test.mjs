// longshot/content's read in the fake game (lib/fake-content.js FakeContentData) against the host's reader
// (host/modapi/content_read.c): read.placements gives a map's placements after the mods' content stages, a mod's own
// content.place placements among them, as the layers serve the map's files; and a name that is a key of every object
// (constructor, __proto__, toString) is a map, a table, a file or an actor the game lacks, never a value of JavaScript's.
//   node --test assets/modding/packages/mod-tools/test/   (tests/test_mod_tools.py runs it.) Nothing here comes from the game.

import { test } from "node:test";
import assert from "node:assert/strict";
import fs from "node:fs";
import os from "node:os";
import path from "node:path";
import { ContentPlan, FakeContentData, placeHash } from "../lib/fake-content.js";
import { FakeGame } from "../lib/index.js";

const FILE = "Banc/KokiriForest/KokiriForest_Child_Dynamic.bcett.byml.zs";
const STATIC = "Banc/KokiriForest/KokiriForest_Child_Static.bcett.byml.zs";

function game() {
  const data = new FakeContentData();
  data.set({
    placements: { KokiriForest_Child: [
      { id: "000000000000c001", actor: "Obj_TreasureBox", params: { Drop__DropActor: "Item_Bomb" } },
      { id: "000000000000c002", actor: "Obj_Pot", layer: "static" },
    ] },
    tables: { ActorInfo: [{ __RowId: "Enemy_Octorok", Life: 4 }] },
    texts: { USen: { "ActorMsg/Enemy.msbt": { Enemy_Octorok_Name: "Octorok" } } },
    components: { Enemy_Octorok: { LifeRef: { LifeParameters: { MaxLife: 4 } } } },
  });
  return data;
}

test("a mod's content.place placements are among its map's, as the layers serve the map's files", () => {
  const data = game();
  const plan = new ContentPlan("local/placer");
  plan.declare("place", { id: "Pot", map: "KokiriForest", actor: "Obj_Kusa", position: [1, 2.5, -3],
    params: { Drop__DropActor: "Obj_Rupee_Blue" } });
  plan.declare("place", { id: "Rock", map: "KokiriForest", actor: "Obj_Rock", position: [0, 0, 0], layer: "static" });
  plan.declare("place", { id: "Sign", map: "KokiriForest", actor: "Obj_Sign", position: [0, 0, 0], age: "adult" });
  const outputs = [plan.outputs()];
  const id = (local, file) => placeHash("local/placer", file, local).slice(2);
  assert.deepEqual(data.placements("t", "KokiriForest_Child", undefined, outputs), [
    { id: "000000000000c001", actor: "Obj_TreasureBox", layer: "dynamic", file: FILE, position: [0, 0, 0],
      params: { Drop__DropActor: "Item_Bomb" } },
    { id: id("Pot", FILE), actor: "Obj_Kusa", layer: "dynamic", file: FILE, position: [1, 2.5, -3],
      params: { Drop__DropActor: "Obj_Rupee_Blue" } },
    { id: "000000000000c002", actor: "Obj_Pot", layer: "static", file: STATIC, position: [0, 0, 0], params: {} },
    { id: id("Rock", STATIC), actor: "Obj_Rock", layer: "static", file: STATIC, position: [0, 0, 0], params: {} },
  ]);
  // (the filters keep the mod's own as the game's)
  assert.deepEqual(data.placements("t", "KokiriForest_Child", { param: "Drop__DropActor" }, outputs).map((p) => p.actor),
    ["Obj_TreasureBox", "Obj_Kusa"]);
  assert.deepEqual(data.placements("t", "KokiriForest_Child", { actor: "Obj_Rock" }, outputs).map((p) => p.id),
    [id("Rock", STATIC)]);
  // (the adult's map is one the test does not give: none, the mod's placement in it too)
  assert.equal(data.placements("t", "KokiriForest_Adult", undefined, outputs), null);
  // (a placement of another mod's changed as the game's are, after it was placed)
  const changer = new ContentPlan("local/changer");
  changer.declare("change", { file: FILE, placement: id("Pot", FILE), actor: "Obj_Kusa_Big" });
  const changed = data.placements("t", "KokiriForest_Child", undefined, [...outputs, changer.outputs()]);
  assert.equal(changed.find((p) => p.id === id("Pot", FILE)).actor, "Obj_Kusa_Big");
});

test("a name that is a key of every object is one the game lacks", () => {
  const data = game();
  for (const name of ["constructor", "__proto__", "toString", "hasOwnProperty", "valueOf"]) {
    assert.equal(data.placements("t", name), null, name);
    assert.equal(data.component("t", name, "Life"), null, name);
    assert.equal(data.text("t", "ActorMsg/Enemy.msbt", name), null, name);
    assert.equal(data.text("t", name, "Enemy_Octorok_Name"), null, name);
    assert.equal(data.actorName("t", name), null, name);
    assert.equal(data.row("t", "ActorInfo", name), null, name);
    if (/^[A-Za-z0-9]+$/.test(name)) {   // (a table's name and a component's reference are letters and digits)
      assert.throws(() => data.row("t", name, "Enemy_Octorok"), { name: "UnknownNameError" }, name);
      assert.equal(data.component("t", "Enemy_Octorok", name), null, name);
    }
  }
  // (what the test gives is still read)
  assert.equal(data.row("t", "ActorInfo", "Enemy_Octorok").Life, 4);
  assert.equal(data.actorName("t", "Enemy_Octorok"), "Octorok");
  assert.deepEqual(data.component("t", "Enemy_Octorok", "Life"), { LifeParameters: { MaxLife: 4 } });
});

test("a map's place name: its name without its tails, else its Banc/ folder's, in a language; else null", () => {
  const data = new FakeContentData();
  const names = (o) => ({ "LocationMsg/Location.msbt": o });
  data.set({
    texts: { USen: names({ KokiriForest: "Leafy Glade", Arena: "Hall of Echoes" }), EUfr: names({ KokiriForest: "Clairière feuillue" }) },
    maps: { GiantStage: "Arena" },
    placements: { HiddenStage: [{ id: "000000000000c003", actor: "Obj_Pot", file: "Banc/Arena/HiddenStage_Dynamic.bcett.byml.zs" }] },
  });
  assert.equal(data.mapName("t", "KokiriForest_Child"), "Leafy Glade");
  assert.equal(data.mapName("t", "KokiriForest_Adult_Alternative"), "Leafy Glade");
  assert.equal(data.mapName("t", "KokiriForest_Child_MQ"), "Leafy Glade");
  assert.equal(data.mapName("t", "GiantStage"), "Hall of Echoes");
  assert.equal(data.mapName("t", "HiddenStage"), "Hall of Echoes");
  assert.equal(data.mapName("t", "KokiriForest_Child", { language: "fr" }), "Clairière feuillue");
  assert.equal(data.mapName("t", "ModLand_Child"), null);
  assert.equal(data.mapName("t", "constructor"), null);
  assert.throws(() => data.mapName("t", "../x"), { name: "ArgumentError" });
  assert.throws(() => data.mapName("t", "KokiriForest_Child", { language: "xx" }), { name: "ArgumentError" });
});

test("read.text gives a text plain or with its tags; a mod's content.patch, text and messages are read as the game's", () => {
  const data = new FakeContentData();
  data.set({ texts: { USen: { "EventFlowMsg/Test.msbt": { Sign: "Read {tag:7.2:0A0b}this{/tag:7.2}, {{friend}}", Odd: "a { b" } } } });
  assert.equal(data.text("t", "EventFlowMsg/Test.msbt", "Sign"), "Read this, {friend}");
  assert.equal(data.text("t", "EventFlowMsg/Test.msbt", "Sign", { tags: true }), "Read {tag:7.2:0a0b}this{/tag:7.2}, {{friend}}");
  assert.equal(data.text("t", "EventFlowMsg/Test.msbt", "Odd"), "a { b");   // (a test's text that holds no tags, as it is)
  const plan = new ContentPlan("local/signs");
  const file = plan.declare("messages", { file: "EventFlowMsg/Signs.msbt", labels: { One: "First {tag:1.0}sign" } });
  assert.equal(file, `EventFlowMsg/${plan.word}_Signs.msbt`);
  plan.declare("text", { file, label: "Two", text: "Second" });
  assert.equal(plan.declare("patch", { target: "Mals/USen.Product.1.sarc.zs", file: "EventFlowMsg/Test.msbt",
    texts: [{ op: "set", label: "Sign", text: "Patched {tag:7.2:0a0b}text" }] }), "");
  const outputs = [plan.outputs({ mals: ["Mals/USen.Product.1.sarc.zs"] })];
  assert.equal(outputs[0][`patches/texts-USen-0.json`].create, true);
  assert.deepEqual(outputs[0]["patches/patch-0.json"].texts, [{ op: "set", label: "Sign", text: "Patched {tag:7.2:0a0b}text" }]);
  assert.equal(data.text("t", file, "One", undefined, outputs), "First sign");
  assert.equal(data.text("t", file, "One", { tags: true }, outputs), "First {tag:1.0}sign");
  assert.equal(data.text("t", file, "Two", undefined, outputs), "Second");
  assert.equal(data.text("t", "EventFlowMsg/Test.msbt", "Sign", undefined, outputs), "Patched text");
  // (refused as the host refuses them: an unknown tag, a named tag this build does not know, a patch the file's rules refuse)
  assert.throws(() => plan.declare("text", { file, label: "X", text: "{bold}" }), /the tag \{bold\} is not one Longshot knows/);
  assert.throws(() => plan.declare("text", { file, label: "X", text: "{color:red}x" }), /the tag \{color:red\}: the game has no color of that name/);
  assert.throws(() => plan.declare("text", { file, label: "X", text: "{name}" }), /the tag \{name\} is not in this build/);
  plan.declare("text", { file, label: "Y", text: "{page}{color:highlight}k{/color}{icon:A}" });   // the build's named tags
  assert.throws(() => plan.declare("patch", { target: "X/Y.bgyml", ops: [{ op: "put", path: "A", value: 1 }] }),
    /a patch: op 1: the op "put" is not set, add or remove/);
});

test("a content module of typed patches alone needs content.patch, not content.add; its other declarations still need it", async () => {
  const dir = fs.mkdtempSync(path.join(os.tmpdir(), "mod-patch-only-"));
  try {
    fs.writeFileSync(path.join(dir, "mod.json"), JSON.stringify({ id: "local/patcher", name: "Patcher", version: "1.0.0",
      license: "MIT", api: "0.1", runtime: "js", content: "content.js", game: { builds: ["*"] }, permissions: ["content.patch"] }));
    fs.writeFileSync(path.join(dir, "content.js"), `
import { patch, text } from "longshot/content";
import log from "longshot/log";
patch({ target: "X/Thing.game__component__Thing.bgyml", ops: [{ op: "set", path: "Life", value: 12 }] });
try { text({ file: "EventFlowMsg/Test.msbt", label: "L", text: "t" }); log.info("text ok"); } catch (e) { log.info("text " + e.name); }
`);
    const game = new FakeGame({ modDir: dir });
    try {
      await game.start();
      assert.equal(game.content.error, null);
      assert.deepEqual(game.content.outputs["patches/patch-0.json"].ops, [{ op: "set", path: "Life", value: 12 }]);
      assert.ok(game.logs.some((l) => l.text === "text PermissionError"), JSON.stringify(game.logs));
    } finally {
      game.stop();
    }
  } finally {
    fs.rmSync(dir, { recursive: true, force: true });
  }
});
