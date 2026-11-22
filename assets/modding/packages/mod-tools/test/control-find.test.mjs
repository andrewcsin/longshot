// The running game's discovery file, logs/control.json (lib/game-find.js controlOf), which a confined game can write: the
// dev tools take the bridge's address from it only when it is one of this user's own, a socket under the per-user runtime
// folder (Linux: $XDG_RUNTIME_DIR) or a local named pipe's name (Windows: \\.\pipe\<name>), never a share's path, a file
// elsewhere or a path that climbs out (audit N11). (tests/test_mod_tools.py runs it.)

import { test } from "node:test";
import assert from "node:assert/strict";
import fs from "node:fs";
import os from "node:os";
import path from "node:path";
import { controlOf } from "../lib/game-find.js";

function gameWith(socket) {
  const game = fs.mkdtempSync(path.join(os.tmpdir(), "longshot-control-"));
  fs.mkdirSync(path.join(game, "logs"));
  fs.writeFileSync(path.join(game, "logs", "control.json"), JSON.stringify({ pid: process.pid, socket }));
  return game;
}
const alive = () => true;

test("controlOf: a socket under $XDG_RUNTIME_DIR is taken, anything else is not (Linux)", () => {
  const runtime = fs.mkdtempSync(path.join(os.tmpdir(), "longshot-runtime-"));
  const env = { XDG_RUNTIME_DIR: runtime };
  const saved = process.env.XDG_RUNTIME_DIR;
  process.env.XDG_RUNTIME_DIR = runtime;
  try {
    const own = path.join(runtime, "longshot-dev-0123456789", "control.sock");
    assert.equal(controlOf(gameWith(own), alive, { env, win: false })?.socket, own);
    for (const socket of [path.join(os.homedir(), ".ssh", "agent.sock"), "/run/docker.sock",
      path.join(runtime, "..", "elsewhere", "x.sock"), "relative/control.sock", runtime, "\\\\evil.example\\pipe\\x", ""])
      assert.equal(controlOf(gameWith(socket), alive, { env, win: false }), null, `taken: ${JSON.stringify(socket)}`);
  } finally {
    if (saved === undefined) delete process.env.XDG_RUNTIME_DIR;
    else process.env.XDG_RUNTIME_DIR = saved;
  }
});

test("controlOf: a local named pipe's name is taken, a share's or one that climbs out is not (Windows)", () => {
  const own = "\\\\.\\pipe\\longshot-dev-0123456789";
  assert.equal(controlOf(gameWith(own), alive, { env: {}, win: true })?.socket, own);
  for (const socket of ["\\\\evil.example\\pipe\\x", "\\\\.\\pipe\\..\\C:\\Users\\p\\x", "\\\\.\\pipe\\a\\b", "\\\\.\\pipe\\..",
    "//./pipe/x", "\\\\?\\pipe\\x", "C:\\Users\\p\\x", "\\\\.\\PIPE\\x\\..\\..\\C:", "\\\\.\\pipe\\"])
    assert.equal(controlOf(gameWith(socket), alive, { env: {}, win: true }), null, `taken: ${JSON.stringify(socket)}`);
});
