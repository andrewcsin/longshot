// The Discord status's tests, run with `longshot-mod test` against the fake game (tests/test_modapi_schema.py runs them
// with the example mods'). Two halves:
//   - src/status.ts against golden.json: what the engine's own C said (host/discord_activity.c, oot_area_names.c and
//     discord_rpc.c's activity_now, before the status became this mod) for a table of states: every map's place, hearts,
//     versions, 500-odd templates and 270 whole states, each the same text, byte for byte;
//   - the mod in the fake game: the title, a map, a change of map, hearts, the player's own template, Link gone for 90 s,
//     and set() only when the activity changed. game.presence holds what the host would send Discord
//     (lib/fake-presence.js: Discord's own rules, as host/discord_activity.c applies them).
import fs from "node:fs";
import path from "node:path";
import { fileURLToPath } from "node:url";
import { FakePresence } from "../../../packages/mod-tools/lib/fake-presence.js";
import { activity, areaName, heartsText, lines, utf8, versionParts, text, IN_MAP_MS } from "../src/status.ts";

const here = path.dirname(fileURLToPath(import.meta.url));
const golden = JSON.parse(fs.readFileSync(path.join(here, "golden.json"), "utf8"));

/** What the host makes of the mod's activity, as Discord gets it (the fake game's twin of host/discord_activity.c) */
function sent(a) {
  const p = new FakePresence();
  p._set({ frame: 0 }, a);
  return p.activity;
}
/** golden.json's activity (Discord's JSON) as the fake game's game.presence.activity */
function fromJson(j) {
  const out = {};
  if (j.details !== undefined) out.details = j.details;
  if (j.state !== undefined) out.state = j.state;
  out.largeImage = j.assets.large_image;
  if (j.assets.large_text !== undefined) out.largeText = j.assets.large_text;
  if (j.timestamps) out.startTimestamp = j.timestamps.start;
  return out;
}
/** an options line as host/discord_activity.c discord_lines_line keeps it: a 0x1e a space, cut at a whole letter */
function hostLine(s, size) {
  if (s === null) return null;
  const b = utf8(s.replace(/\x1e/g, " "));
  let n = Math.min(b.length, size - 1);
  while (n && n < b.length && (b[n] & 0xc0) === 0x80) n--;
  return text(b.slice(0, n));
}

const hearts = (q) => q;   // (readability below)
const PLAYER = { life: hearts(11), maxLife: hearts(12), rupees: 120, skulltulas: 12, heartPieces: 2 };

/** The mod started in the fake game on a release candidate's build */
async function started(game, frames = 1) {
  game.setVersion({ longshot: "v3.0.0-rc.7-25-g7a029028" });
  await game.frames(frames);
}

export default {
  // ---- the old engine's table ----

  "every map's place is the engine's": async (game, assert) => {
    for (const [map, place] of golden.areas)
      assert.equal(areaName(map), place, map);
  },

  "hearts, and the version in parts, are the engine's": async (game, assert) => {
    for (const [q, want] of golden.hearts)
      assert.equal(heartsText(q), want, String(q));
    for (const [raw, version, build, commit, release] of golden.versions)
      assert.deepEqual(versionParts(raw), { version, build, commit, release }, raw);
  },

  "every template gives the engine's two lines": async (game, assert) => {
    for (const [template, k, first, second] of golden.lines)
      assert.deepEqual(lines(template, golden.fields[k]), [first, second], `${template} with ${JSON.stringify(golden.fields[k])}`);
  },

  "every whole state gives the activity the engine sent": async (game, assert) => {
    assert.ok(golden.states.length >= 200);
    for (const s of golden.states) {
      const stat = (v) => (s.flagsRead && v >= 0 ? v : null);
      const now = {
        map: s.map, inMap: s.linkSeen, age: s.flagsRead ? s.age : null,
        life: stat(s.life), maxLife: stat(s.maxLife), rupees: stat(s.rupees), skulltulas: stat(s.skulltulas),
        heartPieces: stat(s.heartPieces), version: s.version,
        options: { text: hostLine(s.text, 512), image: hostLine(s.image, 260), imageText: hostLine(s.imageText, 256),
          gameStarted: 1700000000 },
      };
      assert.deepEqual(sent(activity(now)), fromJson(s.activity), JSON.stringify(s).slice(0, 400));
    }
  },

  // ---- the mod in the fake game ----

  "is a system mod, and holds presence": async (game, assert) => {
    assert.equal(game.system, true);
    assert.ok(game.granted.has("presence") && game.granted.has("state.read"));
  },

  "on the title: the version, the picture's hover text, the time played from the game's start": async (game, assert) => {
    game.presence.setOptions({ gameStarted: 1712345678 });
    await started(game);
    assert.deepEqual(game.presence.activity, { details: "v3.0.0 RC7", largeImage: "longshot", largeText: "Longshot v3.0.0 RC7",
      startTimestamp: 1712345678 });
  },

  "in a map: the place and his age over his hearts, tokens and pieces": async (game, assert) => {
    await started(game);
    game.enterMap("KakarikoVillage_Adult", { age: "adult" }).setPlayer(PLAYER);
    await game.frames(2);   // (the map loaded: at once, not at the next look)
    assert.equal(game.presence.activity.details, "Kakariko Village - Adult");
    assert.equal(game.presence.activity.state, "❤️ 2.75/3 · 🕷️ 12 · 💗 2");
  },

  "a map change: the new place, from the map loaded": async (game, assert) => {
    await started(game);
    game.enterMap("KokiriForest_Child", { age: "child" }).setPlayer({ life: 12, maxLife: 12, rupees: 0 });
    await game.frames(2);
    assert.equal(game.presence.activity.details, "Kokiri Forest - Child");
    assert.equal(game.presence.activity.state, "❤️ 3/3");   // (no tokens or pieces known: left out, with their dots)
    game.enterMap("WaterTemple_MQ", { age: "adult" });
    await game.frames(2);
    assert.equal(game.presence.activity.details, "Water Temple (Master Quest) - Adult");
  },

  "hearts lost: the status follows within a look (2 s)": async (game, assert) => {
    await started(game);
    game.enterMap("HyruleField_Adult", { age: "adult" }).setPlayer(PLAYER);
    await game.frames(2);
    game.setPlayer({ life: 2 });
    await game.frames(150, { dt: 1 / 60 });   // (2.5 s)
    assert.equal(game.presence.activity.state, "❤️ 0.5/3 · 🕷️ 12 · 💗 2");
  },

  "Link gone (the title): the place for 90 s more, then the version, as the engine's": async (game, assert) => {
    await started(game);
    game.enterMap("GoronCity_Child", { age: "child" }).setPlayer(PLAYER);
    await game.frames(2);
    game.toTitle();
    await game.frames(80, { dt: 1 });
    assert.equal(game.presence.activity.details, "Goron City - Child");
    await game.frames(14, { dt: 1 });
    assert.ok(IN_MAP_MS === 90000);
    assert.equal(game.presence.activity.details, "v3.0.0 RC7");
    assert.equal(game.presence.activity.state, undefined);
  },

  "the player's own template and picture, from longshot_options.ini": async (game, assert) => {
    game.presence.setOptions({ text: "{map}{break}{rupees} rupees", image: "https://example.org/a.png", imageText: "" });
    await started(game);
    game.enterMap("ZoraRiver_Child", { age: "child" }).setPlayer(PLAYER);
    await game.frames(2);
    assert.deepEqual(game.presence.activity, { details: "ZoraRiver_Child", state: "120 rupees",
      largeImage: "https://example.org/a.png", startTimestamp: 1700000000 });
  },

  "set() only when the activity changed: nothing new for 10 s of the same": async (game, assert) => {
    await started(game);
    game.enterMap("LostWood_Child", { age: "child" }).setPlayer(PLAYER);
    await game.frames(2);
    const calls = game.presence.calls.length;
    await game.frames(10, { dt: 1 });
    assert.equal(game.presence.calls.length, calls);
    assert.ok(game.presence.calls.every((c) => c.op === "set"));
  },
};
