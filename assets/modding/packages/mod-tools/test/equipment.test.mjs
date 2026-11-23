import { test } from "node:test";
import assert from "node:assert/strict";
import fs from "node:fs";
import os from "node:os";
import path from "node:path";
import { FakeGame } from "../lib/index.js";
import { services } from "../lib/services.js";

test("custom equipment confirmation, cancellation, trigger release and permission loss", async () => {
  const dir = fs.mkdtempSync(path.join(os.tmpdir(), "equipment-fake-"));
  let game;
  try {
    fs.writeFileSync(path.join(dir, "mod.json"), JSON.stringify({
      id: "local/equipment", name: "Equipment test", version: "1.0.0", api: "0.1", license: "MIT",
      runtime: "js", entry: "main.js", game: { builds: ["*"] }, multiplayer: "all",
      permissions: ["items.read", "input.read", "input.write"],
    }));
    fs.writeFileSync(path.join(dir, "main.js"), "export {};\n");
    game = new FakeGame({ modDir: dir });
    await game.start();
    // Authored names only: no donor pack or native inventory data needed here.
    game.content = { names: { Uzi: "Item_Test_Uzi" } };
    const register = (name) => services["items.registerUsable"](game, name);
    const selected = () => services["items.isSelected"](game, ":Uzi");
    register(":Uzi"); register(":Uzi");
    const count = (n) => services["items.setUsableCount"](game, ":Uzi", n);
    assert.equal(game._usableCounts?.get("Item_Test_Uzi") ?? -1, -1);
    count(30);
    register(":Uzi");
    assert.equal(game._usableCounts.get("Item_Test_Uzi"), 30);
    count(0);
    assert.equal(game._usableCounts.get("Item_Test_Uzi"), 0);
    for (const invalid of [-2, 100, 0.5]) assert.throws(() => count(invalid), {name: "ArgumentError"});
    count(-1);
    assert.throws(() => register("Item_Hookshot"), { name: "UnknownNameError" });
    assert.throws(() => register("someone/else:Uzi"), { name: "UnknownNameError" });
    assert.equal(selected(), false);
    game.selectUsable(":Uzi", { cancel: true });
    assert.equal(selected(), false);
    game.selectUsable(":Uzi");
    assert.equal(selected(), true);
    game.input.setPad({ buttons: { zl: true, zr: true } });
    await game.frames(1);
    assert.equal(game.input.gameReads.buttons.zr, false);
    game.selectUsable(null, { cancel: true });
    assert.equal(selected(), true);
    game.selectUsable(null);
    await game.frames(1);
    assert.equal(selected(), false);
    assert.equal(game.input.gameReads.buttons.zr, false);
    game.input.setPad({ buttons: { zl: false, zr: false } });
    await game.frames(1);
    game.input.setPad({ buttons: { zr: true } });
    await game.frames(1);
    assert.equal(game.input.gameReads.buttons.zr, true);
    game.selectUsable(":Uzi");
    game.revoke("input.write");
    assert.equal(game._usableCounts.size, 0);
    assert.throws(() => count(1), {name: "UnknownNameError"});
    assert.equal(selected(), false);
    await game.frames(1);
    assert.equal(game.input.gameReads.buttons.zr, false);
    assert.throws(() => game.selectUsable(":Uzi"), /not registered/);
  } finally {
    game?.stop();
    fs.rmSync(dir, { recursive: true, force: true });
  }
});
