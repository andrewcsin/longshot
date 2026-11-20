// The Discord status's tests, run with `longshot-mod test` against the fake game (tests/test_modapi_schema.py runs them
// with the example mods'). Three parts:
//   - src/status.ts and src/discord.ts against golden.json: what the engine's own C said (host/discord_activity.c,
//     oot_area_names.c and discord_rpc.c, before the status became this mod) for a table of states: every map's place,
//     hearts, versions, 500-odd templates and 270 whole states, each the same activity, byte for byte;
//   - the mod against a fake Discord: game.ipc (lib/fake-ipc.js) puts a program at Discord's endpoint that speaks its
//     IPC (the handshake answered by Ready, SET_ACTIVITY answered, Ping, Close), as a Discord client on the PC would;
//   - its settings: the switch, the texts, and a player's old longshot_options.ini lines carried over once.
import fs from "node:fs";
import path from "node:path";
import { fileURLToPath } from "node:url";
import { activity, areaName, heartsText, lines, utf8, versionParts, text } from "../src/status.ts";
import { Frames, discordActivity, frame, imageOk, line, setActivity } from "../src/discord.ts";

const here = path.dirname(fileURLToPath(import.meta.url));
const golden = JSON.parse(fs.readFileSync(path.join(here, "golden.json"), "utf8"));
const APP = "1570559772111933578";   // (discord_rpc.c's LONGSHOT_DISCORD_APP_ID_DEFAULT)
const FIRST = "unix:$XDG_RUNTIME_DIR/discord-ipc-0";

/** an options line as host/discord_activity.c discord_lines_line kept it: a 0x1e a space, cut at a whole letter */
function hostLine(s, size) {
  if (s === null) return null;
  const b = utf8(s.replace(/\x1e/g, " "));
  let n = Math.min(b.length, size - 1);
  while (n && n < b.length && (b[n] & 0xc0) === 0x80) n--;
  return text(b.slice(0, n));
}

const PLAYER = { life: 11, maxLife: 12, rupees: 120, skulltulas: 12, heartPieces: 2 };

/**
 * A fake Discord client at an endpoint: the handshake answered by Ready (unless ready: false), each SET_ACTIVITY
 * answered; what the mod sent kept with the game's time (s) it came at. stop() is Discord quitting.
 */
function fakeDiscord(game, endpoint = FIRST, { ready = true } = {}) {
  const d = { handshakes: [], activities: [], pongs: [], conns: [] };
  const listening = game.ipc.listen(endpoint, (conn) => {
    d.conns.push(conn);
    const f = new Frames();
    conn.on("data", (bytes) => {
      for (const fr of f.push(bytes)) {
        const j = JSON.parse(fr.json);
        if (fr.op === 0) {
          d.handshakes.push({ time: game.time, json: j });
          if (ready) conn.send(frame(1, JSON.stringify({ cmd: "DISPATCH", evt: "READY", data: { v: 1 } })));
        } else if (fr.op === 1) {
          d.activities.push({ time: game.time, json: j });
          conn.send(frame(1, JSON.stringify({ cmd: "SET_ACTIVITY", nonce: j.nonce, evt: null, data: {} })));
        } else if (fr.op === 4) {
          d.pongs.push(fr.json);
        }
      }
    });
  });
  d.last = () => d.activities.length ? d.activities[d.activities.length - 1].json.args.activity : null;
  d.stop = () => {
    listening.close();
    for (const c of d.conns) c.close();
  };
  return d;
}

/** The mod started in the fake game on a release candidate's build */
async function started(game, frames = 1) {
  game.setVersion({ longshot: "v3.0.0-rc.7-25-g7a029028" });
  await game.frames(frames);
}
/** s seconds of game frames, one a second */
const seconds = (game, s) => game.frames(s, { dt: 1 });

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

  "every whole state gives the activity the engine sent Discord": async (game, assert) => {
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
      assert.deepEqual(discordActivity(activity(now)), s.activity, JSON.stringify(s).slice(0, 400));
    }
  },

  "Discord's rules: 128 bytes at a whole letter, a line under 2 left out, the picture checked, JSON escaped": async (game, assert) => {
    assert.equal(utf8(line("é".repeat(100))).length, 128);
    assert.equal(line("a" + "é".repeat(64)), "a" + "é".repeat(63));   // (129 bytes: cut back to a whole letter)
    assert.ok(imageOk("longshot") && imageOk("a_b-9") && imageOk("https://example.org/a.png"));
    assert.ok(!imageOk("") && !imageOk("x".repeat(33)) && !imageOk("https://") && !imageOk("https://a b")
      && !imageOk('https://a"b') && !imageOk("https://a\\b") && !imageOk("https://" + "a".repeat(249)) && !imageOk("a.b"));
    const a = { details: "x", state: "a \"quoted\" \\ line\u0001", largeImage: "nope!", largeText: "", startTimestamp: 5 };
    const json = setActivity(a, 7, 99);
    assert.deepEqual(JSON.parse(json), { cmd: "SET_ACTIVITY", nonce: "7", args: { pid: 99, activity: {
      state: "a \"quoted\" \\ line\u0001", timestamps: { start: 5 }, assets: { large_image: "longshot" } } } });
    assert.deepEqual(JSON.parse(setActivity(null, 8, 99)), { cmd: "SET_ACTIVITY", nonce: "8", args: { pid: 99 } });
    const f = frame(1, "{\"é\":1}");
    assert.deepEqual([...f.slice(0, 8)], [1, 0, 0, 0, 8, 0, 0, 0]);   // (op, then the JSON's bytes, both u32 LE)
    const fr = new Frames();
    assert.deepEqual(fr.push(f.slice(0, 5)), []);
    assert.deepEqual(fr.push(f.slice(5)), [{ op: 1, json: "{\"é\":1}" }]);
    assert.equal(new Frames().push(Uint8Array.from([1, 0, 0, 0, 0, 0, 2, 0])), null);   // (a frame past 64 KiB)
  },

  // ---- the mod and a fake Discord ----

  "is a system mod that starts in every game, and holds ipc": async (game, assert) => {
    assert.equal(game.system, true);
    assert.equal(game.manifest.system.enabled, "always");
    assert.ok(game.granted.has("ipc") && game.granted.has("state.read"));
  },

  "the handshake: v1 and the application's id, on Discord's first endpoint": async (game, assert) => {
    const d = fakeDiscord(game);
    await started(game);
    assert.equal(d.handshakes.length, 1);
    assert.deepEqual(d.handshakes[0].json, { v: 1, client_id: APP });
    assert.ok(game.logs.some((l) => l.text === `Discord: connected (application ${APP})`));
  },

  "on the title: SET_ACTIVITY with a nonce, the game's pid, the version and the time played from the start": async (game, assert) => {
    game.gameStarted = 1712345678;
    const d = fakeDiscord(game);
    await started(game);
    assert.equal(d.activities.length, 1);
    const j = d.activities[0].json;
    assert.equal(j.cmd, "SET_ACTIVITY");
    assert.equal(j.nonce, "1");
    assert.equal(j.args.pid, 4242);   // (the fake game's ipc.pid)
    assert.deepEqual(j.args.activity, { details: "v3.0.0 RC7", timestamps: { start: 1712345678 },
      assets: { large_image: "longshot", large_text: "Longshot v3.0.0 RC7" } });
  },

  "in a map: the place and his age over his hearts, tokens and pieces, 15 s after the first": async (game, assert) => {
    const d = fakeDiscord(game);
    await started(game);
    game.enterMap("KakarikoVillage_Adult", { age: "adult" }).setPlayer(PLAYER);
    await seconds(game, 13);
    assert.equal(d.activities.length, 1, "a change is held back until 15 s after the last send");
    await seconds(game, 3);
    assert.equal(d.activities.length, 2);
    assert.ok(d.activities[1].time >= 15 && d.activities[1].time <= 16.5, String(d.activities[1].time));
    assert.equal(d.last().details, "Kakariko Village - Adult");
    assert.equal(d.last().state, "❤️ 2.75/3 · 🕷️ 12 · 💗 2");
  },

  "the rate: never more often than one in 15 s, whatever changes; a change after a quiet spell goes at once": async (game, assert) => {
    const d = fakeDiscord(game);
    await started(game);
    game.enterMap("HyruleField_Adult", { age: "adult" }).setPlayer(PLAYER);
    for (let s = 0; s < 70; s++) {
      game.setPlayer({ life: 4 + (s % 8) });   // (a change every second: the hearts the status shows)
      await seconds(game, 1);
    }
    const times = d.activities.map((a) => a.time);
    assert.ok(times.length >= 4 && times.length <= 6, JSON.stringify(times));
    for (let i = 1; i < times.length; i++)
      assert.ok(times[i] - times[i - 1] >= 15, JSON.stringify(times));
    await seconds(game, 20);   // (quiet: nothing new)
    const before = d.activities.length;
    game.setPlayer({ life: 2 });
    await seconds(game, 3);   // (within a look, 2 s)
    assert.equal(d.activities.length, before + 1);
    assert.equal(d.last().state, "❤️ 0.5/3 · 🕷️ 12 · 💗 2");
  },

  "the keep-alive: the same activity again every 60 s, and nothing else": async (game, assert) => {
    const d = fakeDiscord(game);
    await started(game);
    await seconds(game, 130);
    assert.deepEqual(d.activities.map((a) => Math.round(a.time / 10) * 10), [0, 60, 120]);
    assert.deepEqual(d.activities[2].json.args.activity, d.activities[0].json.args.activity);
    assert.deepEqual(d.activities.map((a) => a.json.nonce), ["1", "2", "3"]);
  },

  "no Discord: one sweep every 15 s of discord-ipc-0 to 9 and Flatpak's and Snap's, nothing else": async (game, assert) => {
    await started(game);
    await game.frames(60);   // (a sweep: one attempt after another)
    const first = game.ipc.attempts.map((a) => a.endpoint);
    assert.equal(first.length, 31, JSON.stringify(first));   // (30 of $XDG_RUNTIME_DIR's, and the pipe once: not on Linux)
    assert.equal(first[0], FIRST);
    assert.equal(first[1], "unix:$XDG_RUNTIME_DIR/app/com.discordapp.Discord/discord-ipc-0");
    assert.equal(first[2], "unix:$XDG_RUNTIME_DIR/snap.discord/discord-ipc-0");
    assert.equal(first[29], "unix:$XDG_RUNTIME_DIR/snap.discord/discord-ipc-9");
    assert.equal(first[30], "pipe:discord-ipc-0");
    assert.ok(!first.some((e) => e.includes("$TMPDIR") || e.includes("/tmp/")), "only the first base that is set");
    await seconds(game, 12);
    assert.equal(game.ipc.attempts.length, 31, "nothing between sweeps");
    await seconds(game, 5);
    await game.frames(60);
    assert.equal(game.ipc.attempts.length, 61, "the next sweep, 15 s on, without the pipe");
    assert.ok(game.logs.filter((l) => l.text.startsWith("Discord: no Discord client")).length === 1, "said once");
  },

  "Flatpak's Discord, on discord-ipc-1, is found": async (game, assert) => {
    const d = fakeDiscord(game, "unix:$XDG_RUNTIME_DIR/app/com.discordapp.Discord/discord-ipc-1");
    await started(game, 20);
    assert.equal(d.handshakes.length, 1);
    assert.equal(d.activities.length, 1);
  },

  "$XDG_RUNTIME_DIR not set: $TMPDIR's, as discord_rpc.c chose": async (game, assert) => {
    game.ipc.unset("$XDG_RUNTIME_DIR");
    const d = fakeDiscord(game, "unix:$TMPDIR/snap.discord/discord-ipc-0");
    await started(game, 20);
    assert.equal(d.activities.length, 1);
  },

  "neither set: /tmp's": async (game, assert) => {
    game.ipc.unset("$XDG_RUNTIME_DIR").unset("$TMPDIR");
    const d = fakeDiscord(game, "unix:/tmp/discord-ipc-2");
    await started(game, 40);
    assert.equal(d.activities.length, 1);
  },

  "on Windows: Discord's pipe": async (game, assert) => {
    game.ipc.platform = "windows";
    const d = fakeDiscord(game, "pipe:discord-ipc-0");
    await started(game, 20);
    assert.equal(d.activities.length, 1);
  },

  "an endpoint that does not answer the handshake within 2 s is left for the next": async (game, assert) => {
    const mute = fakeDiscord(game, FIRST, { ready: false });
    const d = fakeDiscord(game, "unix:$XDG_RUNTIME_DIR/discord-ipc-1");
    await started(game);
    await seconds(game, 3);
    await game.frames(20);
    assert.equal(mute.handshakes.length, 1);
    assert.equal(mute.activities.length, 0);
    assert.equal(d.activities.length, 1);
  },

  "Discord restarting: the connection ends, the mod tries again 15 s on and says it all again": async (game, assert) => {
    const d = fakeDiscord(game);
    await started(game);
    game.enterMap("ZoraRiver_Child", { age: "child" }).setPlayer(PLAYER);
    await seconds(game, 20);
    d.stop();   // (Discord quits)
    await seconds(game, 5);
    const again = fakeDiscord(game);
    await seconds(game, 9);
    assert.equal(again.handshakes.length, 0, "no try before the 15 s are up");
    await seconds(game, 3);
    await game.frames(5);
    assert.equal(again.handshakes.length, 1);
    assert.equal(again.activities.length, 1);
    assert.equal(again.last().details, "Zora's River - Child");
    assert.ok(game.logs.some((l) => l.text.startsWith("Discord: Discord closed the connection")));
  },

  "a Ping is answered with a Pong of its own payload; a Close ends it": async (game, assert) => {
    const d = fakeDiscord(game);
    await started(game);
    d.conns[0].send(frame(3, "{\"ping\":7}"));
    await game.frames(2);
    assert.deepEqual(d.pongs, ["{\"ping\":7}"]);
    d.conns[0].send(frame(2, "{\"code\":1000}"));
    await game.frames(2);
    assert.ok(d.conns[0].closed, "the mod closed it");
    await seconds(game, 16);
    await game.frames(5);
    assert.equal(d.handshakes.length, 2, "and connected again 15 s on");
  },

  "Link gone (the title): the place for 90 s more, then the version, as the engine's": async (game, assert) => {
    const d = fakeDiscord(game);
    await started(game);
    game.enterMap("GoronCity_Child", { age: "child" }).setPlayer(PLAYER);
    await seconds(game, 16);
    assert.equal(d.last().details, "Goron City - Child");
    game.toTitle();
    await seconds(game, 70);
    assert.equal(d.last().details, "Goron City - Child");
    await seconds(game, 40);
    assert.equal(d.last().details, "v3.0.0 RC7");
    assert.equal(d.last().state, undefined);
  },

  // ---- its settings ----

  "the switch off: no connection tried at all; on: it connects": async (game, assert) => {
    const d = fakeDiscord(game);
    game.setSetting("enabled", false);
    await started(game);
    await seconds(game, 40);
    assert.equal(game.ipc.attempts.length, 0);
    game.setSetting("enabled", true);
    await game.frames(3);
    assert.equal(d.activities.length, 1);
    game.setSetting("enabled", false);
    await game.frames(2);
    assert.ok(d.conns[0].closed, "off again: the connection closed");
  },

  "a player's old discord_status=0 is carried over, once": async (game, assert) => {
    game.optionsFile.discord_status = "0";
    const d = fakeDiscord(game);
    await started(game);
    assert.equal(game.setting("enabled"), false);
    await seconds(game, 20);
    assert.equal(d.handshakes.length, 0);
    game.setSetting("enabled", true);   // (the player turns it on in the Mods tab: the store wins from now on)
    game._migrateSettings();
    assert.equal(game.setting("enabled"), true);
  },

  "the player's old texts and picture are carried over, and used": async (game, assert) => {
    game.optionsFile.discord_text = "{map}{break}{rupees} rupees";
    game.optionsFile.discord_image = "https://example.org/a.png";
    game.optionsFile.discord_image_text = "";
    const d = fakeDiscord(game);
    await started(game);
    game.enterMap("ZoraRiver_Child", { age: "child" }).setPlayer(PLAYER);
    await seconds(game, 16);
    assert.deepEqual(d.last(), { details: "ZoraRiver_Child", state: "120 rupees", timestamps: { start: 1700000000 },
      assets: { large_image: "https://example.org/a.png" } });
  },

  "a text changed in the Mods tab is sent (within 15 s of the last)": async (game, assert) => {
    const d = fakeDiscord(game);
    await started(game);
    await seconds(game, 20);
    game.setSetting("text", "Somewhere{break}{version}");
    await game.frames(3);
    assert.equal(d.last().details, "Somewhere");
    assert.equal(d.last().state, "v3.0.0");
  },

  "another application id: connected again with it; not digits: the status stays off": async (game, assert) => {
    const d = fakeDiscord(game);
    await started(game);
    game.setSetting("appId", "123");
    await seconds(game, 16);
    await game.frames(3);
    assert.equal(d.handshakes[d.handshakes.length - 1].json.client_id, "123");
    game.setSetting("appId", "abc");
    await seconds(game, 40);
    assert.equal(d.handshakes.length, 2);
    assert.ok(game.logs.some((l) => l.text.startsWith("Discord: no application id")));
  },
};
