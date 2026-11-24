// The fake game's side of Modding API M4 (tests/test_mod_settings.py runs it with Node 22 or later): declared settings
// read by the manifest vectors' rules (lib/settings.js against tests/mod_vectors/manifest.json), then small mods written
// to a temporary folder and run in the fake game: settings.get/set/changed by player, mod and save; timers in real and
// game time, once and every, cancelled and delivered in order; permissions.request answered and settled at the next
// frame; dev.keep across hotReload with dev.reloading first; lifecycle.stopping as the player turns a mod off while the
// game runs, and the mod on again afresh with its storage; a surface's mount refused without its permission; world.ray
// absent as on a build without it, and against a test's floor (allowRay); a World's occlude as the host takes it; and a function
// with no result giving null, as the game's does; the content module reading a setting (and refused a set); items.remove.
//
//   node tests/mod_settings_fake.mjs <repo root> <temporary folder>
// Prints "ok <name>" per case, "FAIL <name>: why" for a failure, and exits 1 when any failed.

import fs from "node:fs";
import path from "node:path";
import { pathToFileURL } from "node:url";

const [root, tmp] = process.argv.slice(2);
const lib = (name) => import(pathToFileURL(path.join(root, "assets/modding/packages/mod-tools/lib", name)).href);
const { readSettings, valueProblem } = await lib("settings.js");
const { FakeGame } = await lib("index.js");

let failed = 0;
const check = (ok, name, why) => {
  if (ok)
    console.log("ok " + name);
  else {
    failed += 1;
    console.log(`FAIL ${name}: ${why}`);
  }
};

// ---- the vectors: a valid manifest's settings are read; one refused for its settings is refused here too ----
const vectors = JSON.parse(fs.readFileSync(path.join(root, "tests/mod_vectors/manifest.json"), "utf8")).cases;
for (const c of vectors) {
  const m = c.manifest ?? (() => {
    try {
      return JSON.parse(c.text);
    } catch {
      return null;
    }
  })();
  if (!m || typeof m !== "object" || !("settings" in m) || !(c.valid || c.field === "settings"))
    continue;
  const r = readSettings(m.settings);
  check(c.valid ? r.problem === null : r.problem !== null, `vector: ${c.name}`,
    c.valid ? `refused: ${r.problem}` : "taken, and the game refuses it");
}
const slider = readSettings([{ id: "s", type: "slider", label: "S", min: 0, max: 10, step: 0.5 }]).settings[0];
check(valueProblem(slider, 2.5) === null && valueProblem(slider, 2.25) !== null && valueProblem(slider, 11) !== null,
  "a slider takes its steps only", JSON.stringify([valueProblem(slider, 2.5), valueProblem(slider, 2.25)]));

// ---- mods in the fake game ----
let serial = 0;
function mod(main, manifest = {}) {
  const dir = path.join(tmp, `mod${++serial}`);
  fs.mkdirSync(dir, { recursive: true });
  fs.writeFileSync(path.join(dir, "mod.json"), JSON.stringify({ id: `local/case${serial}`, name: "Case", version: "1.0.0",
    license: "MIT", api: "0.1", runtime: "js", entry: "main.js", game: { builds: ["*"] }, ...manifest }));
  fs.writeFileSync(path.join(dir, "main.js"), main);
  return dir;
}
async function run(name, dir, options, body) {
  try {
    const game = new FakeGame({ modDir: dir, ...options });
    await body(game);
  } catch (err) {
    check(false, name, err && err.stack ? err.stack.split("\n").slice(0, 3).join(" / ") : String(err));
  }
}
const texts = (game) => game.logs.map((l) => l.text);
const eq = (a, b) => JSON.stringify(a) === JSON.stringify(b);

const SETTINGS = [
  { id: "on", type: "toggle", label: "On" },
  { id: "size", type: "slider", label: "Size", min: 0, max: 100, step: 5, default: 50 },
  { id: "slot", type: "number", label: "Slot", scope: "save" },
  { id: "key", type: "keybind", label: "Key", default: "F6", scope: "global" },
  { id: "tint", type: "color", label: "Tint", default: "#AABBCC" },
];
await run("settings: get, set, changed by player, mod and save", mod(`
  import settings from "longshot/settings";
  import log from "longshot/log";
  import { update } from "longshot/game";
  settings.changed.on(({ id, by }) => log.info("changed " + id + " by " + by + " = " + JSON.stringify(settings.get(id))));
  log.info(JSON.stringify([settings.get("on"), settings.get("size"), settings.get("key"), settings.get("tint")]));
  let once = false;
  update.on(() => { if (!once) { once = true; settings.set("size", 55); settings.set("size", 60); } });
  try { settings.set("size", 61); } catch (e) { log.info(e.name); }
  try { settings.get("nope"); } catch (e) { log.info(e.name); }
`, { settings: SETTINGS, permissions: ["state.read"] }), {}, async (game) => {   // (update needs state.read)
  await game.frames(1);
  game.setSetting("on", true);
  await game.frames(1);
  game.loadSlot(0);
  await game.frames(1);
  const want = [
    JSON.stringify([false, 50, { key: "F6", pad: null }, "#aabbcc"]), "ArgumentError", "UnknownNameError",
    "changed size by mod = 60", "changed on by player = true", "changed slot by save = 0"];
  check(eq(texts(game), want), "settings: get, set, changed by player, mod and save", JSON.stringify(texts(game)));
  check(game.setting("size") === 60, "settings: the mod's set is kept", String(game.setting("size")));
  let threw = false;
  try {
    game.setSetting("size", 7);
  } catch {
    threw = true;
  }
  check(threw, "settings: setSetting refuses a value off its steps", "taken");
});

await run("timers", mod(`
  import { after, every } from "longshot/time";
  import game from "longshot/game";
  import log from "longshot/log";
  after(1, () => log.info("after 1"));
  const t = every(0.5, () => log.info("every"));
  after(1.2, () => t.off());
  game.after(1, () => log.info("game after 1"));
  const gone = after(0.1, () => log.info("never"));
  gone.off();
  try { after(-1, () => {}); } catch (e) { log.info(e.name); }
`, { permissions: ["state.read"] }), {}, async (game) => {
  game.setState({ mode: "paused" });
  await game.frames(15, { dt: 0.1 });   // (1.5 s of real time, none of game time)
  game.setState({ mode: "play" });
  await game.frames(11, { dt: 0.1 });
  const want = ["ArgumentError", "every", "after 1", "every", "game after 1"];
  check(eq(texts(game), want), "timers: real time, game time, cancelled, in order", JSON.stringify(texts(game)));
});

await run("permissions.request", mod(`
  import permissions from "longshot/permissions";
  import log from "longshot/log";
  permissions.changed.on(({ permission, granted }) => log.info("changed " + permission + " " + granted));
  log.info("has " + permissions.has("storage"));
  permissions.request("storage").then((ok) => log.info("answered " + ok + " " + permissions.has("storage")));
  try { permissions.request("state.write"); } catch (e) { log.info(e.name); }
`, { optionalPermissions: ["storage"] }), {}, async (game) => {
  await game.frames(1);
  check(eq(game.prompts.map((p) => p.permission), ["storage"]), "permissions: a request waits for the player",
    JSON.stringify(game.prompts));
  game.answer(true);
  await game.frames(1);
  const want = ["has false", "ArgumentError", "answered true true", "changed storage true"];
  check(eq(texts(game), want), "permissions: answered, settled the next frame, then changed", JSON.stringify(texts(game)));
});

await run("dev.keep across a hot reload", mod(`
  import dev from "longshot/dev";
  import log from "longshot/log";
  const n = dev.keep("n", () => ({ count: 0 }));
  n.count += 1;
  log.info("count " + n.count + " " + (dev.keep("n", () => null) === n) + " " + dev.enabled());
  dev.reloading.on(({ reason }) => log.info("reloading " + reason));
`), { dev: true }, async (game) => {
  await game.frames(1);
  await game.hotReload({ reason: "files" });
  await game.frames(1);
  const want = ["count 1 true true", "reloading files", "count 2 true true"];
  check(eq(texts(game), want) && game.reloads === 1, "dev: keep across a hot reload, reloading first",
    JSON.stringify(texts(game)));
});

await run("turned off and on while the game runs", mod(`
  import { stopping } from "longshot/lifecycle";
  import { global } from "longshot/storage";
  import { update } from "longshot/game";
  import log from "longshot/log";
  const runs = (global.get("runs") ?? 0) + 1;
  global.set("runs", runs);
  log.info("start " + runs);
  update.on(() => log.info("update"));
  stopping.on(({ reason, mod }) => log.info("stopping " + reason + " " + mod));
`, { permissions: ["state.read", "storage"] }), {}, async (game) => {
  await game.frames(1);
  await game.turnOff();
  const stopped = game.stopped && game.turnedOff;
  await game.turnOn();
  await game.frames(1);
  await game.turnOff({ reason: "dependency", mod: "local/lib" });
  const want = ["start 1", "update", `stopping disabled ${game.manifest.id}`, "start 2", "update", "stopping dependency local/lib"];
  check(eq(texts(game), want) && stopped && game.turnedOff, "lifecycle: stopping, then off; on again afresh, storage kept",
    JSON.stringify(texts(game)));
});

await run("a surface needs its permission", mod(`
  import { Hud, Text, h, mount } from "longshot/ui";
  import log from "longshot/log";
  try { mount(h(Hud, null, h(Text, null, "x"))); } catch (e) { log.info(e.name); }
`), {}, async (game) => {
  await game.frames(1);
  check(eq(texts(game), ["PermissionError"]), "ui: a Hud's mount needs ui.hud", JSON.stringify(texts(game)));
});

// ---- longshot/world's ray: absent as in every game build today, or the test's world when it gives one ----
const RAY = `
  import { has } from "longshot";
  import world from "longshot/world";
  import log from "longshot/log";
  log.info("has " + has("world.ray"));
  try {
    const r = world.ray({ x: 0, y: 2, z: 0 }, { x: 0, y: -8, z: 0 });
    log.info(r === null ? "null" : r.hit + " " + r.position.y + " " + (r.normal && r.normal.y) + " " + r.distance);
  } catch (e) { log.info(e.name + " " + e.feature); }
`;
await run("world.ray absent", mod(RAY, { permissions: ["state.read"] }), {}, async (game) => {
  await game.frames(1);
  check(eq(texts(game), ["has false", "NotAvailableError world.ray"]), "world: ray absent, as on a build without it",
    JSON.stringify(texts(game)));
});
await run("world.ray against the test's floor", mod(RAY, { permissions: ["state.read"] }), {}, async (game) => {
  game.allowRay((from, to) => (to.y < 0 ? { position: { x: 0, y: 0, z: 0 }, normal: { x: 0, y: 1, z: 0 } } : null));
  await game.frames(1);
  check(eq(texts(game), ["has true", "true 0 1 2"]), "world: a hit's place, normal and distance",
    JSON.stringify(texts(game)));
});

// ---- a World's occlude: as the host takes it ("hide" by default, a name, or true and false) ----
await run("World occlude", mod(`
  import { World, Text, h, mount } from "longshot/ui";
  mount(h(World, { at: { x: 0, y: 0, z: -5 } }, h(Text, null, "a")));
  mount(h(World, { at: { x: 0, y: 0, z: -5 }, occlude: "fade" }, h(Text, null, "b")));
  mount(h(World, { at: { x: 0, y: 0, z: -5 }, occlude: false }, h(Text, null, "c")));
  mount(h(World, { at: { x: 0, y: 0, z: -5 }, occlude: "none" }, h(Text, null, "d")));
`, { permissions: ["ui.hud"] }), {}, async (game) => {
  await game.frames(2);
  const modes = game.ui.worlds().map((w) => w.occlude + (w.occluded ? "!" : ""));
  check(eq(modes, ["hide", "fade", "none", "none"]), "ui: World occlude as the host takes it", JSON.stringify(modes));
});

// ---- the content module reads the mod's settings (read only): get, and set refused, as host/modapi/content.c ----
{
  const dir = mod(`
  import log from "longshot/log";
  log.info("entry " + JSON.stringify(globalThis.x ?? null));
`, { settings: [{ id: "hints", type: "toggle", label: "Hints", restart: true }], permissions: ["content.add"], multiplayer: "all",
    content: "content.js" });
  fs.writeFileSync(path.join(dir, "content.js"), `
  import settings from "longshot/settings";
  import log from "longshot/log";
  log.info("content " + JSON.stringify(settings.get("hints")));
  try { settings.set("hints", false); } catch (e) { log.info("set " + e.name); }
`);
  await run("settings in the content module", dir, {}, async (game) => {
    game.setSetting("hints", true);   // (before the start: the content module runs at the first frame)
    await game.frames(1);
    const t = texts(game);
    check(t.includes("content true") && t.includes("set ContextError") && t.includes("entry null"),
      "settings: the content module reads a setting, and cannot set one", JSON.stringify(t));
  });
}

// ---- items.remove: at the call, in play only, never below none; nothing queued ----
await run("items.remove", mod(`
  import items from "longshot/items";
  import log from "longshot/log";
  import { update } from "longshot/game";
  let n = 0;
  update.on(() => {
    if (n++) return;
    log.info("took " + items.remove("Item_Bomb", { count: 3 }) + " " + items.held("Item_Bomb"));
    log.info("took " + items.remove("Item_Bomb", { count: 9 }) + " " + items.held("Item_Bomb"));
    try { items.remove("Item_Bomb", { count: 0 }); } catch (e) { log.info(e.name); }
    try { items.remove("not an item"); } catch (e) { log.info(e.name); }
    log.info("pending " + items.pending());
  });
`, { permissions: ["state.read", "items.read", "items.grant"], multiplayer: "all" }), {}, async (game) => {
  game.enterMap("Field");
  game.setHeld("Item_Bomb", 5);
  await game.frames(2);
  const want = ["took true 2", "took true 0", "ArgumentError", "UnknownNameError", "pending 0"];
  check(eq(texts(game), want) && eq(game.removals, [{ item: "Item_Bomb", count: 3 }, { item: "Item_Bomb", count: 9 }]),
    "items: remove takes at the call, down to none", JSON.stringify([texts(game), game.removals]));
});

// ---- world.travel and player.setAge: taken at the next frame in play, one at a time, as host/modapi/travel.c ----
await run("travel", mod(`
  import world from "longshot/world";
  import player from "longshot/player";
  import log from "longshot/log";
  import { update } from "longshot/game";
  let n = 0;
  update.on(async () => {
    if (n++) return;
    log.info(JSON.stringify(world.destinations()));
    try { world.travel("Nowhere"); } catch (e) { log.info(e.name); }
    try { player.setAge("old"); } catch (e) { log.info(e.name); }
    const replaced = world.travel("B_Child");
    const r = await world.travel("A_Child");
    log.info(JSON.stringify([await replaced, r]));
    log.info(JSON.stringify(await player.setAge("adult")));
    log.info(JSON.stringify(await player.setAge("adult")));
    log.info(JSON.stringify(await world.travel("B_Child")));
  });
`, { permissions: ["state.read", "state.write"], multiplayer: "all" }), {}, async (game) => {
  game.setDestinations([{ child: "A_Child", adult: "A_Adult" }, { child: "B_Child", adult: null }]);
  game.enterMap("Field");
  await game.frames(6);
  const want = [JSON.stringify([{ child: "A_Child", adult: "A_Adult" }, { child: "B_Child", adult: null }]),
    "UnknownNameError", "ArgumentError",
    JSON.stringify([{ done: false, map: null, why: "replaced by a later travel (a mod's, the Debug tab's or the control bridge's)" },
      { done: true, map: "A_Child", why: null }]),
    JSON.stringify({ done: true, map: "A_Child", why: null }), JSON.stringify({ done: true, map: null, why: null }),
    JSON.stringify({ done: false, map: null, why: "this destination has no map for the adult" })];
  check(eq(texts(game), want) && game._state.map === "A_Child" && game._state.age === "adult",
    "world: travel and setAge, one at a time, at the next frame in play", JSON.stringify([texts(game), game.travels]));
});

// ---- rules.skips: the names handed to the game at the frame's end, as host/modapi/rules.c ----
await run("skips", mod(`
  import { skips, remove } from "longshot/rules";
  import log from "longshot/log";
  const a = skips.add({ event: "Ev_First" });
  const b = skips.add({ event: "Ev_Second" });
  try { skips.add({ event: "a b" }); } catch (e) { log.info(e.name); }
  globalThis.drop = () => log.info("removed " + remove(b) + " " + remove(b));
  import { update } from "longshot/game";
  let n = 0;
  update.on(() => { if (++n === 2) globalThis.drop(); });
`, { permissions: ["state.read", "state.write"], multiplayer: "all" }), {}, async (game) => {
  game.enterMap("Field");
  await game.frames(1);
  const first = [game.skips, game.requestEvent("Ev_Second"), game.requestEvent("Ev_Played")];
  await game.frames(2);
  const then = [game.skips, game.requestEvent("Ev_Second"), game.eventsSkipped];
  check(eq(first, [["Ev_First", "Ev_Second"], "skipped", "played"]) && eq(then, [["Ev_First"], "played", ["Ev_Second"]])
    && texts(game).includes("ArgumentError") && texts(game).includes("removed true false"),
    "rules: skips handed to the game, an event skipped, removed", JSON.stringify([first, then, texts(game)]));
});

// ---- world.states, state and setState: the game's flags by the host's table ----
await run("world state", mod(`
  import world from "longshot/world";
  import log from "longshot/log";
  import { update } from "longshot/game";
  let n = 0;
  update.on(() => {
    if (n++) return;
    log.info(String(world.states().includes("openDoorOfTime")));
    log.info(JSON.stringify([world.state("openDoorOfTime"), world.state("trialFire")]));
    log.info(String(world.setState("openDoorOfTime", true)) + " " + String(world.setState("trialFire", true)));
    log.info(JSON.stringify(world.state("openDoorOfTime")));
    try { world.state("nope"); } catch (e) { log.info(e.name); }
  });
`, { permissions: ["state.read", "state.write"], multiplayer: "all" }), {}, async (game) => {
  game.setFlag("Market_Child_TimeTempleDoor_Opened", 0, { kind: "bool" });
  game.enterMap("Field");
  await game.frames(1);
  check(eq(texts(game), ["true", "[false,null]", "true false", "true", "UnknownNameError"])
    && game.flag("Market_Child_TimeTempleDoor_Opened") === 1, "world: a state by its flags, set on", JSON.stringify(texts(game)));
});

// ---- rules.rewards' gifts: an event's give changed by the item, the map and the giver ----
await run("gifts", mod(`
  import { rewards } from "longshot/rules";
  rewards.add({ where: { gives: "Item_Melody_SariaSong" }, give: { item: "Item_Hookshot" } });
  rewards.add({ where: { gives: "Item_Melody_SariaSong", map: "LostWoods" }, give: { item: "Item_Bomb" } });
  rewards.add({ where: { gives: "Item_Bottle_Empty", giver: "00A1B2C3D4E5F607" }, give: { item: "Item_Arrow" } });
`, { permissions: ["state.write"], claims: ["items.rewards"], multiplayer: "all" }), {}, async (game) => {
  await game.frames(1);
  const got = [game.giftFor("Item_Melody_SariaSong", { map: "LostWoods" }), game.giftFor("Item_Melody_SariaSong", { map: "Field" }),
    game.giftFor("Item_Bottle_Empty", { giver: "00a1b2c3d4e5f607" }), game.giftFor("Item_Bottle_Empty"), game.giftFor("Item_Nut")];
  check(eq(got, ["Item_Bomb", "Item_Hookshot", "Item_Arrow", "Item_Bottle_Empty", "Item_Nut"]),
    "rules: an event's give by item, map and giver", JSON.stringify(got));
});

// ---- a function with no result gives null, as the game's adapter does (host/modapi/bindings.c; tests/test_modrt.py) ----
await run("a void function's result", mod(`
  import log from "longshot/log";
  log.info("void " + String(log.info("x")) + " " + typeof log.warn("y"));
`, { permissions: [] }), {}, async (game) => {
  await game.frames(1);
  check(texts(game).includes("void null object"), "values: a function with no result gives null, as in the game",
    JSON.stringify(texts(game)));
});

process.exit(failed ? 1 : 0);
