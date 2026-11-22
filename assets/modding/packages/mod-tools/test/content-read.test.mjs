// longshot/content's read in the fake game (lib/fake-content.js FakeContentData) against the host's reader
// (host/modapi/content_read.c): read.placements gives a map's placements after the mods' content stages, a mod's own
// content.place placements among them, as the layers serve the map's files; and a name that is a key of every object
// (constructor, __proto__, toString) is a map, a table, a file or an actor the game lacks, never a value of JavaScript's.
//   node --test assets/modding/packages/mod-tools/test/   (tests/test_mod_tools.py runs it.) Nothing here comes from the game.

import { test } from "node:test";
import assert from "node:assert/strict";
import { ContentPlan, FakeContentData, placeHash } from "../lib/fake-content.js";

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
