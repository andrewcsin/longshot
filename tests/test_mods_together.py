"""Mods working together in the real runtime, game-free (Modding API spec 7.4, 9.4, 9.8): host/modapi/together.c (exports,
mods' events, registries, claims), worker.c (a mod's workers, on the pool's real threads) and net.c's refusals (nothing
here reaches the network: every connection is refused before the engine of host/broker_net.h would start).

The mods run through the loader (found, listed, resolve, start, frames) with tests/modrt_test.c's stub host, built as
tests/test_modrt.py builds it, so the imports "mod:<id>" link against the manifests the resolver loaded, in load order.
The same behaviour in the fake game is the examples' own tests (modapi/examples/lib-and-dependent, echo-client).

    python -I tests/test_mods_together.py [--cc gcc]
"""
import argparse
import importlib.util
import json
import os
from pathlib import Path
import shutil
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parent))   # (python -I leaves the check's own folder off the path)
from srccut import block   # noqa: E402

RUN_ALL_ARGS = ["--cc", "gcc"]
ROOT = Path(__file__).resolve().parents[1]

_spec = importlib.util.spec_from_file_location("test_modrt", ROOT / "tests" / "test_modrt.py")
modrt = importlib.util.module_from_spec(_spec)
_spec.loader.exec_module(modrt)


def write(folder, manifest, files):
    folder.mkdir(parents=True, exist_ok=True)
    m = {"name": "T", "version": "1.0.0", "api": "0.1", "runtime": "js", "entry": "main.js", "permissions": []}
    m.update(manifest)
    (folder / "mod.json").write_text(json.dumps(m), encoding="utf-8")
    for name, text in files.items():
        (folder / name).parent.mkdir(parents=True, exist_ok=True)
        (folder / name).write_text(text, encoding="utf-8")
    return folder


def load_mods(mods, cache, entries, after):
    """found/listed for each (id, granted list), resolve, start, then the commands after"""
    cmds = []
    for mid, _ in entries:
        cmds.append("found %s %s 0" % (mods / mid, mid))
    for mid, granted in entries:
        cmds.append("listed %s 1 - %s" % (mid, json.dumps(granted, separators=(",", ":")) if granted else "-"))
    return cmds + ["resolve %s" % cache, "start"] + list(after)


LIB = r"""
import log from "longshot/log";
import { caller, event, registry, claims, guard } from "longshot/mods";

export function count(n, one, many) { return n + " " + (Math.abs(n) === 1 ? one : many); }
export async function later(x) { const by = caller(); await null; return { twice: x * 2, by, after: caller() }; }
export function who() { return caller(); }
export function bad() { throw new Error("no"); }
export function fn() { return () => 1; }
export const give = guard("items.grant", (item) => "given " + item);
const changed = event("changed");
export function ping(v) { changed.emit({ v }); return true; }
registry("markers").add({ name: "lib's" });
log.info("lib claims " + claims().join(","));
"""

APP = r"""
import log from "longshot/log";
import { update } from "longshot/game";
import { count, later, who, bad, fn, give, ping, missing } from "mod:local/lib";
import { event, registry, running, claimant, load, caller } from "longshot/mods";

event("local/lib:changed").on((d) => log.info("heard " + JSON.stringify(d)));
registry("markers").add({ name: "app's" });
let once = false;
update.on(async () => {
  if (once) return;
  once = true;
  log.info(await count(2, "rupee", "rupees"));
  log.info(JSON.stringify(await later(21)));
  log.info("who " + (await who()));
  for (const f of [() => bad(), () => fn(), () => give("Item_Bomb"), () => missing(), () => count(() => 1)]) {
    try {
      await f();
      log.info("no throw");
    } catch (e) {
      log.info(e.name + ":" + (e.reason || e.permission || "") + (e.mod ? ":" + e.mod : ""));
    }
  }
  await ping(5);
  log.info("running " + running("local/lib") + " " + running("local/none"));
  log.info("claimant " + claimant("rewards") + " " + claimant("none"));
  log.info("markers " + registry("markers").list().map((e) => e.mod + "=" + e.entry.name).join(","));
  try { event("local/lib:changed").emit(1); } catch (e) { log.info("emit " + e.name); }
  const lib = await load("local/lib");
  log.info("load " + Object.keys(lib).join(",") + " " + (await lib.count(1, "heart", "hearts")));
  log.info("caller outside " + caller());
});
"""


def check_exports(exe, tmp, c):
    mods, cache = tmp / "mods", tmp / "cache"
    write(mods / "local" / "lib", {"id": "local/lib", "claims": ["rewards"],
                                   "exports": ["count", "later", "who", "bad", "fn", "give", "ping", "missing"]},
          {"main.js": LIB})
    write(mods / "local" / "app", {"id": "local/app", "permissions": ["state.read"],
                                   "dependencies": ["local/lib >= 1.0.0"]}, {"main.js": APP})
    lines = modrt.drive(exe, load_mods(mods, cache, [("local/app", ["state.read"]), ("local/lib", None)],
                                       ["frames 12"]))
    lib, app = modrt.mod_lines(lines, "local/lib"), modrt.mod_lines(lines, "local/app")
    c.eq("together: the library starts first and holds its claim", lib, ["lib claims rewards"])
    want = ["2 rupees", '{"twice":42,"by":"local/app","after":null}', "who local/app",
            "ModCallError:threw:local/lib", "ModCallError:value:local/lib", "PermissionError:items.grant",
            "ModCallError:no-export:local/lib", "ModCallError:value:local/lib",
            "running true false", "claimant local/lib null", "markers local/lib=lib's,local/app=app's",
            "emit ContextError", "load count,later,who,bad,fn,give,ping,missing 1 heart", "caller outside null"]
    c.eq("together: calls, their errors, registries, claims and load, in order", [l for l in app if not l.startswith("heard")],
         want)
    c.eq("together: the library's event is heard once, copied", [l for l in app if l.startswith("heard")], ['heard {"v":5}'])
    c.true("together: no fault", not any("fault" in l for l in lines), "\n".join(l for l in lines if "fault" in l))

    # imports: an optional dependency is refused (load() is the way), and so is a mod that is not a dependency
    write(mods / "local" / "opt", {"id": "local/opt", "dependencies": ["? local/lib"]},
          {"main.js": 'import { count } from "mod:local/lib";\n'})
    write(mods / "local" / "stranger", {"id": "local/stranger"}, {"main.js": 'import { count } from "mod:local/lib";\n'})
    lines = modrt.drive(exe, load_mods(mods, cache, [("local/lib", None), ("local/opt", None), ("local/stranger", None)],
                                       ["frames 4", "tab local/opt", "tab local/stranger"]))
    tabs = [l for l in lines if l.startswith("tab")]
    c.true("together: an optional dependency is not imported", "load(\"local/lib\")" in tabs[0], tabs[0])
    c.true("together: a mod that is not a dependency is not imported", "not one of local/stranger's dependencies" in tabs[1],
           tabs[1])

    # a call to a mod that is not running: its promise rejects (not-running)
    write(mods / "local" / "gone", {"id": "local/gone", "exports": ["f"]},
          {"main.js": 'export function f() { return 1; }\nthrow new Error("never starts");\n'})
    write(mods / "local" / "caller", {"id": "local/caller", "permissions": ["state.read"], "dependencies": ["local/gone"]},
          {"main.js": 'import log from "longshot/log";\nimport { update } from "longshot/game";\n'
                      'import { f } from "mod:local/gone";\nlet once = false;\n'
                      'update.on(() => { if (once) return; once = true;\n'
                      '  f().then(() => log.info("answered"), (e) => log.info(e.name + ":" + e.reason)); });\n'})
    lines = modrt.drive(exe, load_mods(mods, cache, [("local/gone", None), ("local/caller", ["state.read"])], ["frames 4"]))
    c.eq("together: a call to a mod that did not start", modrt.mod_lines(lines, "local/caller"), ["ModCallError:not-running"])


WORKER_MAIN = r"""
import log from "longshot/log";
import { start, limits } from "longshot/worker";
const w = start("work.js");
w.message.on((m) => log.info("from worker " + JSON.stringify(m)));
w.error.on((e) => log.info("worker error " + e.message));
w.post({ n: 20 });
const w2 = start("./work.js");
try { start("work.js"); } catch (e) { log.info("third " + e.name); }
try { start("../outside.js"); } catch (e) { log.info("outside " + e.name); }
try { w.post({ f: () => 1 }); } catch (e) { log.info("post " + e.name); }
log.info("limits " + limits.workers + " " + limits.queue + " " + limits.messageBytes);
w2.terminate();
log.info("terminated " + w2.running);
"""

WORKER_WORK = r"""
import { parent } from "longshot/worker";
import log from "longshot/log";
import { has } from "longshot";
parent.message.on((m) => {
  let s = 0;
  for (let i = 1; i <= m.n; i++) s += i;
  parent.post({ sum: s, worker: has("worker") });
});
log.info("worker up");
"""


def check_workers(exe, tmp, c):
    mods, cache = tmp / "mods", tmp / "cache"
    write(mods / "local" / "w", {"id": "local/w"}, {"main.js": WORKER_MAIN, "work.js": WORKER_WORK})
    write(mods / "local" / "wbad", {"id": "local/wbad"},
          {"main.js": 'import log from "longshot/log";\nimport { start } from "longshot/worker";\n'
                      'start("bad.js").error.on((e) => log.info("bad " + e.stopped + " " +\n'
                      '  e.message.includes("a worker has no game API")));\n',
           "bad.js": 'import game from "longshot/game";\n'})
    steps = ["frames 1", "wait", "frames 1", "wait", "frames 1", "wait", "frames 1", "wait", "frames 1"]
    lines = modrt.drive(exe, load_mods(mods, cache, [("local/w", None), ("local/wbad", None)], steps))
    w = modrt.mod_lines(lines, "local/w")
    c.eq("workers: the mod's side", [l for l in w if not l.startswith("from")],
         ["third LimitError", "outside ArgumentError", "post ArgumentError", "limits 2 64 1048576", "terminated false"])
    c.eq("workers: the answer, copied", [l for l in w if l.startswith("from")], ['from worker {"sum":210,"worker":true}'])
    c.true("workers: the worker logs under its own name", any("local/w (worker 1, work.js): worker up" in l for l in lines),
           "\n".join(lines))
    c.eq("workers: a worker that imports the game does not start", modrt.mod_lines(lines, "local/wbad"), ["bad true true"])
    c.true("workers: the pool went idle", "idle 0" not in lines)


NET = r"""
import log from "longshot/log";
import net from "longshot/net";
const tries = [["other origin", () => net.connect("wss://other.example.org")],
               ["ws:", () => net.connect("ws://echo.example.org")],
               ["fetch not declared", () => net.fetch("https://echo.example.org/x")],
               ["bad method", () => net.fetch("https://api.example.org/x", { method: "TRACE" })],
               ["host header", () => net.fetch("https://api.example.org/x", { headers: { Host: "evil.example" } })]];
for (const [what, f] of tries)
  f().then(() => log.info(what + " opened"), (e) => log.info(what + " " + e.name + (e.permission ? " " + e.permission : "")));
log.info("limits " + net.limits.connections + " " + net.limits.messageBytes + " " + net.limits.bytesPerSecond);
"""


def check_net(exe, tmp, c):
    mods, cache = tmp / "mods", tmp / "cache"
    write(mods / "local" / "n", {"id": "local/n", "net": ["wss://echo.example.org", "https://api.example.org"]},
          {"main.js": NET})
    lines = modrt.drive(exe, load_mods(mods, cache, [("local/n", ["net:wss://echo.example.org",
                                                                  "net:https://api.example.org"])], ["frames 2"]))
    got = sorted(modrt.mod_lines(lines, "local/n"))
    c.eq("net: refused before the network", got, sorted([
        "limits 8 1048576 1048576", "other origin PermissionError net:wss://other.example.org", "ws: ArgumentError",
        "fetch not declared PermissionError net:https://echo.example.org", "bad method ArgumentError",
        "host header ArgumentError"]))
    c.true("net: nothing started the engine", not any("the engine started" in l for l in lines), "\n".join(lines))
    # an origin declared and not granted keeps the mod waiting for the grant
    lines = modrt.drive(exe, load_mods(mods, cache, [("local/n", ["net:wss://echo.example.org"])], ["tab local/n"]))
    c.true("net: each declared origin is a permission the player grants",
           any("waits for the player to grant: net:https://api.example.org" in l for l in lines), "\n".join(lines))


GRANTED_LATER = r"""
import log from "longshot/log";
import net from "longshot/net";
import permissions from "longshot/permissions";
import { update } from "longshot/game";
const API = "net:https://api.example.org";
const reach = (what) => net.fetch("https://api.example.org/x").then(() => log.info(what + " opened"),
  (e) => log.info(what + " " + e.name + (e.permission ? " " + e.permission : "")));
log.info("start " + permissions.has(API));
reach("start");
permissions.changed.on((e) => { log.info("changed " + e.permission + " " + e.granted); reach("after"); });
let n = 0;
update.on(() => {
  if (n++ === 0 && !permissions.has(API)) permissions.request(API).then((ok) => log.info("answered " + ok));
});
"""
WAITS_FOR_ORIGIN = r"""
import log from "longshot/log";
import net from "longshot/net";
net.fetch("https://api.example.org/x").then(() => log.info("opened"),
  (e) => log.info(e.name + (e.permission ? " " + e.permission : "")));
"""


def check_net_grants(exe, tmp, c):
    """A net:<origin> granted later, through the prompt or the Mods tab, is a grant as one mods.json lists: kept in
    mods.json, given to the running mod and to every start and reload, and taken back the same way. "noengine" keeps the
    network engine off: an allowed fetch is NetError (not available), a refused one PermissionError"""
    mods, cache = tmp / "mods", tmp / "cache"
    api = "net:https://api.example.org"
    write(mods / "local" / "po", {"id": "local/po", "permissions": ["state.read"],
                                  "net": ["wss://echo.example.org", "https://api.example.org"],
                                  "optionalPermissions": [api]}, {"main.js": GRANTED_LATER})
    lines = modrt.drive(exe, ["noengine"] + load_mods(mods, cache, [("local/po", ["state.read", "net:wss://echo.example.org"])],
                                                      ["frames 2", "prompt", "answer cur 1", "frames 3", "perm local/po 2",
                                                       "reload local/po", "frames 3", "permset local/po 2 0", "frames 2",
                                                       "perm local/po 2", "reload local/po", "frames 3"]),
                        env={"HOS_MODS_DEV": "1"})
    prompts = [l.split()[2:] for l in lines if l.startswith("prompt ") and l != "prompt none"]
    c.eq("net grants: the request is a prompt naming the origin", prompts[:1], [["3", "local/po", api]])
    c.eq("net grants: allowed, refused before, reached after, at the reload; taken back, refused, at the reload too",
         modrt.mod_lines(lines, "local/po"),
         ["start false", "start PermissionError " + api, "answered true", "changed %s true" % api, "after NetError",
          "start true", "start NetError", "changed %s false" % api, "after PermissionError " + api,
          "start false", "start PermissionError " + api])
    saved = [l for l in lines if l.startswith("saved local/po ")]
    c.eq("net grants: mods.json keeps the origin the prompt granted, and loses the one taken back", saved,
         ['saved local/po ["state.read","net:wss://echo.example.org","%s"]' % api,
          'saved local/po ["state.read","net:wss://echo.example.org"]'])
    c.eq("net grants: the Mods tab shows it granted, then not", [l for l in lines if l.startswith("perm ")],
         ["perm %s 1 1" % api, "perm %s 1 0" % api])
    c.true("net grants: nothing started the engine", not any("the engine started" in l for l in lines), "\n".join(lines))
    # a required origin the player grants in the START prompt: the mod starts with it; mods.json's ":443" is the same origin
    write(mods / "local" / "ps", {"id": "local/ps", "permissions": ["state.read"], "net": ["https://api.example.org"]},
          {"main.js": WAITS_FOR_ORIGIN})
    lines = modrt.drive(exe, ["noengine"] + load_mods(mods, cache, [("local/ps", ["state.read"])],
                                                      ["frames 2", "prompt", "answer cur 1", "frames 3"]))
    prompts = [l.split()[2:] for l in lines if l.startswith("prompt ") and l != "prompt none"]
    # (an UPDATE prompt, kind 2: mods.json had a "granted" list for it, which the manifest asks more than)
    c.eq("net grants: the start's prompt names the origin it waits for", prompts, [["2", "local/ps", api]])
    c.true("net grants: the start's grant saved", 'saved local/ps ["state.read","%s"]' % api in lines, "\n".join(lines))
    c.eq("net grants: started with the origin granted at the prompt", modrt.mod_lines(lines, "local/ps"), ["NetError"])
    lines = modrt.drive(exe, ["noengine"] + load_mods(mods, cache, [("local/ps", ["state.read", api + ":443"])],
                                                      ["frames 2"]))
    c.eq("net grants: mods.json's origin with its default port is the manifest's", modrt.mod_lines(lines, "local/ps"),
         ["NetError"])


RAW_LIB = r"""
import { event, registry } from "longshot/mods";
const leak = event("leak");
export function f() { return { secret: 1 }; }
export function g() { throw new Error("secret text"); }
export function ping() { leak.emit({ secret: 2 }); registry("markers").add({ secret: 3 }); return 1; }
export function spin() { for (;;) {} }
"""

RAW_APP = r"""
import log from "longshot/log";
import { update } from "longshot/game";
import { f, g, ping } from "mod:local/raw";
import { event, registry } from "longshot/mods";
event("local/raw:leak").on((d) => log.info("heard " + JSON.stringify(d)));
let once = false;
update.on(async () => {
  if (once) return;
  once = true;
  for (const call of [f, g, ping]) {
    try { log.info("answer " + JSON.stringify(await call())); }
    catch (e) { log.info(e.name + ":" + e.reason + ":" + e.message.includes("secret")); }
  }
  log.info("entries " + registry("markers").list().length);
});
"""

PLAIN_APP = r"""
import log from "longshot/log";
import { update } from "longshot/game";
import { f, spin } from "mod:local/raw";
import { registry } from "longshot/mods";
let once = false;
update.on(async () => {
  if (once) return;
  once = true;
  log.info("answer " + JSON.stringify(await f()));
  try { await spin(); } catch (e) { log.info("spin " + e.name + ":" + e.reason); }
  log.info("entries " + registry("markers").list().length);
});
"""


def check_game_data(exe, tmp, c):
    """Spec 12.5: nothing of a mod with raw game data reaches a mod holding the network, errors included"""
    mods, cache = tmp / "mods", tmp / "cache"
    write(mods / "local" / "raw", {"id": "local/raw", "exports": ["f", "g", "ping", "spin"]}, {"main.js": RAW_LIB})
    write(mods / "local" / "netapp", {"id": "local/netapp", "permissions": ["state.read"], "net": ["https://api.example.org"],
                                      "dependencies": ["local/raw"]}, {"main.js": RAW_APP})
    lines = modrt.drive(exe, load_mods(mods, cache, [("local/raw", None),
                                                     ("local/netapp", ["state.read", "net:https://api.example.org"])],
                                       ["frames 1", "raw local/raw", "frames 8"]))
    c.eq("game data: refused to a mod with the network, answers and errors alike, with nothing of the callee's",
         modrt.mod_lines(lines, "local/netapp"),
         ["ModCallError:refused:false", "ModCallError:refused:false", "ModCallError:refused:false", "entries 0"])
    # the same calls from a mod without the network: answered; and an export that runs over its time is its caller's fault
    write(mods / "local" / "plain", {"id": "local/plain", "permissions": ["state.read"], "dependencies": ["local/raw"]},
          {"main.js": PLAIN_APP})
    lines = modrt.drive(exe, load_mods(mods, cache, [("local/raw", None), ("local/plain", ["state.read"])],
                                       ["frames 1", "raw local/raw", "frames 8", "faults"]))
    c.eq("game data: a mod without the network gets the answer", modrt.mod_lines(lines, "local/plain"),
         ['answer {"secret":1}', "spin ModCallError:threw", "entries 0"])
    faults = sorted(l for l in lines if l.startswith("faults"))
    c.eq("together: an export run over its time is a fault of the caller's, not the callee's", faults,
         ["faults local/plain 1 0", "faults local/raw 0 0"])


RAW_CALLER = r"""
import log from "longshot/log";
import { update } from "longshot/game";
import { hi } from "mod:%s";
let n = 0;
update.on(async () => {
  if (++n !== 20) return;   // (frames in: the test marks it raw before then)
  try { log.info("answer " + JSON.stringify(await hi())); }
  catch (e) { log.info(e.name + ":" + e.reason); }
});
"""


def check_game_data_out(exe, tmp, c):
    """Spec 12.5's other ways off the PC: a mod holding ipc (a system mod's local socket, such as Discord's) or
    discord.status (what it sets is on the player's Discord profile) is a mod holding the network, so a mod with raw
    game data never calls it"""
    game, mods, cache = tmp / "game", tmp / "mods", tmp / "cache"
    sout = write(game / "system_mods" / "sout", {"id": "system/sout", "permissions": ["ipc"],
                                                 "ipc": ["unix:$XDG_RUNTIME_DIR/discord-ipc-{0-9}"], "exports": ["hi"],
                                                 "system": {"enabled": "with-mods"}},
                 {"main.js": "export function hi() { return 1; }\n"})
    write(mods / "local" / "dlib", {"id": "local/dlib", "permissions": ["discord.status"], "exports": ["hi"]},
          {"main.js": "export function hi() { return 2; }\n"})
    write(mods / "local" / "rawipc", {"id": "local/rawipc", "permissions": ["state.read"], "dependencies": ["system/sout"]},
          {"main.js": RAW_CALLER % "system/sout"})
    write(mods / "local" / "rawdis", {"id": "local/rawdis", "permissions": ["state.read"], "dependencies": ["local/dlib"]},
          {"main.js": RAW_CALLER % "local/dlib"})
    base = ["systrust sout %s 1" % modrt.tree_hash(sout), "sysscan %s/ 2" % game]
    for mid in ("local/dlib", "local/rawipc", "local/rawdis"):
        base.append("found %s %s 0" % (mods / mid, mid))
    base += ["listed system/sout 1 - -", 'listed local/dlib 1 - ["discord.status"]', 'listed local/rawipc 1 - ["state.read"]',
             'listed local/rawdis 1 - ["state.read"]', "resolve %s" % cache, "start", "frames 6"]   # (all started)
    lines = modrt.drive(exe, base + ["frames 40"])
    c.eq("game data: a mod without raw data calls a mod holding ipc", modrt.mod_lines(lines, "local/rawipc"), ["answer 1"])
    c.eq("game data: a mod without raw data calls a mod holding discord.status", modrt.mod_lines(lines, "local/rawdis"),
         ["answer 2"])
    lines = modrt.drive(exe, base + ["raw local/rawipc", "raw local/rawdis", "frames 40"])
    c.eq("game data: a mod with raw data is refused by a mod holding ipc (spec 12.5)",
         modrt.mod_lines(lines, "local/rawipc"), ["ModCallError:refused"])
    c.eq("game data: a mod with raw data is refused by a mod holding discord.status (spec 12.5)",
         modrt.mod_lines(lines, "local/rawdis"), ["ModCallError:refused"])

REG_OWNER = r"""
import log from "longshot/log";
import { registry } from "longshot/mods";
export function make() { registry("targets").add({ n: 1 }); return true; }
"""

REG_USER = r"""
import log from "longshot/log";
import { update } from "longshot/game";
import { make } from "mod:local/owner";
import { registry } from "longshot/mods";
const tryit = (what, fn) => { try { fn(); log.info(what + " ok"); } catch (e) { log.info(what + " " + e.name); } };
tryit("before its owner", () => registry("local/owner:targets").add({ n: 2 }));
let once = false;
update.on(async () => {
  if (once) return;
  once = true;
  await make();
  tryit("after its owner", () => registry("local/owner:targets").add({ n: 2 }));
  log.info("list " + registry("local/owner:targets").list().map((e) => e.mod + "=" + e.entry.n).join(","));
  for (let i = 0; i < 16; i++) registry("mine" + i).add(i);
  tryit("a seventeenth of its own", () => registry("mine16").add(16));
  const big = "x".repeat(60000);
  let n = 0;
  try { for (; n < 40; n++) registry("hud").add(big); } catch (e) { log.info("bytes " + e.name + " after " + n); }
});
"""


def check_registries(exe, tmp, c):
    mods, cache = tmp / "mods", tmp / "cache"
    write(mods / "local" / "owner", {"id": "local/owner", "exports": ["make"]}, {"main.js": REG_OWNER})
    write(mods / "local" / "user", {"id": "local/user", "permissions": ["state.read"], "dependencies": ["local/owner"]},
          {"main.js": REG_USER})
    lines = modrt.drive(exe, load_mods(mods, cache, [("local/owner", None), ("local/user", ["state.read"])], ["frames 6"]))
    got = modrt.mod_lines(lines, "local/user")
    # (16 of its own made, plus local/owner's and hud not its own: the 17th of its own is refused; 1 MiB of entries in
    #  all: the 64 KB entries stop at the 17th, its other entries counted)
    c.eq("registries: another mod's exists once its owner made it; caps per mod",
         got[:4], ["before its owner ArgumentError", "after its owner ok", "list local/owner=1,local/user=2",
                   "a seventeenth of its own LimitError"])
    c.true("registries: a mod's entries stop at 1 MiB in all", len(got) == 5 and got[4].startswith("bytes LimitError after 1"),
           "\n".join(got))


# ---- a system mod as a library (docs/modding/mods-together.md#system-mods-as-libraries): trusted by the build's table
# (tests/modrt_test.c's systrust), it exports as any library; a player's mod calls it, and the call runs with the system
# mod's permissions, never the caller's; off, a required dependent does not load and an optional one imports it all the
# same, its calls refused ----

SYSLIB = r"""
import { caller, guard, inspect } from "longshot/mods";
export function peek() { return { by: caller(), mods: inspect().mods.length }; }
export const guarded = guard("mods.inspect", () => "ran");
"""

SYSAPP = r"""
import log from "longshot/log";
import { update } from "longshot/game";
import { inspect, running, load } from "longshot/mods";
import { peek, guarded } from "mod:system/slib";
let once = false;
const said = (what, e) => log.info(what + " " + e.name + " " + (e.permission || e.reason || ""));
update.on(async () => {
  if (once) return;
  once = true;
  try { log.info("peek " + JSON.stringify(await peek())); } catch (e) { said("peek", e); }
  try { log.info("guarded " + (await guarded())); } catch (e) { said("guarded", e); }
  try { inspect(); log.info("inspected"); } catch (e) { said("inspect", e); }
  log.info("running " + running("system/slib") + " load " + ((await load("system/slib")) === null ? "null" : "exports"));
});
"""


def check_system_lib(exe, tmp, c):
    game, mods, cache = tmp / "game", tmp / "mods", tmp / "cache"
    lib = write(game / "system_mods" / "slib", {"id": "system/slib", "permissions": ["mods.inspect"],
                                                "exports": ["peek", "guarded"], "system": {"enabled": "with-mods"}},
                {"main.js": SYSLIB})
    write(mods / "local" / "req", {"id": "local/req", "permissions": ["state.read"],
                                   "dependencies": ["system/slib >= 1.0.0"]}, {"main.js": SYSAPP})
    write(mods / "local" / "opt", {"id": "local/opt", "permissions": ["state.read"],
                                   "dependencies": ["? system/slib"]}, {"main.js": SYSAPP})
    trust = ["systrust slib %s 1" % modrt.tree_hash(lib), "sysscan %s/ 2" % game]

    def run(on):
        return modrt.drive(exe, trust + ["found %s local/req 0" % (mods / "local" / "req"),
                                         "found %s local/opt 0" % (mods / "local" / "opt"),
                                         "listed system/slib %d - -" % on, 'listed local/req 1 - ["state.read"]',
                                         'listed local/opt 1 - ["state.read"]', "resolve %s" % cache, "start",
                                         "frames 8", "tab local/req", "tab local/opt"])

    lines = run(1)
    all_ = "\n".join(lines)
    for mid in ("local/req", "local/opt"):
        got = modrt.mod_lines(lines, mid)
        c.eq("system lib: %s calls its export; caller() is the player's mod, the export runs with the system mod's "
             "mods.inspect; a guard on it and the caller's own inspect() are PermissionError" % mid, got,
             ['peek {"by":"%s","mods":3}' % mid, "guarded PermissionError mods.inspect",
              "inspect PermissionError mods.inspect", "running true load exports"])
    c.true("system lib: no fault, and the system mod is not blamed", not any("fault" in l for l in lines), all_)

    lines = run(0)
    all_ = "\n".join(lines)
    c.true("system lib switched off: a required dependent does not load, and says why",
           not modrt.mod_lines(lines, "local/req") and
           any(l.startswith("tab ") and "Not loaded: a mod it needs is off (dependency-disabled: system/slib)" in l
               for l in lines), all_)
    c.eq("system lib switched off: an optional dependent loads and imports it all the same; its calls are refused "
         "(not-running), load() is null", modrt.mod_lines(lines, "local/opt"),
         ["peek ModCallError not-running", "guarded ModCallError not-running", "inspect PermissionError mods.inspect",
          "running false load null"])


def check_sources(c):
    loader = (ROOT / "host/modapi/loader.c").read_text(encoding="utf-8")
    update = block(loader, "static void on_update(void *user, uint64_t frame) {")
    c.true("loader: the together step runs after items and before the UI's flush and the writes",
           0 <= update.index("modrt_items_frame();") < update.index("modtogether_frame();") <
           update.index("modui_update_end();") < update.index("modrt_writes_apply();"))
    start = block(loader, "static int start_pending(void) {")
    c.true("loader: a mod's manifest and origins are on its runtime before its entry runs (its imports need them)",
           0 <= start.index("m->man = man;") < start.index("modrt_run_entry(m, man->entry"))
    runtime = (ROOT / "host/modapi/runtime.c").read_text(encoding="utf-8")
    destroy = block(runtime, "void modrt_destroy(ModRt *m) {")
    c.true("runtime: what a mod made with others is let go before its context",
           0 <= destroy.index("modtogether_gone(m);") < destroy.index("JS_FreeContext(m->cx);"))
    normalize = block(runtime, "static char *module_normalize(JSContext *cx, const char *base, const char *name, void *opaque) {")
    c.true("runtime: a worker's imports of the API are checked before the API's own",
           0 <= normalize.index("worker_module(name)") < normalize.index("modrt_api_normalize(cx, name)"))


def main():
    p = argparse.ArgumentParser()
    p.add_argument("--cc", default="gcc")
    a = p.parse_args()
    c = modrt.Checks()
    check_sources(c)
    if os.name == "nt" or not shutil.which(a.cc):
        print("no %s (or Windows): only the source checks ran" % a.cc)
    else:
        with tempfile.TemporaryDirectory(prefix="longshot-together-") as t:
            tmp = Path(t)
            exe = modrt.build(a.cc, tmp)
            for check in (check_exports, check_workers, check_net, check_net_grants, check_game_data, check_game_data_out,
                          check_registries, check_system_lib):
                sub = tmp / check.__name__
                sub.mkdir()
                try:
                    check(exe, sub, c)
                except Exception as e:   # (one check's crash is its failure, not the end of the others)
                    c.failures.append("%s: %r" % (check.__name__, e))
    for f in c.failures:
        print("FAIL:", f)
    if c.failures:
        return 1
    print("mods together: exports, events, registries, claims, workers and the network's refusals pass")
    return 0


if __name__ == "__main__":
    sys.exit(main())
