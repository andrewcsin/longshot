// The game-data rule of mods together in the fake game (lib/together.js, spec 12.5), game-free: which permissions are
// a way off the PC, for a mod's manifest and for a call between two running mods, as host/mod_manifest.c and
// host/modapi/together.c modtogether_has_net take them. (tests/test_mod_tools.py runs it; the game's side is
// tests/test_mods_together.py.)

import { test } from "node:test";
import assert from "node:assert/strict";
import { flowOk, manifestProblems } from "../lib/together.js";

const OUT = ["net:wss://ap.example.org:38281", "net.lan", "ipc", "discord.status", "session"];
const running = (permissions) => ({ isStandIn: false, granted: new Set(permissions), manifest: { permissions } });
const RAW = running(["memory.read"]);

test("every way off the PC refuses what a mod with raw game data sends", () => {
  for (const p of OUT) {
    assert.equal(flowOk(RAW, running([p])), false, p);
    assert.equal(flowOk(running(["state.read"]), running([p])), true, p);
  }
  assert.equal(flowOk(RAW, running(["state.read"])), true);
});

test("a manifest never holds raw game data and a way off the PC together", () => {
  for (const p of OUT) {
    const problems = manifestProblems({ id: "local/x", permissions: ["romfs.read", p] });
    assert.ok(problems.some((s) => s.includes("game data stays on the PC")), p + ": " + problems.join("; "));
  }
});
