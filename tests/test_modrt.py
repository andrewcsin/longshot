"""The script runtime of script mods (host/modapi/): one QuickJS-ng runtime per mod, its budgets and faults, the prelude's
language cuts, the adapter's conversions of the value model, and the loader over folders and packages made here. Game-free:
tests/modrt_test.c stands in for the host, the frame phases and the game (the scripted game takes the place of
host/modapi/services_game.c), driven line by line.

The API is reached by import only ("longshot", "longshot/game"...: host modules made from the frozen API objects; no
global), so every script here imports what it uses (API_IMPORTS). The example mod assets/modding/examples/heart-log runs here in
the real runtime, through the loader, with the scenarios of its own tests against the fake game
(assets/modding/examples/heart-log/test/hearts.test.ts): the same mod passes the same checks in both. It is written in
TypeScript, src/main.ts, which the game compiles itself (host/modapi/ts.c) when this runtime is built with the game's
compiler, host/ts's library (python -I scripts/longshot_ts.py build, or LONGSHOT_TS_A / --ts-lib naming one); without it
those checks say so, the summary names what was not checked, and --require-ts (for a CI run that builds the library)
makes that a failure before anything is built. On Linux only (RUN_ALL_SKIP): run by hand where it cannot run (Windows, no
compiler) it says why and exits 2, never 0.

    python -I tests/test_modrt.py [--cc gcc] [--ts-lib FILE] [--require-ts]
"""
import argparse
import json
import os
import re
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import time
import zipfile

RUN_ALL_ARGS = ["--cc", "{cc}"]
RUN_ALL_SKIP = {"windows": "the runtime's test host (tests/modrt_test.c) links the POSIX way (-ldl, -lpthread, --wrap): "
                           "checked on Linux; Windows builds the same sources into the game"}
ROOT = Path(__file__).resolve().parents[1]
QJS = ROOT / "third_party/quickjs-ng"
# (the RomFS's layers and its .zs files, as the game has them: host/romfs_layers.c and host/zs.c over zstd's decoder, built
#  in with a hos.h of the test's, its log modrt_test.c's; tests/test_mods_packs.py builds the same decoder)
ZSTD = ROOT / "third_party/zstd/lib"
ZSTD_SOURCES = ["common/debug.c", "common/entropy_common.c", "common/error_private.c", "common/fse_decompress.c",
                "common/xxhash.c", "common/zstd_common.c", "decompress/huf_decompress.c", "decompress/zstd_ddict.c",
                "decompress/zstd_decompress.c", "decompress/zstd_decompress_block.c"]
ROM_HOS_H = ("#pragma once\n#include <stddef.h>\n#include <stdint.h>\nvoid hos_log_at(int level, const char *fmt, ...);\n"
             "#define hos_log(...) hos_log_at(1, __VA_ARGS__)\n")
# (longshot/content's read built with small parts, a small bound on its answers not yet taken and a small cap on a map's
#  placements, so a made-up map of a few KB is delivered in many parts, waits for the frames that take them, and passes it)
CONTENT_READ_SIZES = ["-DMODREAD_PART=256", "-DMODREAD_PENDING=512", "-DMODREAD_PLACED_MAX=6000"]
EXAMPLE = ROOT / "assets/modding/examples/heart-log"
# (the game's TypeScript compiler, host/ts, when scripts/longshot_ts.py build made it: linked in as nx2/build.py links it)
TS_LIB = Path(os.environ.get("LONGSHOT_TS_A") or ROOT / "host/ts/lib/linux/liblongshot_ts.a")   # (--ts-lib, in main)
TS_NATIVE = ["-lgcc_s", "-lutil", "-lrt", "-lpthread", "-lm", "-ldl", "-lc"]   # (scripts/longshot_ts.py NATIVE_LIBS)


def build(cc, out, extra=()):
    """modrt_test, built in out; extra: more flags for the runtime's own sources and the link (a sanitizer)"""
    exe = out / ("modrt_test" + (".exe" if os.name == "nt" else ""))
    objs = []
    for name in ("longshot_quickjs.c", "libregexp.c", "libunicode.c", "dtoa.c"):   # (as nx2/build.py compiles them)
        obj = out / (name[:-2] + ".o")
        subprocess.run([cc, "-c", "-O1", "-w", "-D_GNU_SOURCE", "-DQUICKJS_NG_BUILD", "-funsigned-char", str(QJS / name),
                        "-o", str(obj)], check=True)
        objs.append(str(obj))
    # (stb_vorbis, the mods' sounds' Ogg Vorbis decoder, as nx2/build.py compiles it: STB_VORBIS_FLAGS)
    obj = out / "stb_vorbis.o"
    subprocess.run([cc, "-c", "-O1", "-w", "-DSTB_VORBIS_NO_STDIO", "-DSTB_VORBIS_NO_PUSHDATA_API",
                    str(ROOT / "third_party/stb_vorbis/stb_vorbis.c"), "-o", str(obj)], check=True)
    objs.append(str(obj))
    miniz = ["-DMINIZ_NO_ARCHIVE_WRITING_APIS=", "-DMINIZ_NO_DEFLATE_APIS", "-DMINIZ_NO_ZLIB_APIS", "-DMINIZ_NO_STDIO",
             "-DMINIZ_NO_TIME"]
    # (storage.c files and threads through the Windows API: host/posix's, compiled apart so nothing else sees its windows.h)
    # (dev.c's watcher thread too: dev mode's file watch; worker.c's pool and the network engine, host/broker_net.c, take
    #  their threads and locks from the same windows.h; content.c walks and moves the content stage's folders with it,
    #  content_read.c takes its reader thread from it (longshot/content's read), files.c its own (longshot/files'
    #  reads), and audio_mix.c's decoding thread, the mods' sounds, takes its thread from it too)
    rom = out / "rom_src"
    rom.mkdir()
    (rom / "hos.h").write_text(ROM_HOS_H, encoding="utf-8")
    for name in ("zs.c", "romfs_layers.c"):
        (rom / name).write_bytes((ROOT / "host" / name).read_bytes())
        obj = out / (name[:-2] + ".o")
        subprocess.run([cc, "-c", "-std=gnu11", "-O1", "-D_GNU_SOURCE", "-Wall", "-I", str(ROOT / "host" / "posix"), "-I",
                        str(ROOT / "host"), "-I", str(ZSTD), str(rom / name), "-o", str(obj)], check=True)
        objs.append(str(obj))
    for f in ZSTD_SOURCES:
        obj = out / ("zstd_" + Path(f).stem + ".o")
        subprocess.run([cc, "-c", "-O1", "-w", "-DZSTD_DISABLE_ASM", "-DZSTD_LEGACY_SUPPORT=0", "-DZSTD_MULTITHREAD=0",
                        "-I", str(ZSTD), str(ZSTD / f), "-o", str(obj)], check=True)
        objs.append(str(obj))
    for name, src in (("storage.o", "host/modapi/storage.c"), ("dev.o", "host/modapi/dev.c"),
                      ("win32_posix.o", "host/posix/win32_posix.c"), ("worker.o", "host/modapi/worker.c"),
                      ("ui_images.o", "host/modapi/ui_images.c"),
                      ("broker_net.o", "host/broker_net.c"), ("content.o", "host/modapi/content.c"),
                      ("content_read.o", "host/modapi/content_read.c"), ("files.o", "host/modapi/files.c"),
                      ("audio_mix.o", "host/modapi/audio_mix.c"), ("ts.o", "host/modapi/ts.c")):
        obj = out / name
        subprocess.run([cc, "-c", "-std=gnu11", "-O1", "-D_GNU_SOURCE", "-w" if "posix" in src else "-Wall"] +
                       (["-DLONGSHOT_TS"] if TS_LIB.is_file() and name == "ts.o" else []) +
                       (CONTENT_READ_SIZES if name == "content_read.o" else []) + [
                        "-I", str(ROOT / "host" / "posix"), "-I", str(ROOT / "host"), "-I", str(ROOT / "host" / "modapi"),
                        "-I", str(QJS), "-I", str(ROOT / "third_party" / "stb_vorbis"), str(ROOT / src), "-o", str(obj)], check=True)
        objs.append(str(obj))
    srcs = ["tests/modrt_test.c", "host/modapi/runtime.c", "host/modapi/bindings.c", "host/modapi/services.c",
            "host/modapi/loader.c", "host/modapi/writes.c", "host/modapi/ui.c", "host/modapi/ui_module.c",
            "host/modapi/settings.c", "host/modapi/perms.c", "host/modapi/timers.c",
            "host/modapi/input.c", "host/modapi/camera.c", "host/modapi/claims.c", "host/modapi/world.c",
            "host/modapi/rules.c", "host/modapi/actors.c", "host/modapi/spawn.c", "host/modapi/travel.c", "host/modapi/attach.c", "host/modapi/game_events.c", "host/modapi/gfx.c",
            "host/modapi/gfx_world.c",
            "host/modapi/recipes.c", "host/modapi/together.c", "host/modapi/net.c", "host/modapi/inspect.c",
            "host/modapi/system.c", "host/modapi/memory.c", "host/modapi/hooks.c", "host/modapi/audio.c",
            "host/modapi/sourcemap.c", "host/modapi/testing.c", "host/modapi/watch.c", "host/mod_watch.c",
            "host/modapi/control_mods.c",
            "host/mod_content.c", "host/mod_content_pack.c", "host/mod_ainb.c", "host/mod_ainb_model.c", "host/mod_ainb_add.c", "host/mod_archive.c", "host/broker_grants.c", "host/mod_json.c", "host/mod_manifest.c", "host/mod_resolve.c",
            "host/png_decode.c", "host/mod_read.c", "host/mod_text.c", "host/mod_patch.c", "host/byml.c", "host/restbl.c",
            # (content.c's skins, models and animations: assets/modding/docs/assets.md)
            "host/mod_assets.c", "host/bfres_edit.c", "host/bntx_write.c", "third_party/bc7enc/bc7enc.c",
            "third_party/miniz/miniz.c"]
    # (system.c with the test's table of trusted system mods, tests/modrt_test.c's systrust, not the build's)
    subprocess.run([cc, "-std=gnu11", "-O1", "-Wall", "-Werror=implicit-function-declaration", "-DMODRT_SYSTEM_TEST",
                    "-I", str(ROOT / "host"),
                    "-I", str(QJS), "-I", str(ROOT / "third_party/miniz")] + miniz + [str(ROOT / s) for s in srcs] + objs +
                   ([str(TS_LIB)] + TS_NATIVE if TS_LIB.is_file() else []) +
                   ["-lm", "-lpthread", "-ldl", "-Wl,--wrap=bnet_link_open"] + list(extra) + ["-o", str(exe)], check=True)
    return exe


# (the game's switches: a run of the fixture takes none of the caller's, only those a check gives (fixture_env))
SWITCHES = ("HOS_", "RX_", "A64_", "OOT_", "LONGSHOT_")


def fixture_env(env=None):
    """The environment a run of modrt_test gets: this one's less the game's switches, then env's"""
    out = {k: v for k, v in os.environ.items() if not k.startswith(SWITCHES)}
    out.update(env or {})
    return out


def drive(exe, commands, timeout=60, env=None):
    out = subprocess.run([str(exe)], input="\n".join(commands) + "\n", capture_output=True, text=True, encoding="utf-8",
                         timeout=timeout, env=fixture_env(env))
    if out.returncode:
        raise AssertionError("modrt_test exited %d: %s" % (out.returncode, out.stderr[-2000:]))
    return out.stdout.splitlines()


def mod_lines(lines, mod_id):
    """What the mod logged, as the fake game's game.logs[].text"""
    prefix = "mod runtime: %s: " % mod_id
    return [l.split(prefix, 1)[1] for l in lines if l.startswith("LOG ") and prefix in l]


# What a test script imports, ahead of its own text (a module's imports are hoisted: they may come first or last)
API_IMPORTS = ('import { has, version, LongshotError, ArgumentError, PermissionError, NotAvailableError, UnknownNameError, '
               'LimitError, HostError } from "longshot";\n'
               'import game from "longshot/game";\nimport player from "longshot/player";\nimport log from "longshot/log";\n')


def write_mod(folder, main, manifest=None, files=None, imports=True):
    folder.mkdir(parents=True, exist_ok=True)
    main = (API_IMPORTS if imports else "") + main
    m = {"id": "local/t", "name": "T", "version": "1.0.0", "api": "0.1", "runtime": "js", "entry": "main.js",
         "permissions": ["state.read"]}
    m.update(manifest or {})
    (folder / "mod.json").write_text(json.dumps(m), encoding="utf-8")
    (folder / "main.js").write_text(main, encoding="utf-8")
    for name, text in (files or {}).items():
        (folder / name).parent.mkdir(parents=True, exist_ok=True)
        (folder / name).write_text(text, encoding="utf-8")
    return folder


class Checks:
    def __init__(self):
        self.failures = []

    def eq(self, name, got, want):
        if got != want:
            self.failures.append("%s: got %r, want %r" % (name, got, want))

    def true(self, name, cond, detail=""):
        if not cond:
            self.failures.append("%s%s" % (name, (": " + detail) if detail else ""))


UI_GRANT = ("state.read", "ui.hud")   # (a Hud's mount needs ui.hud, as every surface needs its permission)


def run_direct(exe, tmp, name, main, before=(), after=(), grant=("state.read",), files=None, imports=True):
    root = write_mod(tmp / name, main, files=files, imports=imports)
    return drive(exe, ["grant " + " ".join(grant)] + list(before) + ["run local/%s %s main.js" % (name, root)] + list(after))


# ---- the prelude: the language cuts and the frozen built-ins (spec 7.2, 12.3) ----

CUTS = r"""
const r = [];
r.push("eval:" + typeof eval);
for (const [name, make] of [["Function", () => new Function("return 1")],
                            ["ctor", () => (function () {}).constructor("return 1")],
                            ["async", () => (async function () {}).constructor("return 1")],
                            ["gen", () => (function* () {}).constructor("yield 1")],
                            ["asyncgen", () => (async function* () {}).constructor("yield 1")]]) {
  try { make(); r.push(name + ":made"); } catch (e) { r.push(name + ":" + e.name); }
}
r.push("sab:" + typeof SharedArrayBuffer, "atomics:" + typeof Atomics, "wasm:" + typeof WebAssembly);
r.push("std:" + typeof std, "os:" + typeof os, "performance:" + typeof performance);
r.push("frozen:" + [Object.prototype, Array.prototype, Function.prototype, Error.prototype, Promise.prototype,
  Object.getPrototypeOf(function* () {}), game, game.flags, game.update, log, player, version, LongshotError,
  ArgumentError.prototype].every(Object.isFrozen));
try { Array.prototype.extra = 1; r.push("assigned"); } catch (e) { r.push("assign:" + e.name); }
r.push("instanceof:" + ((function () {}) instanceof Function));
r.push("global open:" + (globalThis.mine = 1, globalThis.mine === 1));
try { game.state = null; r.push("api writable"); } catch (e) { r.push("api:" + e.name); }
r.push("global:" + typeof globalThis.longshot);
for (const k of ["prepareStackTrace", "stackTraceLimit"]) {
  const d = Object.getOwnPropertyDescriptor(Error, k);
  r.push(k + ":" + ("value" in d && !d.writable && !d.configurable ? String(d.value) : "accessor"));
  try { Error[k] = () => "mine"; r.push(k + " set"); } catch (e) { r.push(k + " set:" + e.name); }
}
import("./main.js").then(() => log.info("import() loaded"), (e) => log.info("import():" + e.name));
log.info(r.join(" "));
"""
CUTS_WANT = ("eval:undefined Function:TypeError ctor:TypeError async:TypeError gen:TypeError asyncgen:TypeError "
             "sab:undefined atomics:undefined wasm:undefined std:undefined os:undefined performance:undefined frozen:true "
             "assign:TypeError instanceof:true global open:true api:TypeError global:undefined prepareStackTrace:undefined "
             "prepareStackTrace set:TypeError stackTraceLimit:10 stackTraceLimit set:TypeError")


def check_prelude(exe, tmp, c):
    # first: a mod starts at all (the prelude is a function the runtime calls; evaluated as a call of its own it failed
    # every modrt_create with "the prelude failed: TypeError")
    lines = run_direct(exe, tmp, "alive", 'log.info("alive");\n')
    if mod_lines(lines, "local/alive") != ["alive"]:
        raise SystemExit("FAIL: a mod does not start at all (the prelude?):\n" + "\n".join(lines))
    lines = run_direct(exe, tmp, "cuts", CUTS)
    c.eq("prelude: the cuts and the freeze, and import() refused", mod_lines(lines, "local/cuts"),
         [CUTS_WANT, "import():TypeError"])
    # Array.prototype's methods over a length they would walk without the interrupt: refused, quickly
    t0 = time.monotonic()
    lines = run_direct(exe, tmp, "arrays", r"""
const out = [];
const tryit = (name, f) => { try { out.push(name + ":" + f()); } catch (e) { out.push(name + ":" + e.name); } };
tryit("join", () => Array.prototype.join.call({ length: 2 ** 53 - 1 }, ""));
tryit("reverse", () => { const a = []; a.length = 2 ** 32 - 1; a.reverse(); return "done"; });
tryit("copyWithin", () => Array.prototype.copyWithin.call({ length: 2 ** 40 }, 0, 1));
tryit("concat", () => [].concat({ length: 2 ** 40, [Symbol.isConcatSpreadable]: true }).length);
let n = 0;
const sneaky = { get length() { return n++ ? 2 ** 53 - 1 : 1; }, 0: "a" };
tryit("accessor", () => Array.prototype.join.call(sneaky, "-"));
tryit("accessor mutating", () => Array.prototype.reverse.call({ get length() { return 2; } }));
tryit("ordinary", () => [3, 1, 2].sort().join() + "/" + Array.prototype.map.call("ab", (x) => x + x).join("") +
  "/" + Array.prototype.slice.call({ length: 2, 0: "x", 1: "y" }).join("") + "/" + [1, [2, [3]]].flat(2).length +
  "/" + Array.prototype.join.name + Array.prototype.join.length);
game.frame.on(() => { try { Array.prototype.shift.call({ length: 2 ** 53 - 1 }); } catch (e) { log.info("frame:" + e.name); } });
tryit("flat", () => [1, [2, [3, [4]]]].flat(Infinity).join("") + [1, 2].flatMap((x) => [x, x * 10]).join(","));
game.update.on(() => { const a = []; a.length = 2 ** 32 - 1; [a].flat(); });
log.info(out.join(" "));
""", after=["frames 1"])
    c.eq("arrays: lengths over the cap refused, ordinary use kept", mod_lines(lines, "local/arrays"), [
        "join:RangeError reverse:RangeError copyWithin:RangeError concat:RangeError accessor:a accessor mutating:TypeError "
        "ordinary:1,2,3/aabb/xy/3/join1 flat:12341,10,2,20", "frame:RangeError"])
    c.true("arrays: flat() over a sparse 2^32 - 1 is interrupted, not a hang",
           any("fault in longshot/game update listener: interrupted" in l for l in lines), "\n".join(lines))
    c.true("arrays: no hang", time.monotonic() - t0 < 20)
    # the normalizer's own guard, a superscript device name, a FIFO, deep recursion
    lines = run_direct(exe, tmp, "dotdot", 'import "./a/../../x.js";\n', files={"a/k.js": ""})
    c.true("imports: ./a/../../ leaves the folder: refused", any(l.startswith("run failed") and "outside" in l for l in lines),
           "\n".join(lines))
    lines = run_direct(exe, tmp, "com", 'import "./COM\u00b9.js";\n', files={"COM\u00b9.js": ""})
    c.true("imports: COM\u00b9 refused", any(l.startswith("run failed") for l in lines), "\n".join(lines))
    if hasattr(os, "mkfifo"):
        root = write_mod(tmp / "fifo", 'import "./pipe.js";\n')
        os.mkfifo(root / "pipe.js")
        t0 = time.monotonic()
        lines = drive(exe, ["run local/fifo %s main.js" % root])
        c.true("imports: a FIFO is not a file, and does not block", any(l.startswith("run failed") for l in lines) and
               time.monotonic() - t0 < 20, "\n".join(lines))
    lines = run_direct(exe, tmp, "deep", 'function f(n) { return f(n + 1) + 1; }\n'
                       'try { f(0); } catch (e) { log.info("caught", e.name); }\n'
                       'game.frame.on(() => f(0));\n', after=["frames 1", "faults"])
    c.eq("stack: deep recursion is a RangeError", mod_lines(lines, "local/deep"), ["caught RangeError"])
    c.eq("stack: uncaught, a fault, and the game goes on", [l for l in lines if l.startswith("faults")], ["faults local/deep 1 0"])
    # imports: only the mod's own files, by relative path, as source
    lines = run_direct(exe, tmp, "imp", 'import { x } from "./lib/x.js";\nlog.info("x", x);\n',
                       files={"lib/x.js": "export const x = 7;\n"})
    c.eq("imports: a relative import", mod_lines(lines, "local/imp"), ["x 7"])
    for name, spec in (("escape", "../escape.js"), ("bare", "std"), ("other", "mod:a/b"), ("abs", "/etc/passwd"),
                       ("longshotx", "longshotx"), ("sub", "longshot/game/flags"), ("nomod", "longshot/nope")):
        lines = run_direct(exe, tmp, "imp_" + name, 'import "%s";\n' % spec)
        c.true("imports: %s refused" % spec, any(l.startswith("run failed") for l in lines), "\n".join(lines))
    lines = run_direct(exe, tmp, "imp_nomod2", 'import "longshot/nope";\n')
    c.true("imports: an unknown API module is named, with the ones there are",
           any(l.startswith("run failed") and "API 0.1 has no such module" in l and '"longshot/game"' in l
               for l in lines), "\n".join(lines))
    # (longshot/worker was reserved until workers came: now it is one of the modules the host ships as JavaScript, with
    #  longshot/mods and longshot/net; tests/test_mods_together.py runs them)
    for spec in ("longshot/worker", "longshot/mods", "longshot/net"):
        lines = run_direct(exe, tmp, "imp_" + spec.replace("/", "_"), 'import "%s";\n' % spec)
        c.true("imports: %s is imported" % spec, "run ok" in lines, "\n".join(lines))
    # longshot/ui and its jsx-runtime: JavaScript the host ships (host/modapi/ui_js.h), made at the first import, frozen
    lines = run_direct(exe, tmp, "imp_ui",
                       'import ui, { h, mount, Hud, Text, useState, List } from "longshot/ui";\n'
                       'import { jsx, jsxs, Fragment } from "longshot/ui/jsx-runtime";\n'
                       'log.info(typeof h, typeof mount, typeof jsx, jsxs === jsx, Fragment === ui.Fragment,\n'
                       '  Object.isFrozen(ui), Object.isFrozen(h), ui.Hud === Hud);\n'
                       'try { Text({}); } catch (e) { log.info("element call", e.name); }\n'
                       'try { useState(0); } catch (e) { log.info("hook outside", e.message.includes("only while a component renders")); }\n'
                       'const win = mount(h(Hud, null, h(Text, null, "hi")));\n'
                       'log.info("mounted", win.isMounted, Object.isFrozen(win));\n', after=["frames 2", "faults"], grant=UI_GRANT)
    c.eq("imports: longshot/ui and its jsx-runtime are made, frozen, and mount", mod_lines(lines, "local/imp_ui"),
         ["function function function true true true true true", "element call TypeError", "hook outside true",
          "mounted true true"])
    c.eq("imports: a mounted Hud costs no fault", [l for l in lines if l.startswith("faults")], ["faults local/imp_ui 0 0"])
    lines = run_direct(exe, tmp, "imp_ui_bad",
                       'import { h, mount, Hud } from "longshot/ui";\n'
                       'function Broken() { throw new RangeError("no hearts"); }\n'
                       'mount(h(Hud, null, h(Broken, null)));\n', after=["frames 1", "faults"], grant=UI_GRANT)
    c.true("ui: a component that throws is the mod's fault, naming it",
           any("<Broken> threw while it rendered: RangeError: no hearts" in l for l in lines), "\n".join(lines))
    # requestFlush (ui.c): the reconciler's batch once, at the end of the frame's update round; a render asked for while
    # it runs (an effect that sets state) is the next frame's
    lines = run_direct(exe, tmp, "ui_flush",
                       'import { h, mount, Hud, Text, useState, useEffect } from "longshot/ui";\n'
                       'game.update.on((e) => log.info("update", e.frame));\n'
                       'function Count() {\n'
                       '  const [n, setN] = useState(0);\n'
                       '  log.info("render", n);\n'
                       '  useEffect(() => { if (n < 2) setN(n + 1); }, [n]);\n'
                       '  return h(Text, null, "n " + n);\n'
                       '}\n'
                       'mount(h(Hud, null, h(Count, null)));\n', after=["frames 4", "faults"], grant=UI_GRANT)
    c.eq("ui: requestFlush renders at the end of each frame's update round, a request made during it the next frame's",
         mod_lines(lines, "local/ui_flush"),
         ["update 1", "render 0", "update 2", "render 1", "update 3", "render 2", "update 4"])
    c.eq("ui: requestFlush costs no fault", [l for l in lines if l.startswith("faults")], ["faults local/ui_flush 0 0"])
    # a Text's lone surrogates and NULs are U+FFFD, not a refused batch (a fault)
    lines = run_direct(exe, tmp, "ui_text", 'import { h, mount, Hud, Text } from "longshot/ui";\n'
                       'mount(h(Hud, null, h(Text, null, "a\\uD800b\\u0000c\\uDC00 \\uD83D\\uDE00")));\n',
                       after=["frames 2", "faults"], grant=UI_GRANT)
    c.eq("ui: a Text's lone surrogate or NUL is a replacement character, no fault",
         [l for l in lines if l.startswith("faults")], ["faults local/ui_text 0 0"])
    lines = run_direct(exe, tmp, "imp_noexport", 'import { nothing } from "longshot/game";\n')
    c.true("imports: an export the module does not have fails to link",
           any(l.startswith("run failed SyntaxError") and "nothing" in l for l in lines), "\n".join(lines))
    (tmp / "escape.js").write_text("export const y = 1;\n", encoding="utf-8")
    root = write_mod(tmp / "bin", "")
    (root / "main.js").write_bytes(b"\x00asm\x01\x00\x00\x00\xff\xfe bytecode")
    lines = drive(exe, ["run local/bin %s main.js" % root])
    c.true("bytecode: refused", any(l.startswith("run failed") and "not UTF-8" in l for l in lines), "\n".join(lines))
    if os.name != "nt":
        root = write_mod(tmp / "link", 'import "./inside.js";\n')
        (tmp / "outside.js").write_text('import log from "longshot/log";\nlog.info("escaped");\n', encoding="utf-8")
        os.symlink(tmp / "outside.js", root / "inside.js")
        lines = drive(exe, ["run local/link %s main.js" % root])
        c.true("imports: a link out of the folder refused", any(l.startswith("run failed") for l in lines) and
               not any("escaped" in l for l in lines), "\n".join(lines))


# ---- budgets and faults (spec 7.5) ----

def check_budgets(exe, tmp, c):
    # an endless callback: interrupted at 5 ms, a fault each frame, stopped at the third
    t0 = time.monotonic()
    lines = run_direct(exe, tmp, "loop", 'game.frame.on(() => { for (;;) {} });\n', after=["frames 5"])
    c.eq("budget: an endless loop faults three times, then the mod stops",
         sum("fault in longshot/game frame listener: interrupted" in l for l in lines), 3)
    c.true("budget: the mod is stopped and named", any(l.startswith("gone local/loop: stopped after 3 faults") for l in lines),
           "\n".join(lines))
    c.true("budget: interrupted quickly", time.monotonic() - t0 < 10)
    # a catch does not keep the interrupt away
    lines = run_direct(exe, tmp, "catch", 'game.frame.on(() => { try { for (;;) {} } catch (e) { '
                       'log.info("caught"); } });\n', after=["frames 1"])
    c.true("budget: the interrupt cannot be caught", not mod_lines(lines, "local/catch") and
           any("interrupted" in l for l in lines), "\n".join(lines))
    # a throw a frame, with more than a minute between them: never three in a minute
    lines = run_direct(exe, tmp, "slowthrow", 'game.frame.on(() => { throw new RangeError("no"); });\n',
                       after=["frames 1", "advance 31", "frames 1", "advance 31", "frames 1", "advance 31", "frames 1",
                              "faults"])
    c.eq("faults: three in a minute, not three in two", [l for l in lines if l.startswith("faults")],
         ["faults local/slowthrow 4 0"])
    c.true("faults: the error is named", any("RangeError: no" in l for l in lines), "\n".join(lines))
    # time in native code is counted when it returns: CPU time (spin), and the line says where it went
    lines = run_direct(exe, tmp, "native", 'game.update.on(() => game.flags.get("spin:9"));\n',
                       after=["frames 1", "faults"])
    over = [l for l in lines if "it ran" in l and "of CPU, over the 5 ms" in l]
    c.true("budget: an overrun of CPU time in native code is a fault", over, "\n".join(lines))
    c.true("budget: the fault says where the time went: the API's calls by name, the collector, its own JavaScript",
           over and "the API's calls" in over[0] and "the most game.flags.get" in over[0] and "garbage collector" in
           over[0] and "its own JavaScript" in over[0], "\n".join(over))
    c.true("budget: and the major page faults, on Linux (swapping)",
           over and (re.search(r"; \d+ major page faults", over[0]) if sys.platform.startswith("linux")
                     else "major page faults" in over[0]), "\n".join(over))
    # one slow moment is one fault: 9 ms in one callback is over its 5 ms and over the frame's 8 ms, counted once
    c.eq("budget: a slow callback is one fault, not one for it and one for its frame",
         [l for l in lines if l.startswith("faults")], ["faults local/native 1 0"])
    # waiting is not the mod's: a PC that is loaded or swapping takes the thread off its core, which costs no CPU time
    lines = run_direct(exe, tmp, "waits", 'game.update.on(() => game.flags.get("sleep:9"));\n',
                       after=["frames 3", "faults"])
    c.eq("budget: 9 ms waited (not run) in a callback, three frames, is no fault", [l for l in lines
                                                                                  if l.startswith("faults")],
         ["faults local/waits 0 0"])
    # ... up to the wall clock's hard cap, for a real hang
    lines = run_direct(exe, tmp, "hang", 'game.update.on(() => game.flags.get("sleep:70"));\n',
                       after=["frames 1", "faults"])
    c.true("budget: past the wall clock's 50 ms hard cap is a fault, whatever the CPU did",
           any("on the wall clock, over its 50 ms hard cap" in l for l in lines), "\n".join(lines))
    # a mod's frame: 3 x 3 ms is under each callback's 5 ms and over the frame's 8 ms
    lines = run_direct(exe, tmp, "frame", "\n".join(['game.update.on(() => game.flags.get("spin:3"));']
                                                    * 3) + "\n", after=["frames 1", "faults"])
    c.true("budget: 8 ms of a mod's script in one frame is a fault", any("in one frame, over 8 ms" in l for l in lines),
           "\n".join(lines))
    c.eq("budget: and one fault, for the frame", [l for l in lines if l.startswith("faults")], ["faults local/frame 1 0"])
    lines = run_direct(exe, tmp, "warn", 'game.update.on(() => game.flags.get("spin:3"));\n',
                       after=["frames 1"])
    warned = [l for l in lines if "more than 2 ms is warned" in l]
    c.true("budget: 2 ms is warned about, with where the time went", warned and "the most game.flags.get" in warned[0],
           "\n".join(lines))
    # out of memory: uncatchable, a fault, and the heap given back with the runtime (800 KB a step: the 8 MB are reached
    # in well under the callback's 5 ms, which the watchdog now ends on time)
    lines = run_direct(exe, tmp, "oom", 'game.frame.on(() => { try { const a = []; for (;;) a.push(new Array(1e5).fill(1)); }'
                       ' catch (e) { log.info("caught", e.name); } });\n',
                       before=["heap 8000000"], after=["frames 1", "stopall"])
    c.true("heap: out of memory cannot be caught", not mod_lines(lines, "local/oom"), "\n".join(lines))
    c.true("heap: out of memory is a fault", any("out of memory" in l for l in lines), "\n".join(lines))
    c.eq("heap: nothing left on the counter", [l for l in lines if l.startswith("freed")], ["freed local/oom 0"])
    # an unhandled rejection is a fault
    lines = run_direct(exe, tmp, "rej", 'game.frame.on(async () => { throw new Error("later"); });\n',
                       after=["frames 1"])
    c.true("faults: a rejected promise nothing handles", any("rejected and nothing handled it" in l for l in lines),
           "\n".join(lines))
    # BigInt maths near the engine's million bits: not interruptible, a fault when it returns
    lines = run_direct(exe, tmp, "bigint", 'game.frame.on(() => { (2n ** 999000n).toString().length; });\n',
                       after=["frames 1"], files=None)
    c.true("budget: a huge BigInt's text is a fault when it returns", any("it ran" in l for l in lines), "\n".join(lines))
    # promise jobs: the deadline is looked at between them, what is left stays queued
    lines = run_direct(exe, tmp, "jobs", r"""
const big = Array.from({ length: 200000 }, (_, i) => String((i * 7919) % 200003));
game.frame.on((e) => {
  if (e.frame !== 1) return;
  for (let i = 0; i < 100; i++) Promise.resolve().then(big.toSorted.bind(big));
});
""", after=["frames 1"])
    c.true("jobs: out of time between jobs is a fault", any("promise jobs still queued" in l or "it ran" in l for l in lines),
           "\n".join(lines))
    # subscriptions: slots used again, the stored ones bounded
    lines = run_direct(exe, tmp, "subs", r"""
for (let i = 0; i < 5000; i++) game.frame.on(() => {}).off();
for (let i = 0; i < 5000; i++) { using s = game.frame.on(() => {}); }
let n = 0;
try { for (;;) { game.update.on(() => {}); n++; } } catch (e) { log.info(n, e.name, e instanceof LimitError); }
""")
    c.eq("subscriptions: off() and using free the slot; 1,024 at once", mod_lines(lines, "local/subs"),
         ["1024 LimitError true"])
    # a Uint8Array changed by a later argument's conversion: copied before
    lines = run_direct(exe, tmp, "detach", r"""
const u = new Uint8Array(1 << 20);
log.info(u.length, { toJSON() { u.buffer.transfer(); return "gone"; } }, u.length);
""")
    c.eq("values: a buffer detached while the arguments are converted", mod_lines(lines, "local/detach"),
         ['1048576 "gone" 1048576'])
    # what a log line cannot carry
    lines = run_direct(exe, tmp, "bidi", 'log.info("a\u0085b\u202ec\u2028d\x1be");\n')
    c.eq("log: controls, NEL, separators and overrides become spaces", mod_lines(lines, "local/bidi"), ["a b c d e"])
    # the log's limit: never thrown; past 100 lines a second they are dropped, and counted once the second is over
    lines = run_direct(exe, tmp, "spam", 'let n = 0; for (let i = 0; i < 150; i++) { log.info("x"); n++; }\n'
                       'log.warn("after", n);\n', after=["advance 2", "frames 1"])
    c.eq("log: 100 lines a second, and nothing thrown", mod_lines(lines, "local/spam"), ["x"] * 100)
    c.eq("log: the dropped lines counted once the second is over",
         [l for l in lines if "log lines dropped" in l],
         ["LOG 1 script runtime: local/spam: 51 log lines dropped (more than 100 in a second)"])


# ---- the value model, both ways; the modules, the errors, the records ----

VALUES = r"""
const show = (v) => { const r = __roundtrip(v); return r.kind + "=" + (r.value instanceof ArrayBuffer ? "ab[" + [...new Uint8Array(r.value)] + "]" + (Object.isFrozen(r.value) ? "f" : "") : typeof r.value === "string" ? JSON.stringify(r.value) : String(r.value)); };
const out = [
  show("text"), show(42), show(1.5), show(-0), show(2 ** 53), show(true), show(null), show(undefined), show({ a: 1 }),
  show([1, "b"]), show(function named() {}), show(10n), show(new Uint8Array([1, 2, 3])), show(new RangeError("r")),
  show(new Uint8Array([4, 5]).buffer),
];
const u = new Uint8Array([9]);
out.push("copy:" + (__roundtrip(u).value !== u));
const h = __handle(7, 3);
out.push("handle:" + __roundtrip(h).kind + ":" + __handleId(h));
log.info(out.join(" | "));
log.info("parts", 0.1, 1e21, 1.5e-7, -0, NaN, -Infinity, 123456789012, true, null, undefined, { a: [1] },
         [2], new Uint8Array([1]), Symbol("s"), 5n, __handle(1, 1));
const errs = [];
for (const f of [() => game.flags.get(), () => game.flags.get(1), () => game.flags.get("\uD800"),
                 () => game.flags.get("a", "b"), () => game.flags.get("nope"),
                 () => { if (has("nothing.newer") !== false) throw new Error("not false"); }, () => has(1),
                 () => game.frame.on(3), () => game.frame.on(() => {}, { once: true }), () => game.frame.on(() => {}, null),
                 () => game.frame.on(() => {}, undefined).off()]) {
  try { f(); errs.push("ok"); } catch (e) { errs.push(e.name); }
}
log.info(errs.join(" "));
let un;
try { game.flags.get("nope"); } catch (e) { un = e; }
log.info(un instanceof UnknownNameError, un instanceof LongshotError, un instanceof Error, un.name, un.list, un.value,
         Object.getPrototypeOf(LongshotError) === Error, HostError.name, new ArgumentError("m").name,
         typeof InternalError, Object.keys(un).join(","));
const s = game.state(), p = player.state();
log.info(JSON.stringify(s), JSON.stringify(p), JSON.stringify(version), game.flags.get("big"),
         game.flags.has("big"), game.flags.has("nope"), has("player.state.life"), has("player.state.rupees"),
         version.api);
log.info(Object.isFrozen(s), Object.isFrozen(p), Object.isFrozen(p.position), s === game.state(), p === player.state(),
         Object.isFrozen(version));
game.update.on((e) => {
  if (e.frame === 1) log.info("next frame:", game.state() !== s, game.state().frame, player.state().frame);
});
"""


def check_values(exe, tmp, c):
    lines = run_direct(exe, tmp, "values", VALUES, before=[
        "state play field adult 6.5", "player 1 12 16 30 1.5 -2 3", "flag big 9007199254740991",
        "remove player.state.rupees"], after=["frames 1"])
    got = mod_lines(lines, "local/values")
    first = got[0] if got else ""
    for part in ('string="text"', "int=42", "number=1.5", "number=0", "number=9007199254740992", "bool=true", "null=null",
                 'text="undefined"', 'text="{\\"a\\":1}"', 'text="[1,\\"b\\"]"', 'text="[function named]"', 'text="10"',
                 "bytes=ab[1,2,3]f", 'text="RangeError: r', "bytes=ab[4,5]f", "copy:true", "handle:handle:7:3"):
        c.true("values: %s" % part, part in first, first)
    c.eq("values: log's parts, as the fake game shows them", got[1:2], [
        'parts 0.1 1e+21 1.5e-7 0 NaN -Infinity 123456789012 true null undefined {"a":[1]} [2] {"0":1} Symbol(s) 5 [handle]'])
    c.eq("values: refusals by class name (has() is false for a name this API lacks, a newer one's; on() takes only "
         "known options)", got[2:3], [
        "ArgumentError ArgumentError ArgumentError ArgumentError UnknownNameError ok ArgumentError "
        "ArgumentError ArgumentError ArgumentError ok"])
    c.eq("errors: the mod's own classes, their names and fields", got[3:4], [
        "true true true UnknownNameError flags nope true HostError ArgumentError function list,value"])
    c.eq("values: records, enums, optional fields, null for a field this build lacks, the version", got[4:5], [
        '{"frame":0,"mode":"play","map":"field","age":"adult","timeOfDay":6.5} '
        '{"frame":0,"position":{"x":1.5,"y":-2,"z":3},"velocity":{"x":0,"y":0,"z":0},"life":12,"maxLife":16,'
        '"rupees":null,"maxRupees":0,"skulltulas":null,"heartPieces":null} '
        '{"api":"0.1","longshot":"v0.9.0-3-gabcdef1","gameBuild":"00112233445566778899aabbccddeeff"} 9007199254740991 '
        'true false true false 0.1'])
    c.eq("values: the state records frozen, and the same object within a frame", got[5:6],
         ["true true true true true true"])
    c.eq("values: a new record the next frame, which says so", got[6:7], ["next frame: true 1 1"])
    lines = run_direct(exe, tmp, "title", "log.info(JSON.stringify(game.state()), JSON.stringify(player.state()));\n",
                       before=["state title", "player 0 0 0 0 0 0 0"])
    c.eq("values: null for what the title screen lacks, and no Link", mod_lines(lines, "local/title"),
         ['{"frame":0,"mode":"title","map":null,"age":null,"timeOfDay":null} null'])
    lines = run_direct(exe, tmp, "noperm", 'try { game.state(); } catch (e) { log.info(e instanceof PermissionError, e.permission); }\n'
                       'game.state();\n', grant=())
    c.eq("permissions: a PermissionError naming the permission", mod_lines(lines, "local/noperm"), ["true state.read"])
    c.true("permissions: a call without its grant throws PermissionError",
           any(l.startswith("run failed PermissionError") and "state.read" in l for l in lines), "\n".join(lines))
    lines = run_direct(exe, tmp, "nofeat", 'import { flags } from "longshot/game";\n'
                       'log.info(typeof flags.get, has("game.flags"));\n'
                       'try { flags.get("x"); } catch (e) { log.info(e instanceof NotAvailableError, e.feature); }\n'
                       'flags.get("x");\n', before=["remove game.flags"])
    c.eq("features: the export is there on a build without it, and throws naming the feature",
         mod_lines(lines, "local/nofeat"), ["function false", "true game.flags.get"])
    c.true("features: a missing namespace takes its members with it",
           any(l.startswith("run failed NotAvailableError") and "flags.get" in l for l in lines), "\n".join(lines))
    # a trailing options record that may be left out (items.grant's, optional = true): left out, undefined, or given;
    # still a record when given, and still an argument too many past it
    lines = run_direct(exe, tmp, "grant_opts",
                       'import { grant } from "longshot/items";\n'
                       'log.info(grant("Item_Bomb"), grant("Item_Bomb", undefined), grant("Item_Bomb", { count: 2 }),\n'
                       '  grant("Item_Bomb", { key: "k", count: undefined }));\n'
                       'for (const bad of [() => grant(), () => grant("Item_Bomb", 2), () => grant("Item_Bomb", {}, 1),\n'
                       '                   () => grant("Item_Bomb", { colour: 1 })])\n'
                       '  try { bad(); log.info("ok"); } catch (e) { log.info(e.name); }\n', grant=("items.grant",))
    c.eq("options: a trailing options record left out or undefined is no field given", mod_lines(lines, "local/grant_opts"),
         ["queued queued queued queued", "ArgumentError", "ArgumentError", "ArgumentError", "ArgumentError"])
    c.eq("options: the service gets the fields given", [l for l in lines if l.startswith("GRANT ")],
         ["GRANT Item_Bomb -1 -", "GRANT Item_Bomb -1 -", "GRANT Item_Bomb 2 -", "GRANT Item_Bomb -1 k"])
    # the frame event needs no permission; update does
    lines = run_direct(exe, tmp, "noperm_frame", 'game.frame.on((e) => { if (e.frame === 1) log.info("frame, no grant"); });\n'
                       'try { game.update.on(() => {}); } catch (e) { log.info(e.name); }\n', grant=(), after=["frames 1"])
    c.eq("events: frame needs no permission, update needs state.read", mod_lines(lines, "local/noperm_frame"),
         ["PermissionError", "frame, no grant"])
    # modules: named exports and the default, the same functions, frozen, no global
    lines = run_direct(exe, tmp, "modules", r"""
import * as ns from "longshot/game";
import { info } from "longshot/log";
import { state as playerState } from "longshot/player";
import * as root from "longshot";
log.info(info === log.info, ns.default === game, ns.state === game.state, playerState === player.state,
         Object.keys(game).sort().join(","), Object.keys(root).filter((k) => k !== "default").sort().join(","),
         typeof globalThis.longshot, Object.isFrozen(game.update), Object.isFrozen(ns.default));
""")
    c.eq("modules: named exports and the default, one set of objects, frozen, and no global",
         mod_lines(lines, "local/modules"), [
             "true true true true after,flagChanged,flags,frame,mapLoaded,mapLoading,pause,paused,saveWriting,state,"
             "textShown,update ArgumentError,ClaimError,ContextError,HostError,"
             "LimitError,LongshotError,MemoryError,ModCallError,NetError,NewerDataError,NotAvailableError,NotFoundError,PermissionError,"
             "QuotaError,StaleHandleError,UnknownNameError,WriteRefusedError,has,version "
             "undefined true true"])
    # events: subscribers in order, each with its own payload, off() and [Symbol.dispose] (using), stopping disposes all
    lines = run_direct(exe, tmp, "events", r"""
const seen = [];
game.frame.on((e) => { e.frame = -1; seen.push("f1"); });
const s = game.frame.on((e) => { seen.push("f2:" + (e.frame > 0) + ":" + (e.dt > 0)); });
game.update.on((e) => { seen.push("u:" + e.dt.toFixed(4)); s.off(); s.off(); if (e.frame === 2) log.info(seen.join(",")); });
{
  using t = game.frame.on(() => seen.push("never"));
}
const d = game.frame.on(() => seen.push("disposed"));
d[Symbol.dispose]();
log.info(d.off === d[Symbol.dispose], Object.isFrozen(d));
""", after=["frames 2", "stopall"])
    c.eq("events: order, own payloads, one payload for frame and update, off() and using", mod_lines(lines, "local/events"),
         ["true true", "f1,f2:true:true,u:0.0167,f1,u:0.0167"])
    c.eq("events: the runtime gives back all it took", [l for l in lines if l.startswith("freed")], ["freed local/events 0"])


# ---- the loader: folders, packages, permissions, the resolver ----

def check_loader(exe, tmp, c):
    mods, cache = tmp / "mods", tmp / "game" / "modcache"
    (tmp / "game").mkdir()
    # gate 5: nothing found, nothing done
    lines = drive(exe, ["resolve %s" % cache, "start", "frames 3"])
    c.eq("gate 5: no manifest mod, no lines, no phase", lines, ["phases 0"])
    c.true("gate 5: no modcache folder", not cache.exists())
    # a plain .zip without mod.json is not the loader's
    mods.mkdir()
    with zipfile.ZipFile(mods / "emu.zip", "w") as z:
        z.writestr("romfs/a.txt", "x")
    c.eq("loader: an emulator mod's .zip is not a manifest mod", drive(exe, ["found %s emu.zip 1" % (mods / "emu.zip")]),
         ["found -"])
    # a package: unpacked into modcache/packages/<sha256>, a stale unpack swept, then run
    pkg = mods / "a.pkg_1.0.0.lsmod"
    manifest = {"id": "a/pkg", "name": "Pkg", "version": "1.0.0", "api": "0.1", "runtime": "js", "entry": "main.js",
                "permissions": ["state.read"]}
    with zipfile.ZipFile(pkg, "w", zipfile.ZIP_DEFLATED) as z:
        z.writestr("mod.json", json.dumps(manifest))
        z.writestr("main.js", 'import { update } from "longshot/game";\nimport log from "longshot/log";\n'
                   'update.on((e) => { if (e.frame === 2) log.info("pkg runs"); });\n')
    stale = cache / "packages" / ".unpack-0000-1-1"
    stale.mkdir(parents=True)
    (stale / "left.txt").write_text("x")
    old = time.time() - 3600
    os.utime(stale, (old, old))
    lines = drive(exe, ["found %s a.pkg_1.0.0.lsmod 1" % pkg, "listed a/pkg 1 - [\"state.read\"]", "resolve %s/" % cache,
                        "start", "frames 2", "tab a/pkg"])
    c.eq("loader: the package's id", lines[0], "found a/pkg")
    c.true("loader: the package runs", "pkg runs" in mod_lines(lines, "a/pkg"), "\n".join(lines))
    c.true("loader: started, by gate 5's words", any("script runtime: started a/pkg 1.0.0" in l for l in lines), "\n".join(lines))
    c.true("loader: unpacked by its hash", len([p for p in (cache / "packages").iterdir() if len(p.name) == 64]) == 1)
    c.true("loader: a stale unpack swept", not stale.exists())
    c.true("loader: the tab says it runs", any(l.startswith("tab Pkg 1.0.0 (package).") and l.endswith("Running.")
                                               for l in lines), "\n".join(lines))
    # the permissions the player has not granted: not started, and said how
    lines = drive(exe, ["found %s a.pkg_1.0.0.lsmod 1" % pkg, "listed a/pkg 1 - -", "resolve %s" % cache, "start",
                        "tab a/pkg", "frames 3"])
    c.true("permissions: waits for a grant, named", any("not started: it waits for the player to grant: state.read" in l
                                                        for l in lines), "\n".join(lines))
    c.true("permissions: the tab says how to grant", any('"granted": ["state.read"]' in l for l in lines if l.startswith("tab")),
           "\n".join(lines))
    # (its phases are hooked, for the prompt the game asks with: an answer at a frame starts it; the mod does not run)
    c.true("permissions: nothing runs until the grant", "phases 2" in lines and not mod_lines(lines, "a/pkg"),
           "\n".join(lines))
    # a permission this API has not got: the manifest reader takes the schema's permissions alone (session is one, with no
    # call yet), so the manifest is refused and the mod never starts
    write_mod(mods / "local" / "net", "", {"id": "local/net", "permissions": ["teleport"]})
    lines = drive(exe, ["found %s local/net 0" % (mods / "local" / "net"), "listed local/net 1 - [\"teleport\"]",
                        "resolve %s" % cache, "start", "frames 2"])
    c.true("permissions: one this Longshot lacks keeps it off", any("is not a permission" in l for l in lines) and
           not any("started local/net" in l for l in lines), "\n".join(lines))
    # a folder wins over a package of the same id
    write_mod(mods / "a" / "pkg", 'log.info("the folder");\n', {"id": "a/pkg"})
    lines = drive(exe, ["found %s a.pkg_1.0.0.lsmod 1" % pkg, "found %s a/pkg 0" % (mods / "a" / "pkg"),
                        "listed a/pkg 1 - [\"state.read\"]", "resolve %s" % cache, "start", "frames 1"])
    c.eq("loader: the folder wins", mod_lines(lines, "a/pkg"), ["the folder"])
    # one mod's start a frame, in load order
    write_mod(mods / "s" / "one", 'log.info("one");\n', {"id": "s/one"})
    write_mod(mods / "s" / "two", 'log.info("two");\n', {"id": "s/two"})
    lines = drive(exe, ["found %s s/one 0" % (mods / "s" / "one"), "found %s s/two 0" % (mods / "s" / "two"),
                        "listed s/one 1 - [\"state.read\"]", "listed s/two 1 - [\"state.read\"]", "resolve %s" % cache,
                        "start", "frames 1", "loads s/two", "frames 1"])
    starts = [l for l in lines if "script runtime: started" in l or l.startswith("loads")]
    c.true("loader: one entry module a frame", len(starts) == 3 and "s/one" in starts[0] and starts[1] == "loads 1" and
           "s/two" in starts[2], "\n".join(lines))
    # off by default when mods.json does not say on; off with the resolver's reason; a broken manifest named
    write_mod(mods / "b" / "needs", "", {"id": "b/needs", "dependencies": ["c/missing >= 1.0.0"]})
    (mods / "broken").mkdir()
    (mods / "broken" / "mod.json").write_text("{ not json", encoding="utf-8")
    lines = drive(exe, ["found %s b/needs 0" % (mods / "b" / "needs"), "found %s broken 0" % (mods / "broken"),
                        "listed b/needs 1 - [\"state.read\"]", "listed local/broken 1 - -", "resolve %s" % cache,
                        "loads b/needs", "tab b/needs", "tab local/broken"])
    c.true("resolver: a missing dependency", any("b/needs: not loaded: a mod it needs is not installed "
                                                 "(dependency-missing: c/missing)" in l for l in lines), "\n".join(lines))
    c.true("loader: a broken mod.json gets a row", "found local/broken" in lines)
    c.true("loader: and the tab says why", any(l.startswith("tab A folder: mod.json cannot be read.") for l in lines),
           "\n".join(lines))
    c.true("resolver: not loaded", "loads 0" in lines)
    # where a folder with mod.json sits: in an owner's folder at <owner>/<name> of its id (the launcher's mods/<owner>/<name>/,
    # or deeper), directly in mods/ with any id; elsewhere refused, as no mod.json read, and nothing of it served
    write_mod(mods / "o" / "placed", "", {"id": "o/placed"})
    write_mod(mods / "contents" / "o" / "deep", "", {"id": "o/deep"})
    write_mod(mods / "solo", "", {"id": "someone/solo-mod"})
    write_mod(mods / "o" / "renamed", "", {"id": "o/original"})
    write_mod(mods / "p" / "q" / "r", "", {"id": "q/other"})
    lines = drive(exe, ["found %s o/placed 0" % (mods / "o" / "placed"),
                        "found %s contents/o/deep 0" % (mods / "contents" / "o" / "deep"),
                        "found %s solo 0" % (mods / "solo"), "found %s o/renamed 0" % (mods / "o" / "renamed"),
                        "found %s p/q/r 0" % (mods / "p" / "q" / "r"), "listed local/o/renamed 1 - -", "resolve %s" % cache,
                        "tab local/o/renamed"])
    c.eq("loader: a folder's id is its manifest's where the folder matches it, local/ and its path where not",
         [l for l in lines if l.startswith("found ")],
         ["found o/placed", "found o/deep", "found someone/solo-mod", "found local/o/renamed", "found local/p/q/r"])
    c.true("loader: a misplaced folder is named, with where its id goes",
           any("o/renamed: not a mod that can load: its folder mods/o/renamed is not where its id o/original goes" in l
               for l in lines), "\n".join(lines))
    c.true("loader: and its tab row says so", any(l.startswith("tab A folder: not where its id goes.") for l in lines),
           "\n".join(lines))
    # requires a feature this build lacks (a field's, named by its record's path)
    write_mod(mods / "c" / "req", "", {"id": "c/req", "requires": ["player.state.maxLife"]})
    lines = drive(exe, ["remove player.state.maxLife", "found %s c/req 0" % (mods / "c" / "req"),
                        "listed c/req 1 - [\"state.read\"]", "resolve %s" % cache])
    c.true("resolver: a required feature missing", any("(feature: player.state.maxLife)" in l for l in lines),
           "\n".join(lines))
    # written for another API version: off before a line of it is read, never a module that fails to link
    write_mod(mods / "v" / "old", 'import { exists } from "longshot/game";\n', {"id": "v/old", "api": "0.2"})
    lines = drive(exe, ["found %s v/old 0" % (mods / "v" / "old"), "listed v/old 1 - [\"state.read\"]",
                        "resolve %s" % cache, "start", "frames 2"])
    c.true("resolver: another API version is said as one", any("v/old: not loaded: it was written for an API version "
                                                                "this Longshot does not run (api)" in l for l in lines),
           "\n".join(lines))
    c.true("resolver: and its code is never linked", not any("SyntaxError" in l or "started v/old" in l for l in lines),
           "\n".join(lines))
    # the package changed between its manifest's read and its unpack
    pkg2 = mods / "z.lsmod"
    with zipfile.ZipFile(pkg2, "w") as z:
        z.writestr("mod.json", json.dumps(dict(manifest, id="z/z")))
        z.writestr("main.js", "")
    first = ["found %s z.lsmod 1" % pkg2]
    proc = subprocess.Popen([str(exe)], stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True, env=fixture_env())
    proc.stdin.write(first[0] + "\n")
    proc.stdin.flush()
    proc.stdout.readline()
    with zipfile.ZipFile(pkg2, "w") as z:
        z.writestr("mod.json", json.dumps(dict(manifest, id="z/z", permissions=[])))
        z.writestr("main.js", "")
    out, _ = proc.communicate("listed z/z 1 - [\"state.read\"]\nresolve %s\n" % cache, timeout=60)
    c.true("loader: a package that changed is not started", "the package changed" in out, out)


# ---- writes: flags.set and player.set (host/modapi/writes.c; spec 9.3, plan M7 piece 1) ----
# Checked at the call, made after the frame's update listeners: the frame that writes reads its own snapshot, the next
# frame the new values. Outside play a write returns false and writes nothing.

WRITES_MAIN = r"""
const { flags } = game;
const tries = [
  ["deny age", () => flags.set("Sequence_IsChildhood", 0)],
  ["deny hearts", () => flags.set("PlayerStatus.MaxLife", 80)],
  ["unknown", () => flags.set("example.none", 1)],
  ["enum", () => flags.set("example.option", 1)],
  ["float", () => flags.set("example.speed", 1)],
  ["bool 2", () => flags.set("example.switch", 2)],
  ["bool -1", () => flags.set("example.switch", -1)],
  ["bool 1", () => flags.set("example.switch", 1)],
  ["int over", () => flags.set("example.counter", 2147483648)],
  ["int under", () => flags.set("example.counter", -2147483649)],
  ["int -5", () => flags.set("example.counter", -5)],
  ["int text", () => flags.set("example.counter", "5")],
  ["life over", () => player.set({ life: 13 })],
  ["life neg", () => player.set({ life: -1 })],
  ["rupees over beside a good life", () => player.set({ life: 8, rupees: 1000 })],
  ["life by name 13", () => flags.set("PlayerStatus.Life", 13)],
  ["no field", () => player.set({})],
  ["unknown field", () => player.set({ mana: 1 })],
  ["field null", () => player.set({ life: null })],
  ["not a record", () => player.set(12)],
  ["life and rupees", () => player.set({ life: 12, rupees: 999, nothing: undefined })],
];
const names = ["example.switch", "example.counter", "PlayerStatus.Life", "PlayerStatus.CurrentRupee"];
let n = 0;
game.update.on(() => {
  n++;
  if (n === 1) {
    for (const [what, f] of tries) {
      try { log.info(what + ": " + f()); }
      catch (e) { log.info(what + ": " + e.name + ": " + e.message + (e instanceof WriteRefusedError ? " [" + e.flag + " " + e.reason + "]" : "")); }
    }
    for (const name of names)
      log.info("same frame " + name + " " + flags.get(name));
  } else if (n === 2) {
    for (const name of names)
      log.info("now " + name + " " + flags.get(name));
  }
});
"""
WRITES_IMPORT = 'import { WriteRefusedError } from "longshot";\n'
WRITES_FLAGS = ["flag Sequence_IsChildhood 1 bool", "flag PlayerStatus.MaxLife 12", "flag example.option 0 enum",
                "flag example.speed 0 float", "flag example.switch 0 bool", "flag example.counter 7",
                "flag PlayerStatus.Life 4", "flag PlayerStatus.CurrentRupee 10"]
WRITES_WANT = {
    "deny age": "WriteRefusedError", "deny hearts": "WriteRefusedError", "unknown": "UnknownNameError",
    "enum": "WriteRefusedError", "float": "WriteRefusedError", "bool 2": "ArgumentError", "bool -1": "ArgumentError",
    "bool 1": "true", "int over": "ArgumentError", "int under": "ArgumentError", "int -5": "true",
    "int text": "ArgumentError", "life over": "ArgumentError", "life neg": "ArgumentError",
    "rupees over beside a good life": "ArgumentError", "life by name 13": "ArgumentError", "no field": "ArgumentError",
    "unknown field": "ArgumentError", "field null": "ArgumentError", "not a record": "ArgumentError",
    "life and rupees": "true",
}
# (the attempts that reach writes.c's checks and are traced: not those the generated thunk refuses for their type or
#  their record's fields, nor player.set with no field; of "rupees over beside a good life", only the field refused)
WRITES_TRACED = 17


def murmur3(name):
    """MurmurHash3 x86 32, seed 0: the game's flag hash (host/game/flags.c game_flag_hash)"""
    b, h, m = name.encode("utf-8"), 0, 0xffffffff
    mix = lambda k: (((((k * 0xcc9e2d51) & m) << 15 | ((k * 0xcc9e2d51) & m) >> 17) & m) * 0x1b873593) & m
    n4 = len(b) // 4 * 4
    for i in range(0, n4, 4):
        h ^= mix(int.from_bytes(b[i:i + 4], "little"))
        h = (((h << 13 | h >> 19) & m) * 5 + 0xe6546b64) & m
    if len(b) & 3:
        h ^= mix(int.from_bytes(b[n4:], "little"))
    h ^= len(b)
    h ^= h >> 16
    h = (h * 0x85ebca6b) & m
    h ^= h >> 13
    h = (h * 0xc2b2ae35) & m
    return h ^ (h >> 16)


def check_write_names(c):
    """The deny list and the ranges name the flags the host knows by hash: each name hashes to the constant the host's
    source has for it, so a misspelt entry (which would deny nothing) fails here"""
    writes = json.loads((ROOT / "assets/modding/packages/mod-tools/lib/schema.json").read_text(encoding="utf-8"))["writes"]
    src = "".join((ROOT / f).read_text(encoding="utf-8") for f in
                  ("host/game/state.h", "host/game/player.h", "host/hos_main.c", "host/oot_voice.c"))
    c.eq("writes: murmur3 matches the host's own example", hex(murmur3("PlayerStatus.Life")), "0x31ab5580")
    names = writes["deny"] + [r["flag"] for r in writes["ranges"]] + [r["maxFlag"] for r in writes["ranges"] if r["maxFlag"]]
    for name in names:
        h = "%08x" % murmur3(name)
        c.true("writes: %s is a flag the host knows (0x%s)" % (name, h), re.search(r"0x%su\b" % h, src, re.I) is not None)


def check_writes(exe, tmp, c):
    check_write_names(c)
    mid = "local/writes"
    main = WRITES_IMPORT + WRITES_MAIN
    lines = run_direct(exe, tmp, "writes", main, grant=("state.read", "state.write"),
                       before=["state play test-field child 12"] + WRITES_FLAGS, after=["frames 2", "trace"])
    said = {}
    for l in mod_lines(lines, mid):
        what, _, rest = l.partition(": ")
        if what in WRITES_WANT:
            said[what] = rest.split(":", 1)[0]
    c.eq("writes: each write taken (true) or refused with its error", said, WRITES_WANT)
    got = {l.partition(": ")[0]: l for l in mod_lines(lines, mid)}
    c.true("writes: WriteRefusedError names the flag and the reason, deny",
           got.get("deny age", "").endswith(" [Sequence_IsChildhood deny]") and "deny list" in got.get("deny age", ""),
           got.get("deny age"))
    c.true("writes: WriteRefusedError's reason kind", got.get("enum", "").endswith(" [example.option kind]"), got.get("enum"))
    c.eq("writes: the frame that wrote reads its own snapshot", [l for l in mod_lines(lines, mid) if l.startswith("same frame ")],
         ["same frame example.switch 0", "same frame example.counter 7", "same frame PlayerStatus.Life 4",
          "same frame PlayerStatus.CurrentRupee 10"])
    c.eq("writes: made after update, read the next frame (player.set: all or nothing)",
         [l for l in mod_lines(lines, mid) if l.startswith("now ")],
         ["now example.switch 1", "now example.counter -5", "now PlayerStatus.Life 12", "now PlayerStatus.CurrentRupee 999"])
    trace = [l.split(" ")[1:] for l in lines if l.startswith("trace ") and l != "trace end"]
    c.eq("writes: the trace keeps every attempt that reached writes.c", len(trace), WRITES_TRACED)
    c.eq("writes: the trace's newest is the last write made", trace[0] if trace else None,
         [mid, "player.set", "PlayerStatus.CurrentRupee", "10", "999", "ok"])
    c.eq("writes: the trace's oldest", trace[-1] if trace else None,
         [mid, "game.flags.set", "Sequence_IsChildhood", "0", "0", "WriteRefusedError"])
    c.true("writes: the mod's first write is at info, once", sum("changed the game" in l for l in lines) == 1 and
           any(l.startswith("LOG %d " % 2) and "changed the game" in l for l in lines), "\n".join(lines))

    # a mod stopped in the frame of its write (its third fault): nothing of it is made
    lines = run_direct(exe, tmp / "stopped", "writes",
                       'game.update.on(() => { log.info("taken", player.set({ rupees: 50 })); });\n'
                       'for (let i = 0; i < 3; i++) game.update.on(() => { throw new Error("fault " + i); });\n',
                       grant=("state.read", "state.write"), before=["state play test-field child 12"] + WRITES_FLAGS,
                       after=["frames 1", "trace"])
    c.true("writes: taken at the call", "taken true" in mod_lines(lines, mid), "\n".join(lines))
    trace = [l.split(" ")[1:] for l in lines if l.startswith("trace ") and l != "trace end"]
    c.eq("writes: a mod stopped before its write is made: not made", trace[0][-1] if trace else None, "WriteRefusedError")
    # outside play: false, nothing written (the title, a load, the pause menu, a cutscene)
    for mode in ("title", "loading", "paused", "movie"):
        lines = run_direct(exe, tmp / mode, "writes", main, grant=("state.read", "state.write"),
                           before=["state %s" % mode] + WRITES_FLAGS, after=["frames 2", "trace"])
        got = dict(l.partition(": ")[::2] for l in mod_lines(lines, mid)
                   if l.partition(": ")[0] in ("bool 1", "int -5", "life and rupees"))
        c.eq("writes: false in %s" % mode, got, {"bool 1": "false", "int -5": "false", "life and rupees": "false"})
        c.true("writes: nothing changed in %s" % mode, "now example.switch 0" in mod_lines(lines, mid) and
               "now PlayerStatus.CurrentRupee 10" in mod_lines(lines, mid), "\n".join(lines))
        c.true("writes: traced as later in %s" % mode, any(l.startswith("trace ") and l.endswith(" later") for l in lines),
               "\n".join(lines))

    # without state.write: PermissionError, before anything is looked at, and nothing is traced
    lines = run_direct(exe, tmp / "noperm", "writes", main, grant=("state.read",),
                       before=["state play test-field child 12"] + WRITES_FLAGS, after=["frames 1", "trace"])
    errs = {l.partition(": ")[0]: l.partition(": ")[2].split(":", 1)[0] for l in mod_lines(lines, mid)
            if l.partition(": ")[0] in WRITES_WANT}
    c.true("writes: every write needs state.write", set(errs.values()) == {"PermissionError"} and len(errs) == len(WRITES_WANT),
           "\n".join(lines))
    c.eq("writes: a write refused for its permission is not traced", [l for l in lines if l.startswith("trace ")], ["trace end"])

    # the game does not take it when it is made (a flag moved, a missing setter): the call said true, the log warns,
    # the trace says so, and the flag is as it was
    lines = run_direct(exe, tmp / "refused", "writes", main, grant=("state.read", "state.write"),
                       before=["state play test-field child 12", "takes 0"] + WRITES_FLAGS, after=["frames 2", "trace"])
    c.true("writes: a write the game does not take is warned about", any("the game did not take the write" in l
                                                                        for l in lines), "\n".join(lines))
    c.true("writes: and the flag is as it was", "now example.switch 0" in mod_lines(lines, mid), "\n".join(lines))
    c.true("writes: and traced", any(l.startswith("trace ") and " example.switch " in l and l.endswith(" WriteRefusedError")
                                     for l in lines), "\n".join(lines))

    # a build without the feature: NotAvailableError from the thunk, before writes.c
    lines = run_direct(exe, tmp / "nofeature", "writes", main, grant=("state.read", "state.write"),
                       before=["state play test-field child 12", "remove player.set"] + WRITES_FLAGS, after=["frames 1"])
    got = [l for l in mod_lines(lines, mid) if l.startswith("life and rupees: ")]
    c.true("writes: player.set absent is NotAvailableError", bool(got) and got[0].startswith("life and rupees: NotAvailableError"),
           "\n".join(lines))
    # the flags Link's fields are, missing now: false (not now), not UnknownNameError
    lines = run_direct(exe, tmp / "noflag", "writes", main, grant=("state.read", "state.write"),
                       before=["state play test-field child 12", "flag example.switch 0 bool"], after=["frames 1"])
    got = [l for l in mod_lines(lines, mid) if l.startswith("life and rupees: ")]
    c.eq("writes: player.set without its flags is false", got, ["life and rupees: false"])


# ---- the example mod, as its fake-game tests run it ----

# ---- input, camera and claims (host/modapi/input.c, camera.c, claims.c; spec 9.8 to 9.10, plan M7 piece 6) ----

INPUT_IMPORT = ('import { StaleHandleError, ClaimError } from "longshot";\n'
                'import { action, pad, press, rumble, pointer } from "longshot/input";\n'
                'import camera from "longshot/camera";\n')

# pad.state frozen per frame; a filter's draft (sealed, frame fixed, nested records drafts); a second filter's bad value
# skipped (a fault); a cancel; press and rumble; handles' shape
INPUT_MAIN = r"""
game.update.on((f) => {
  const s = pad.state();
  log.info("state " + f.frame + " " + s.connected + " " + s.buttons.a + " " + s.left.x + " same " + (s === pad.state())
           + " frozen " + Object.isFrozen(s.buttons));
  if (f.frame === 2) {
    press("a", { seconds: 0.25 });
    rumble();
    rumble({ strength: 1, seconds: 2 });
    for (const bad of [() => press("a", { seconds: 0 }), () => rumble({ strength: 2 }), () => press("q")])
      try { bad(); } catch (e) { log.info("refused " + e.name); }
  }
});
pad.intercept((d) => {
  log.info("draft " + d.frame + " sealed " + Object.isSealed(d) + " " + Object.isSealed(d.left));
  try { d.frame = 9; } catch (e) { log.info("frame fixed " + e.name); }
  try { d.extra = 1; } catch (e) { log.info("no field added " + e.name); }
  d.buttons.zl = d.buttons.a;
  d.left.x = 2;
  if (d.buttons.b) d.cancel();
});
pad.intercept((d) => { d.left.y = "up"; });
"""

CAMERA_MAIN = r"""
let o = null;
game.update.on((f) => {
  const s = camera.state();
  log.info("camera " + f.frame + " " + (s ? s.position.z + " " + s.target.z + " " + s.fov + " " + s.overridden : "none"));
  if (f.frame === 2) {
    o = camera.override({ fov: 70 });
    log.info("frozen " + Object.isFrozen(o) + " dispose " + (o[Symbol.dispose] === o.release));
    o.setPosition({ x: 1, y: 2, z: 3 });
    o.setTarget({ x: 1, y: 2, z: 0 });
    for (const bad of [() => o.setFov(200), () => o.setTarget({ x: 1, y: 2, z: 3 }), () => o.setPosition({ x: 1, y: 2 }),
                       () => camera.override()])
      try { bad(); } catch (e) { log.info("refused " + e.name); }
  }
  if (f.frame === 3) {
    o.release();
    o.release();
    try { o.setFov(60); } catch (e) { log.info("released " + (e instanceof StaleHandleError)); }
  }
});
"""

CLAIM_A = r"""
let done = false;
game.update.on((f) => {
  if (done || f.frame < 2) return;
  try { camera.override(); done = true; log.info("a has it"); } catch (e) { /* (no camera yet: its first frame) */ }
});
"""
CLAIM_B = r"""
let tried = false;
game.update.on((f) => {
  if (tried || f.frame < 3) return;
  tried = true;
  try { camera.override(); } catch (e) { log.info("b: " + e.name + " " + e.claim + " " + e.holder); }
  pad.intercept(() => {}, { exclusive: true });
  log.info("b holds input.pad");
});
"""
CLAIM_C = r"""
game.update.on((f) => {
  if (f.frame !== 4) return;
  try { pad.intercept(() => {}, { exclusive: true }); } catch (e) { log.info("c: " + e.name + " " + e.holder); }
  try { pad.intercept(() => {}, { exclusive: 1 }); } catch (e) { log.info("c: " + e.name); }
});
"""

ACTION_MAIN = r"""
import { action } from "longshot/input";
import { update } from "longshot/game";
import log from "longshot/log";
const go = action("go");
go.pressed.on((e) => log.info("pressed " + e.frame + " " + go.held()));
go.released.on((e) => log.info("released " + e.frame + " " + go.held()));
for (const [what, f] of [["unknown", () => action("nope")], ["not a keybind", () => action("size")],
                         ["consume", () => action("go", { consume: true })]])
  try { f(); } catch (e) { log.info(what + " " + e.name + (e.permission ? " " + e.permission : "") + (e.list ? " " + e.list : "")); }
"""


# the review's cases: a filter's draft given a getter, a Proxy and an infinity (refused, never run, no hang); an old draft's
# cancel() does nothing; pad.state() alone keeps the pad watched
DRAFT_TRAPS = r"""
let old = null;
game.update.on((f) => log.info("state " + f.frame + " " + pad.state().connected));
pad.intercept((d) => {
  if (d.frame === 1) d.left = { get x() { for (;;) {} }, y: 0 };
  if (d.frame === 2) d.right = new Proxy({ x: 0, y: 0 }, { getOwnPropertyDescriptor() { for (;;) {} } });
  if (d.frame === 3) old = d;
  if (d.frame === 4) { old.cancel(); d.buttons.x = true; }
});
"""

INFINITE = 'pad.intercept((d) => { d.left.x = Infinity; });\n'

STATE_ONLY = 'game.frame.on((f) => log.info("state " + f.frame + " " + pad.state().connected + " " + pad.state().buttons.a));\n'

# a mod whose filter faults every frame (stopped at its third), with a press held and a pointer capture: all given back
STOPPING = r"""
const mouse = pointer.capture();
game.update.on((f) => { if (f.frame === 1) press("b", { seconds: 30 }); });
pad.intercept(() => { throw new Error("no"); });
"""

STOPPING_CAMERA = 'game.update.on((f) => { if (f.frame === 1) camera.override(); else throw new Error("no"); });\n'

CONSUMER = r"""
import { action } from "longshot/input";
import log from "longshot/log";
const go = action("go", { consume: true });
go.pressed.on((e) => log.info("pressed " + e.frame));
"""


# ---- game.pause and longshot/ui hideGameHud (host/modapi/camera.c, ui_module.c; spec 9.10) ----

PAUSE_IMPORT = 'import { hideGameHud } from "longshot/ui";\n'

# two pauses and two hides of one mod: the game held and hidden once, given back after the last; handles' shape
PAUSE_MAIN = r"""
let p1, p2, h1, h2;
game.update.on((f) => {
  if (f.frame === 1) {
    p1 = game.pause();
    p2 = game.pause();
    log.info("has " + has("game.pause") + " frozen " + Object.isFrozen(p1) + " dispose " + (p1[Symbol.dispose] === p1.release));
    h1 = hideGameHud();
    h2 = hideGameHud();
    log.info("hidden");
  }
  if (f.frame === 2) {
    p1.release();
    p1.release();
    h1.release();
    log.info("one released");
  }
  if (f.frame === 3) {
    p2.release();
    h2.release();
    h2[Symbol.dispose]();
    log.info("all released");
  }
});
"""

# what is refused: no camera.write, outside play, the game refusing, a build without either, and the limit
PAUSE_REFUSED = r"""
game.update.on((f) => {
  if (f.frame !== 1) return;
  for (const [what, fn] of [["pause", () => game.pause()], ["hud", () => hideGameHud()]])
    try { fn(); log.info(what + " held"); } catch (e) { log.info(what + " " + e.name + (e.feature ? " " + e.feature : "") +
                                                               (e.permission ? " " + e.permission : "")); }
});
"""

PAUSE_LIMIT = r"""
game.update.on((f) => {
  if (f.frame !== 1) return;
  let n = 0;
  try { for (;;) { game.pause(); n++; } } catch (e) { log.info("pauses " + n + " " + e.name); }
  n = 0;
  try { for (;;) { hideGameHud(); n++; } } catch (e) { log.info("hides " + n + " " + e.name); }
});
"""

PAUSE_HOLDER = r"""
let p = null;
game.update.on((f) => {
  if (f.frame === START) { p = game.pause(); log.info("holds"); }
  if (f.frame === END) { log.info("gives"); p.release(); }   // (logged first: the release asks the game at once)
});
"""

PAUSE_STOPPING = r"""
game.update.on((f) => { if (f.frame === 1) { game.pause(); hideGameHud(); } else throw new Error("no"); });
"""


def check_pause(exe, tmp, c):
    grant = ("state.read", "camera.write")
    lines = run_direct(exe, tmp, "pause", PAUSE_IMPORT + PAUSE_MAIN, grant=grant, before=["state play"], after=["frames 4"])
    said, joined = mod_lines(lines, "local/pause"), "\n".join(lines)
    c.true("pause: has(), a frozen handle whose dispose is its release", "has true frozen true dispose true" in said, joined)
    game = [l for l in lines if l.startswith(("PAUSE ", "HUD ")) and l != "HUD frame"]
    c.eq("pause: two pauses and two hides ask the game once each, and give it back after the last",
         game, ["PAUSE on", "HUD hide", "PAUSE off", "HUD show"])
    one = next((i for i, l in enumerate(lines) if "one released" in l), -1)
    off = lines.index("PAUSE off") if "PAUSE off" in lines else -1
    c.true("pause: a released handle of two leaves the game held", 0 <= one < off, joined)
    hidden = [i for i, l in enumerate(lines) if l == "HUD frame"]
    show = lines.index("HUD show") if "HUD show" in lines else -1
    c.true("hud: kept hidden each frame while held, and no more after", bool(hidden) and max(hidden) < show, joined)

    lines = run_direct(exe, tmp, "noperm", PAUSE_IMPORT + PAUSE_REFUSED, grant=("state.read",), before=["state play"],
                       after=["frames 1"])
    c.eq("pause: both need camera.write", mod_lines(lines, "local/noperm"),
         ["pause PermissionError camera.write", "hud PermissionError camera.write"])
    lines = run_direct(exe, tmp, "title", PAUSE_IMPORT + PAUSE_REFUSED, grant=grant, before=["state title"],
                       after=["frames 1"])
    c.eq("pause: on the title screen a ContextError; the HUD is hidden anywhere", mod_lines(lines, "local/title"),
         ["pause ContextError", "hud held"])
    lines = run_direct(exe, tmp, "refused", PAUSE_IMPORT + PAUSE_REFUSED, grant=grant,
                       before=["state play", "pausefail", "hudfail"], after=["frames 1"])
    c.eq("pause: the game unable now is a ContextError, nothing held", mod_lines(lines, "local/refused"),
         ["pause ContextError", "hud ContextError"])
    c.true("pause: nothing to give back after a refusal", "PAUSE off" not in lines and "HUD show" not in lines,
           "\n".join(lines))
    lines = run_direct(exe, tmp, "absent", PAUSE_IMPORT + PAUSE_REFUSED, grant=grant,
                       before=["state play", "remove game.pause", "nohud"], after=["frames 1"])
    c.eq("pause: a build without them is NotAvailableError", mod_lines(lines, "local/absent"),
         ["pause NotAvailableError game.pause", "hud NotAvailableError ui.hideGameHud"])
    lines = run_direct(exe, tmp, "limit", PAUSE_IMPORT + PAUSE_LIMIT, grant=grant, before=["state paused"],
                       after=["frames 1"])
    c.eq("pause: 32 held at once, all mods together, then LimitError (also while paused)", mod_lines(lines, "local/limit"),
         ["pauses 32 LimitError", "hides 32 LimitError"])

    # two mods: a holds from frame 1 to 3, b from 2 to 4; the game is let go after b's release only
    roots = {n: write_mod(tmp / ("hold-" + n), PAUSE_IMPORT + PAUSE_HOLDER.replace("START", a).replace("END", b))
             for n, a, b in (("a", "1", "3"), ("b", "2", "4"))}
    lines = drive(exe, ["grant " + " ".join(grant), "state play"] +
                  ["run local/%s %s main.js" % (n, roots[n]) for n in "ab"] + ["frames 5"])
    gave_b = next((i for i, l in enumerate(lines) if "local/b: gives" in l), -1)
    c.eq("pause: held while any mod holds it", [l for l in lines if l.startswith("PAUSE ")], ["PAUSE on", "PAUSE off"])
    c.true("pause: let go at the last holder's release", 0 <= gave_b < lines.index("PAUSE off") if "PAUSE off" in lines
           else False, "\n".join(lines))

    lines = run_direct(exe, tmp, "stoppause", PAUSE_IMPORT + PAUSE_STOPPING, grant=grant, before=["state play"],
                       after=["frames 5"])
    stop = next((i for i, l in enumerate(lines) if "stopped" in l.lower()), len(lines))
    c.true("stop: a mod's pause and hide are given back when it stops", "PAUSE off" in lines[stop:] and
           "HUD show" in lines[stop:], "\n".join(lines))


def check_input(exe, tmp, c):
    grant = ("state.read", "input.read", "input.write", "camera.write")
    mid = "local/input"
    lines = run_direct(exe, tmp, "input", INPUT_IMPORT + INPUT_MAIN, grant=grant,
                       before=["pad 1 0.5 0 0 0"], after=["frames 2", "pad 3 0 0 0 0", "frames 1"])
    said = mod_lines(lines, mid)
    c.true("input: pad.state is the player's, frozen and the same within a frame",
           "state 1 true true 0.5 same true frozen true" in said, "\n".join(said))
    c.true("input: a filter's draft is sealed, its nested records too", "draft 1 sealed true true" in said, "\n".join(said))
    c.true("input: a draft's frame is fixed, and no field is added",
           "frame fixed TypeError" in said and "no field added TypeError" in said, "\n".join(said))
    pads = [l for l in lines if l.startswith("PAD publish")]
    c.eq("input: what the game reads is the first filter's draft (the second's bad value skipped, stick clamped later)",
         pads[0] if pads else None, "PAD publish 1 0x41 2.00 0.00 0.00 0.00 consume 0")
    c.true("input: a filter that gives a draft a value of another type is a fault",
           any("its draft's left.y was given a value of another type" in l for l in lines), "\n".join(lines))
    c.eq("input: a cancelled draft gives the game nothing", pads[-1] if pads else None,
         "PAD publish 1 0 0.00 0.00 0.00 0.00 consume 0")
    c.true("input: the pad is watched once a mod reads it", "PAD watch 1" in lines, "\n".join(lines))
    c.true("input: press and rumble reach the game", "PRESS a 250" in lines and "RUMBLE 0.50 200" in lines and
           "RUMBLE 1.00 2000" in lines, "\n".join(lines))
    c.eq("input: out-of-range presses and rumbles, and a name no button has, are ArgumentError",
         [l for l in said if l.startswith("refused ")], ["refused ArgumentError"] * 3)

    mid = "local/cam"
    lines = run_direct(exe, tmp, "cam", INPUT_IMPORT + CAMERA_MAIN, grant=grant,
                       before=["camera 0 2 5 0 2 0 50"], after=["frames 4"])
    said = mod_lines(lines, mid)
    c.true("camera: state() is the game's view", "camera 1 5 0 50 false" in said, "\n".join(said))
    c.true("camera: a handle is frozen, its dispose its release", "frozen true dispose true" in said, "\n".join(said))
    c.eq("camera: the override is published from the game's view, then each change",
         [l for l in lines if l.startswith("CAMERA ") and "watch" not in l][:3],
         ["CAMERA on 0.00 2.00 5.00 -> 0.00 2.00 0.00 fov 70.0", "CAMERA on 1.00 2.00 3.00 -> 0.00 2.00 0.00 fov 70.0",
          "CAMERA on 1.00 2.00 3.00 -> 1.00 2.00 0.00 fov 70.0"])
    c.eq("camera: a bad fov, a target on the eye, a Vec3 short of a field are ArgumentError; a second override a ContextError",
         [l for l in said if l.startswith("refused ")],
         ["refused ArgumentError", "refused ArgumentError", "refused ArgumentError", "refused ContextError"])
    c.true("camera: state() says overridden, with the override's fov", "camera 3 5 0 70 true" in said, "\n".join(said))
    c.true("camera: release gives the view back, once; a released handle is stale",
           [l for l in lines if l.startswith("CAMERA")][-1:] == ["CAMERA off"] and "released true" in said,
           "\n".join(lines))
    c.true("claims: taking and giving back camera is logged", any("takes the claim camera" in l for l in lines) and
           any("gives back the claim camera" in l for l in lines), "\n".join(lines))

    # a draft's getter, Proxy and infinity are refused (each a fault, the draft as before), an old draft's cancel() is not
    # this one's; pad.state() alone keeps the game's reads watched
    lines = run_direct(exe, tmp, "traps", INPUT_IMPORT + DRAFT_TRAPS, grant=grant, before=["pad 1 0 0 0 0"],
                       after=["frames 4", "faults"])
    joined, traps = "\n".join(lines), lines
    c.true("draft: a getter is refused, not run", "its draft's left.x is a getter or setter" in joined, joined)
    c.true("draft: a Proxy is refused, its traps never run", "its draft's right is not a plain object" in joined, joined)
    lines = run_direct(exe, tmp, "infinite", INPUT_IMPORT + INFINITE, grant=grant, before=["pad 1 0 0 0 0"],
                       after=["frames 1"])
    c.true("draft: an infinity is refused", any("its draft's left.x was given a value of another type (or not finite)" in l
                                               for l in lines), "\n".join(lines))
    pads = [l for l in traps if l.startswith("PAD publish")]   # (the traps' run's: frame 4's draft)
    c.eq("draft: an old draft's cancel() is not this one's", pads[-1] if pads else None,
         "PAD publish 1 0x5 0.00 0.00 0.00 0.00 consume 0")
    lines = run_direct(exe, tmp, "stateonly", INPUT_IMPORT + STATE_ONLY, grant=("input.read",), before=["pad 1 0 0 0 0"],
                       after=["frames 3"])
    c.eq("input: pad.state() alone sees the pad every frame (watched while a mod holds input.read)",
         mod_lines(lines, "local/stateonly"), ["state 1 true true", "state 2 true true", "state 3 true true"])
    c.true("input: no filter, no action: nothing published", not any(l.startswith("PAD publish") for l in lines),
           "\n".join(lines))
    # the only filtering mod stops (its third fault): the game's own read back, its press taken back, the mouse back, the
    # pad no longer watched; and an overriding mod's stop gives the view back
    lines = run_direct(exe, tmp, "stopping", INPUT_IMPORT + STOPPING, grant=grant, before=["pad 0 0 0 0 0"],
                       after=["frames 5"])
    joined = "\n".join(lines)
    stop = next((i for i, l in enumerate(lines) if "stopped" in l.lower()), len(lines))
    after = lines[stop:]
    c.true("stop: the game reads its own controller again", "PAD own consume 0" in after, joined)
    c.true("stop: its press is taken back", "PRESS set b 0" in after, joined)
    c.true("stop: the pad and the camera are no longer watched", "PAD watch 0" in after and "CAMERA watch 0" in after, joined)
    c.true("stop: nothing published after it", not any(l.startswith("PAD publish") for l in after), joined)
    lines = run_direct(exe, tmp, "stopcam", INPUT_IMPORT + STOPPING_CAMERA, grant=grant,
                       before=["camera 0 2 5 0 2 0 50"], after=["frames 5"])
    c.eq("stop: an override's mod stopping gives the view back", [l for l in lines if l.startswith("CAMERA ") and
                                                                  "watch" not in l][-1:], ["CAMERA off"])

    # three mods: a holds camera, b is refused it (naming a) and takes input.pad, c is refused input.pad
    roots = {n: write_mod(tmp / ("claim-" + n), INPUT_IMPORT + body) for n, body in
             (("a", CLAIM_A), ("b", CLAIM_B), ("c", CLAIM_C))}
    lines = drive(exe, ["grant " + " ".join(grant), "camera 0 2 5 0 2 0 50"] +
                  ["run local/%s %s main.js" % (n, roots[n]) for n in "abc"] + ["frames 4"])
    c.true("claims: a second mod's override is ClaimError naming the claim and its holder",
           "b: ClaimError camera local/a" in mod_lines(lines, "local/b"), "\n".join(lines))
    c.true("claims: an exclusive filter takes input.pad", "b holds input.pad" in mod_lines(lines, "local/b"),
           "\n".join(lines))
    c.eq("claims: a second exclusive filter is ClaimError; exclusive is a boolean", mod_lines(lines, "local/c"),
         ["c: ClaimError local/b", "c: ArgumentError"])

    # through the loader: an action from a keybind setting (its key, its chord), and the Mods tab naming the claims
    mods, cache = tmp / "mods", tmp / "game" / "modcache"
    (tmp / "game").mkdir()
    settings = [{"id": "go", "type": "keybind", "label": "Go", "default": "F6", "pad": "l+r"},
                {"id": "size", "type": "slider", "label": "Size", "min": 1, "max": 2, "default": 1}]
    write_mod(mods / "local" / "act", ACTION_MAIN, {"id": "local/act", "permissions": ["input.read"], "settings": settings},
              imports=False)
    write_mod(mods / "local" / "con", CONSUMER, {"id": "local/con", "permissions": ["input.read", "input.write"],
                                                 "settings": [{"id": "go", "type": "keybind", "label": "Go", "default": "F7",
                                                               "pad": "L+R"}]},
              imports=False)
    write_mod(mods / "local" / "ca", INPUT_IMPORT + CLAIM_A, {"id": "local/ca", "permissions": ["state.read", "camera.write"]})
    write_mod(mods / "local" / "cb", INPUT_IMPORT + CLAIM_B,
              {"id": "local/cb", "permissions": ["state.read", "camera.write", "input.write"]})
    lines = drive(exe, ["found %s local/act 0" % (mods / "local" / "act"), "listed local/act 1 - [\"input.read\"]",
                        "found %s local/con 0" % (mods / "local" / "con"),
                        "listed local/con 1 - [\"input.read\",\"input.write\"]",
                        "found %s local/ca 0" % (mods / "local" / "ca"), "listed local/ca 1 - [\"state.read\",\"camera.write\"]",
                        "found %s local/cb 0" % (mods / "local" / "cb"),
                        "listed local/cb 1 - [\"state.read\",\"camera.write\",\"input.write\"]",
                        "camera 0 2 5 0 2 0 50", "resolve %s" % cache, "start", "frames 4", "keys F6 F7", "frames 1",
                        "keys", "frames 1", "pad 30 0 0 0 0", "frames 1", "pad 10 0 0 0 0", "frames 1",
                        "tab local/ca", "tab local/cb"])
    said = mod_lines(lines, "local/act")
    c.eq("actions: a setting no manifest has, one not a keybind, consume without input.write",
         said[:3], ["unknown UnknownNameError settings", "not a keybind ArgumentError", "consume PermissionError input.write"])
    c.eq("actions: held by its key, then by its chord (both buttons), released when either goes", said[3:],
         ["pressed 5 true", "released 6 false", "pressed 7 true", "released 8 false"])
    c.eq("actions: a chord's names in any case (\"L+R\")", mod_lines(lines, "local/con"), ["pressed 5", "pressed 7"])
    c.eq("actions: consume keeps the chord from the game while the chord holds it (one frame), not while the key does",
         sum(l.startswith("PAD ") and l.endswith("consume 0x30") for l in lines), 1)
    tabs = [l.split("\t", 1)[1] for l in lines if l.startswith("tab ")]   # (local/ca's, then local/cb's)
    c.eq("claims: the Mods tab names what a mod holds", tabs[0] if tabs else None, "Running. Holds the claim camera.")
    c.eq("claims: the Mods tab names the claim a mod was refused and its holder", tabs[1] if len(tabs) > 1 else None,
         "Running. Holds the claim input.pad. Refused the claim camera: local/ca holds it.")


# ---- rules and actors: handles with methods, a list of records, records inside records, filtered events (M7) ----

RULES_ACTORS = r"""
import rules, { damageTaken, damageDealt, remove } from "longshot/rules";
import actors, { spawned, removed, died, list, info, alive } from "longshot/actors";
const out = [];
const r1 = damageTaken.add({ scale: 0.5, min: 1 });
const r2 = damageDealt.add({ scale: 2, where: { target: "Enemy_Octorok", sourceKind: "player", damage: { min: 1, max: 8 } } });
const proto = Object.getPrototypeOf(r1);
out.push("rule:" + typeof r1 + ":" + Object.getPrototypeOf(proto) + ":" + Object.isFrozen(proto) + ":" + Object.isFrozen(r1)
  + ":" + typeof r1.remove + ":" + (r1[Symbol.dispose] === r1.remove) + ":" + Object.keys(r1).length
  + ":" + (Object.getPrototypeOf(r2) === proto) + ":" + (rules.remove === remove));
for (const bad of [{ scale: -1 }, { scale: 2000 }, { where: { target: "a b" } }, { where: { nope: 1 } }, { where: 5 },
                   { where: { damage: { min: -1 } } }, { where: { damage: { least: 1 } } }])
  try { damageTaken.add(bad); out.push("took"); } catch (e) { out.push(e.name); }
try { remove({ id: 1, generation: 1 }); out.push("forged took"); } catch (e) { out.push("forged:" + e.name); }
try { info(r1); out.push("kind took"); } catch (e) { out.push("kind:" + e.name); }
const bare = r1.remove;
try { bare(); out.push("bare took"); } catch (e) { out.push("bare:" + e.name); }
out.push("removed:" + r1.remove() + ":" + remove(r1));
const r3 = damageTaken.add({ add: 1 });
r3[Symbol.dispose]();
out.push("disposed:" + remove(r3));
log.info(out.join(" "));
spawned.on((e) => log.info("spawned " + e.type + " " + e.key + " " + alive(e.actor)));
spawned.on((e) => log.info("octorok " + e.key), { type: "Enemy_Octorok" });
spawned.on((e) => log.info("pair " + e.key), { type: "Enemy_Octorok", key: "1.1" });   // (two fields: both must hold)
spawned.on((e) => log.info("pair wrong " + e.key), { type: "Enemy_Octorok", key: "2.1" });
spawned.on((e) => log.info("pair wrong " + e.key), { type: "Npc_Mido", key: "1.1" });
spawned.on((e) => log.info("file " + e.type + "/" + e.file + " " + info(e.actor).file), { file: "Npc_Mido_Child" });
spawned.on((e) => log.info("file wrong " + e.key), { type: "Enemy_Octorok", file: "Npc_Mido_Child" });
removed.on((e) => log.info("removed " + e.type + "/" + e.file + " " + e.actor.alive() + " " + (info(e.actor) === null)));
died.on((e) => log.info("died " + e.type));
try { spawned.on(() => {}, { kind: "x" }); log.info("filter took"); } catch (e) { log.info("filter:" + e.name); }
try { spawned.on(() => {}, { type: 5 }); log.info("filter took"); } catch (e) { log.info("filter type:" + e.name); }
let n = 0;
game.update.on(() => {
  n++;
  const l = list();
  log.info("list " + n + " " + l.length + " " + Object.isFrozen(l) + " " + (l.length ? Object.isFrozen(l[0]) : "-") + " "
    + l.map((a) => a.type + ":" + a.life + "/" + a.maxLife + ":" + a.actor.info().life + ":" + a.key).join(",")
    + " " + list({ type: "Npc_Mido" }).length);
});
"""


def fnv1a(name):
    """The scripted game's flag hash (tests/modrt_test.c modrt_game_flag_hash), which rules.c names a type by there"""
    h = 2166136261
    for b in name.encode("utf-8"):
        h = ((h ^ b) * 16777619) & 0xffffffff
    return h


def check_rules_actors(exe, tmp, c):
    mid = "local/rules"
    lines = run_direct(exe, tmp, "rules", RULES_ACTORS, grant=("state.read", "state.write", "actors.read"),
                       before=["actor 0x100 Enemy_Octorok 8 8", "actor 0x200 Npc_Mido - -", "actorfile 0x200 Npc_Mido_Child"],
                       after=["published", "frames 1", "rules", "published", "actor 0x100 Enemy_Octorok 0 8", "frames 1",
                              "actorgone 0x200", "frames 1", "published"])
    said = mod_lines(lines, mid)
    c.eq("rules: a Rule handle, its methods on a frozen prototype of its own, no data, its dispose its remove; checks",
         said[0] if said else None,
         "rule:object:null:true:true:function:true:0:true:true ArgumentError ArgumentError ArgumentError ArgumentError "
         "ArgumentError ArgumentError ArgumentError forged:ArgumentError kind:ArgumentError bare:ArgumentError "
         "removed:true:false disposed:false")
    c.eq("actors: a filter with a field it lacks, or of the wrong type, is refused at on()",
         [l for l in said if l.startswith("filter")], ["filter:ArgumentError", "filter type:ArgumentError"])
    c.eq("rules: nothing reaches the game before the frame's end, then one table", [l for l in lines if l.startswith("published")],
         ["published 0", "published 1", "published 1"])
    rules = [l for l in lines if l.startswith("rule ") or l.startswith("rules ")]
    c.eq("rules: the table holds the rules still there, in order, with their where",
         rules, ["rules 1", "rule dealt 2 - - - %d player 1 8" % fnv1a("Enemy_Octorok")])
    c.eq("actors: spawned (filtered by type, by file), the list a frame's snapshots (frozen), died, removed (stale after)",
         [l for l in said[1:] if not l.startswith("filter")],
         ["list 1 0 true -  0",   # (an empty list joins to "", between its two spaces)
          "spawned Enemy_Octorok 1.1 true", "octorok 1.1", "pair 1.1", "spawned Npc_Mido 2.1 true",
          "file Npc_Mido/Npc_Mido_Child Npc_Mido_Child",
          "list 2 2 true true Enemy_Octorok:8/8:8:1.1,Npc_Mido:null/null:null:2.1 1",
          "died Enemy_Octorok",
          "list 3 2 true true Enemy_Octorok:0/8:0:1.1,Npc_Mido:null/null:null:2.1 1",
          "removed Npc_Mido/Npc_Mido_Child false true"])
    c.true("actors: the service is watched while the mod holds actors.read", "actors watch 1" in lines, "\n".join(lines))

    # no actors.read: on() refused, and the service never watched
    lines = run_direct(exe, tmp / "noread", "rules2",
                       'import { spawned } from "longshot/actors";\n'
                       'try { spawned.on(() => {}); log.info("took"); } catch (e) { log.info(e.name); }\n',
                       grant=("state.read",), after=["frames 2", "published"])
    c.eq("actors: on() without actors.read", mod_lines(lines, "local/rules2"), ["PermissionError"])
    c.true("actors: no mod with actors.read, nothing watched", "actors watch 1" not in lines, "\n".join(lines))
    c.true("rules: no rule ever set, nothing published", "published 0" in lines, "\n".join(lines))


PLAYER_MOVE = r"""
const out = [];
for (const p of [{ x: 1, y: 2, z: -3 }, { x: 4, y: 5, z: 6 }, { x: NaN, y: 0, z: 0 }, { x: 2e6, y: 0, z: 0 }])
  try { out.push(String(player.setPosition(p))); } catch (e) { out.push(e.name); }
log.info("move " + out.join(",") + " " + has("player.setPosition"));
"""


def check_player_move(exe, tmp, c):
    """player.setPosition (host/modapi/actors.c: state.write, checked at the call, queued by Link's address, handed to
    the actor service with the frame's other actor writes; a later call in the frame wins)"""
    base = ["state play test-field child 12", "player 1 12 12 0 0 0 0"]
    lines = run_direct(exe, tmp, "move", PLAYER_MOVE, grant=("state.read", "state.write"), before=base,
                       after=["frames 2"])
    c.eq("player.setPosition: true in play twice (the later wins), NaN and 2,000 km refused", mod_lines(lines, "local/move"),
         ["move true,true,ArgumentError,ArgumentError true"])
    c.eq("player.setPosition: handed over once, by Link's address, the frame's last",
         [l for l in lines if l.startswith("actorwrite ")], ["actorwrite @4000 - 4,5,6"])
    lines = run_direct(exe, tmp, "move2", PLAYER_MOVE, grant=("state.read", "state.write"),
                       before=["state title", "player 0 12 12 0 0 0 0"], after=["frames 2"])
    c.eq("player.setPosition: false outside play (no Link), nothing handed over", mod_lines(lines, "local/move2"),
         ["move false,false,ArgumentError,ArgumentError true"])
    c.true("player.setPosition: outside play nothing handed", not any(l.startswith("actorwrite") for l in lines),
           "\n".join(lines))
    lines = run_direct(exe, tmp, "move3", PLAYER_MOVE, grant=("state.read", "state.write"), before=base + ["nocontroller"],
                       after=["frames 2"])
    c.eq("player.setPosition: false when his controller is not the game's", mod_lines(lines, "local/move3"),
         ["move false,false,ArgumentError,ArgumentError true"])
    lines = run_direct(exe, tmp, "move4", PLAYER_MOVE, grant=("state.read",), before=base, after=["frames 2"])
    c.true("player.setPosition: without state.write PermissionError, nothing handed",
           any("PermissionError" in l for l in mod_lines(lines, "local/move4")) and
           not any(l.startswith("actorwrite") for l in lines), "\n".join(lines))


PLAYER_LIFE = r"""
import { flags, update } from "longshot/game";
let n = 0;
update.on(() => {
  if (n++ === 0) log.info("life " + player.set({ life: 8 }));
  else if (n === 3) log.info("by name " + flags.set("PlayerStatus.Life", 6));
});
"""


PLAYER_LIFE_KEPT = r"""
import { flags, update } from "longshot/game";
let n = 0;
update.on(() => {
  n++;
  if (n === 2) log.info("set " + flags.set("PlayerStatus.Life", 8));
  else if (n > 2) log.info("reads " + flags.get("PlayerStatus.Life"));
});
"""


def check_player_life(exe, tmp, c):
    """A write of Link's life (player.set's life, or game.flags.set of PlayerStatus.Life) goes to his life component too,
    by his address under state.write (host/modapi/actors.c modrt_actor_player_life): the game copies that component into
    the flag each frame, so the flag alone was undone a frame later (the feature suite's first game run, 2026-11-20)"""
    base = ["state play test-field child 12", "player 1 12 12 0 0 0 0", "flag PlayerStatus.MaxLife 12",
            "flag PlayerStatus.Life 12", "flag PlayerStatus.CurrentRupee 10"]
    lines = run_direct(exe, tmp, "life", PLAYER_LIFE, grant=("state.read", "state.write"), before=base,
                       after=["frames 5"])
    c.eq("player life: both writes taken", [l for l in mod_lines(lines, "local/life") if l.startswith(("life ", "by name "))],
         ["life true", "by name true"])
    c.eq("player life: each handed to Link's life component, by his address",
         [l for l in lines if l.startswith("actorwrite ")], ["actorwrite @4000 8 -", "actorwrite @4000 6 -"])
    # (the game's frame as a run saw it: his component copied into the flag first, then his update, where the component's
    #  write is made: the flag read 12 for a frame after the write of 8, with the old life back over it)
    lines = run_direct(exe, tmp, "life3", PLAYER_LIFE_KEPT, grant=("state.read", "state.write"), before=base + ["lifecopy"],
                       after=["frames 6"])
    c.eq("player life: a write of 8 read back 8 every frame after, the game's copy of his old life not seen",
         [l for l in mod_lines(lines, "local/life3") if l.startswith(("set ", "reads "))],
         ["set true", "reads 8", "reads 8", "reads 8", "reads 8"])
    c.true("player life: the frames after the write logged (flag and life component), for a game run",
           any("Link's life written 8, frame +1: PlayerStatus.Life 12, his life component 8 (the game's copy came first"
               in l for l in lines), "\n".join(lines))
    lines = run_direct(exe, tmp, "life2", PLAYER_LIFE, grant=("state.read", "state.write"),
                       before=["state play test-field child 12", "flag PlayerStatus.MaxLife 12", "flag PlayerStatus.Life 12",
                               "flag PlayerStatus.CurrentRupee 10"], after=["frames 5"])
    c.true("player life: with no Link actor, the flag only (nothing handed)",
           not any(l.startswith("actorwrite") for l in lines), "\n".join(lines))


ACTOR_HITS = r"""
import { damaged, spawned, light } from "longshot/actors";
damaged.on((e) => log.info(["hit", e.type, typeof e.key === "string", e.amount, e.life, e.sourceKind,
  e.frame > 0].join(" ")));
damaged.on((e) => log.info("octorok " + e.amount), { type: "Enemy_Octorok" });
spawned.on((e) => log.info("light " + e.type + " " + light(e.actor) + " " + e.actor.light()));
log.info("has " + has("actors.damaged") + " " + has("actors.light"));
"""


def check_actor_hits(exe, tmp, c):
    """actors.damaged (host/modapi/actors.c over the rules' notes: the damage watch on while a mod listens, each hit told
    as its listed actor, filtered; one the list lacks left out) and actors.light (checked at the call, handed over)"""
    grant = ("state.read", "actors.read", "actors.write")
    lines = run_direct(exe, tmp, "hits", ACTOR_HITS, grant=grant,
                       before=["state play test-field child 12", "actor 0x100 Enemy_Octorok 8 8",
                               "actor 0x200 Weapon_Bomb - -"],
                       after=["frames 1", "hit 0x100 8 6 2 player", "hit 0x200 0 0 3 -", "hit 0x900 4 0 9 other",
                              "frames 1", "hit 0x100 6 0 10 other", "frames 1"])
    said = mod_lines(lines, "local/hits")
    c.eq("actors.damaged and actors.light are there", [l for l in said if l.startswith("has ")], ["has true true"])
    c.eq("actors.damaged: each hit of a listed actor, its amount, life and source kind; one the list lacks left out",
         [l for l in said if l.startswith("hit ")],
         ["hit Enemy_Octorok true 2 6 player true", "hit Weapon_Bomb true 3 0  true", "hit Enemy_Octorok true 10 0 other true"])
    c.eq("actors.damaged: a filter by type", [l for l in said if l.startswith("octorok ")], ["octorok 2", "octorok 10"])
    c.true("actors.damaged: the rules' notes watched while a mod listens", "damage watch 1" in lines, "\n".join(lines))
    c.eq("actors.light: true for a bomb (twice in a frame, one light), false for an Octorok",
         sorted(l for l in said if l.startswith("light ")), ["light Enemy_Octorok false false", "light Weapon_Bomb true true"])
    c.eq("actors.light: handed over once", [l for l in lines if l.startswith("light ")], ["light 2.1"])
    # no listener: never watched
    lines = run_direct(exe, tmp, "hits2", 'import { spawned } from "longshot/actors";\nspawned.on(() => {});\n',
                       grant=grant, before=["state play test-field child 12", "actor 0x100 Enemy_Octorok 8 8"],
                       after=["frames 1", "hit 0x100 8 6 2 player", "frames 1"])
    c.true("actors.damaged: no listener, the notes never watched", "damage watch 1" not in lines, "\n".join(lines))



BEHAVIOUR = r"""
import { component, attach, stats, stateFor } from "longshot/behaviour";
const say = (s) => log.info(s);
say("before " + stats().listening + " " + stats().types);
const C = component("test.Flee", {
  rate: 10,
  state: () => ({ updates: 0, hits: 0 }),
  onSpawn(a, s) { say("spawn " + a.type + " " + (a.life ?? "-")); },
  onUpdate(a, s, dt) { s.updates++; if (dt <= 0 || dt > 0.2) say("bad dt " + dt); },
  onDamaged(a, s, hit) { s.hits++; say("damaged " + a.type + " " + hit.amount + " " + hit.life); },
  onDied(a, s) { say("died " + a.type + " after " + s.hits + " hits"); },
  onRemoved(a, s) { say("removed " + a.type + " " + s.updates); },
});
for (const bad of [["x", {}], ["test.Flee", {}], ["test.Two", { rate: 0 }], ["test.Three", { onSpawn: 1 }], ["test.Four", { other() {} }]])
  try { component(...bad); say("took " + bad[0]); } catch (e) { say("refused " + e.name); }
try { attach("a b", C); } catch (e) { say("attach " + e.name); }
say("defined " + stats().listening);
const h = attach("Enemy_Octorok", C);
say("attached " + stats().types + " " + stats().listening);
let n = 0;
game.update.on(() => {
  n++;
  if (n === 50) {
    say("at40 " + JSON.stringify({ ...stats(), updates: stats().updates > 0 }));
    h.off();
    say("off " + stats().types + " " + stats().actors + " " + stats().states + " " + stats().listening);
  }
});
"""

BEHAVIOUR_CAP = r"""
import { component, attach, stats } from "longshot/behaviour";
const per = [];
let frameCalls = 0;
for (const name of ["cap.A", "cap.B", "cap.C"])
  attach("Obj_Pot", component(name, { rate: "frame", onUpdate() { frameCalls++; } })), attach("Npc_Mido", name);
let n = 0;
game.update.on(() => {
  per.push(frameCalls);
  frameCalls = 0;
  if (++n === 4) log.info("cap " + JSON.stringify({ actors: stats().actors, dropped: stats().dropped > 0, max: Math.max(...per.slice(1)) }));
});
"""

BEHAVIOUR_SPIN = r"""
import { component, attach } from "longshot/behaviour";
attach("Enemy_Octorok", component("spin.Loop", { rate: "frame", onUpdate() { for (;;) {} } }));
"""


def check_behaviour(exe, tmp, c):
    """longshot/behaviour (modapi/behaviour/runtime.js, in the mod's own runtime): a scripted component's dispatch from the
    actors' events and the frame's snapshot: spawn, onUpdate at its rate, damage, death, the state dropped at removal and
    at off(); nothing subscribed before something is attached (gate 5); the caps (actors with state, onUpdate calls a
    frame); and a component's time counted in the mod's own budget"""
    grant = ("state.read", "actors.read", "actors.write")
    lines = run_direct(exe, tmp, "behaviour", BEHAVIOUR, grant=grant,
                       before=["state play test-field child 12", "actor 0x100 Enemy_Octorok 8 8", "actor 0x200 Npc_Mido - -"],
                       after=["frames 3", "hit 0x100 8 6 2 player", "frames 2", "actor 0x300 Enemy_Octorok 4 4", "frames 2",
                              "hit 0x100 6 0 6 other", "actor 0x100 Enemy_Octorok 0 8", "frames 2", "frames 30", "actorgone 0x300",
                              "frames 6", "frames 10"])
    said = mod_lines(lines, "local/behaviour")
    c.eq("behaviour: nothing listened to before a component is attached", [l for l in said if l.startswith(("before", "defined"))],
         ["before false 0", "defined false"])
    c.eq("behaviour: component() and attach() refuse what is not one",
         [l for l in said if l.startswith(("refused", "took", "attach "))],
         ["refused ArgumentError"] * 5 + ["attach ArgumentError"])
    c.eq("behaviour: attached: the type's actors there now spawned, the update listened to", [l for l in said if l.startswith("attached")],
         ["attached 1 true"])
    c.eq("behaviour: onSpawn for the Octoroks only (the one there, the one that came), with their snapshot",
         [l for l in said if l.startswith("spawn")], ["spawn Enemy_Octorok 8", "spawn Enemy_Octorok 4"])
    c.eq("behaviour: onDamaged with the hit, onDied with the state it kept (in a frame, died before damaged: the events' order)",
         [l for l in said if l.startswith(("damaged", "died"))],
         ["damaged Enemy_Octorok 2 6", "died Enemy_Octorok after 1 hits", "damaged Enemy_Octorok 6 0"])
    removed = [l for l in said if l.startswith("removed")]
    c.true("behaviour: onRemoved once, its state there; onUpdate at 10 a second (some 5 calls in the half second it lived), "
           "dt its wait", len(removed) == 1 and removed[0].startswith("removed Enemy_Octorok ") and
           3 <= int(removed[0].split()[-1]) <= 7 and not any(l.startswith("bad dt") for l in said), "\n".join(said))
    at40 = [l for l in said if l.startswith("at40 ")]
    c.true("behaviour: the removed actor's state dropped (one actor left with state)", at40 and
           json.loads(at40[0][5:])["actors"] == 1 and json.loads(at40[0][5:])["updates"], "\n".join(said))
    c.eq("behaviour: off(): its states dropped and nothing listened to any more", [l for l in said if l.startswith("off ")],
         ["off 0 0 0 false"])
    c.true("behaviour: the damage watch on while a component is attached (its onDamaged's subscription)",
           "damage watch 1" in lines, "\n".join(lines))
    # gate 5: imported and a component defined, nothing attached: no watch at all
    lines = run_direct(exe, tmp, "behaviour0", 'import { component, stats } from "longshot/behaviour";\n'
                       'component("idle.One", { onUpdate() {}, onDamaged() {} });\n'
                       'game.update.on(() => log.info("idle " + JSON.stringify(stats())));\n', grant=grant,
                       before=["state play test-field child 12", "actor 0x100 Enemy_Octorok 8 8"], after=["frames 2"])
    idle = [l for l in mod_lines(lines, "local/behaviour0") if l.startswith("idle ")]
    c.true("behaviour: a component attached to nothing costs nothing (no subscription: no update listener, no damage watch)",
           idle and json.loads(idle[-1][5:])["listening"] is False and json.loads(idle[-1][5:])["types"] == 0 and
           "damage watch 1" not in lines, "\n".join(lines))
    # the caps: 256 actors with state (the others counted), 512 onUpdate calls a frame
    lines = run_direct(exe, tmp, "behaviourcap", BEHAVIOUR_CAP, grant=grant,
                       before=["state play test-field child 12", "actors 400 0x10000"], after=["frames 5"])
    cap = [l for l in mod_lines(lines, "local/behaviourcap") if l.startswith("cap ")]
    c.true("behaviour: at most 256 actors with state, the others dropped and counted; at most 512 onUpdate calls a frame",
           cap and json.loads(cap[0][4:]) == {"actors": 256, "dropped": True, "max": 512}, "\n".join(lines[-30:]))
    # a component's time is the mod's: an endless onUpdate faults, three times, and the mod stops
    lines = run_direct(exe, tmp, "behaviourspin", BEHAVIOUR_SPIN, grant=grant,
                       before=["state play test-field child 12", "actor 0x100 Enemy_Octorok 8 8"], after=["frames 4", "faults"])
    c.true("behaviour: an endless onUpdate is the mod's fault, in its budget (the mod stops after three)",
           any(l.startswith("gone local/behaviourspin: stopped after 3 faults") for l in lines), "\n".join(lines[-20:]))

ACTOR_LIFE = r"""
import { actorLife } from "longshot/rules";
const out = [];
const r = actorLife.add({ scale: 2, where: { target: "Enemy_Octorok" } });
actorLife.add({ add: 4, min: 2, max: 40 });
for (const bad of [{ scale: -1 }, { min: 0 }, { max: 1001 }, { add: 2000 }, { where: { target: "a b" } }])
  try { actorLife.add(bad); out.push("took"); } catch (e) { out.push(e.name); }
log.info("life " + typeof r + " " + out.join(",") + " " + has("rules.actorLife.add"));
let n = 0;
game.update.on(() => { if (++n === 2) log.info("removed " + r.remove()); });
"""


def check_actor_life(exe, tmp, c):
    """rules.actorLife.add (host/modapi/rules.c: checked at the call, a Rule handle, the side spawn in the one table the
    game's side splits)"""
    lines = run_direct(exe, tmp, "life", ACTOR_LIFE, grant=("state.read", "state.write"),
                       before=["state play test-field child 12"], after=["frames 1", "rules", "frames 2", "rules"])
    c.eq("rules.actorLife.add: a Rule; each bad field ArgumentError", mod_lines(lines, "local/life")[:1],
         ["life object " + ",".join(["ArgumentError"] * 5) + " true"])
    got = [l for l in lines if l.startswith("rule")]
    c.eq("rules.actorLife: the rules handed to the game, side spawn, in order; then the removed one gone", got,
         ["rules 2", "rule spawn 2 - - - %d - - -" % fnv1a("Enemy_Octorok"), "rule spawn - 4 2 40 - - - -",
          "rules 1", "rule spawn - 4 2 40 - - - -"])


ACTOR_WRITES = r"""
import { ClaimError } from "longshot";
import { spawned, setLife, setPosition } from "longshot/actors";
import { rewards, remove } from "longshot/rules";
const out = [];
const r1 = rewards.add({ where: { location: "KokiriForest/00a1b2c3d4e5f607" }, give: { item: "Item_Bomb" } });
const r2 = rewards.add({ where: { location: "00A1B2C3D4E5F607" }, give: { item: "Item_Arrow" } });
const r3 = rewards.add({ where: { location: "/0123456789abcdef" }, give: { item: "Obj_Heart_Piece" } });
out.push("rewards:" + typeof r1 + ":" + (Object.getPrototypeOf(r1) === Object.getPrototypeOf(r2)) + ":" + remove(r2)
  + ":" + remove(r2) + ":" + r3.remove());
for (const bad of [{}, { where: { location: "KokiriForest/00a1b2c3d4e5f607" } }, { give: { item: "Item_Bomb" } },
                   { where: { location: "nope" }, give: { item: "Item_Bomb" } },
                   { where: { location: "0000000000000000" }, give: { item: "Item_Bomb" } },
                   { where: { location: "a b/00a1b2c3d4e5f607" }, give: { item: "Item_Bomb" } },
                   { where: { location: "00a1b2c3d4e5f607" }, give: { item: "a b" } }])
  try { rewards.add(bad); out.push("took"); } catch (e) { out.push(e.name); }
log.info(out.join(" "));
spawned.on((e) => {
  const w = [];
  for (const v of [0, 9, 1.5])
    try { w.push(String(setLife(e.actor, v))); } catch (x) { w.push(x.name); }
  w.push(String(e.actor.setLife(5)), String(setPosition(e.actor, { x: 1, y: 2, z: -3 })));
  try { setPosition(e.actor, { x: NaN, y: 0, z: 0 }); w.push("nan took"); } catch (x) { w.push(x.name); }
  try { setPosition(e.actor, { x: 2e6, y: 0, z: 0 }); w.push("far took"); } catch (x) { w.push(x.name); }
  log.info("write " + e.type + " " + w.join(","));
});
let n = 0;
game.update.on(() => { if (++n === 2) log.info("again " + r1.remove()); });
"""


def check_actor_writes(exe, tmp, c):
    """actors.setLife and setPosition (host/modapi/actors.c: checked at the call, queued, handed to the game after the
    frame's update listeners) and rules.rewards (host/modapi/rules.c: its table, the claim items.rewards)"""
    mid = "local/writes"
    grant = ("state.read", "state.write", "actors.read", "actors.write")
    lines = run_direct(exe, tmp, "writes", ACTOR_WRITES, grant=grant,
                       before=["state play test-field child 12", "actor 0x100 Enemy_Octorok 8 8",
                               "actor 0x200 Npc_Mido - -", "actor 0x300 Obj_Pot 6 6", "actor 0x400 Player 12 12",
                               "actor 0x500 Enemy_Keese 0 8"],
                       after=["frames 3"])
    said = mod_lines(lines, mid)
    c.eq("rewards: a Rule handle as the damage rules', removed once; each check refused with ArgumentError",
         said[0] if said else None,
         "rewards:object:true:true:false:true " + " ".join(["ArgumentError"] * 7))
    writes = sorted(l for l in said if l.startswith("write "))
    # (life: 0, above the maximum and a fraction refused, for an actor with a maximum; one without health, Link and a
    # defeated one false; position: an actor without a character controller false; NaN and 2,000 km refused)
    c.eq("actors: setLife and setPosition checked at the call", writes, sorted([
        "write Enemy_Octorok ArgumentError,ArgumentError,ArgumentError,true,true,ArgumentError,ArgumentError",
        "write Npc_Mido false,false,ArgumentError,false,true,ArgumentError,ArgumentError",
        "write Obj_Pot ArgumentError,ArgumentError,ArgumentError,true,false,ArgumentError,ArgumentError",
        "write Player ArgumentError,false,ArgumentError,false,true,ArgumentError,ArgumentError",
        "write Enemy_Keese ArgumentError,ArgumentError,ArgumentError,false,true,ArgumentError,ArgumentError"]))
    handed = [l for l in lines if l.startswith("actorwrite ")]
    c.eq("actors: the frame's writes handed to the game once, after update, one per actor (life and position merged)",
         sorted(handed), sorted(["actorwrite 1.1 5 1,2,-3", "actorwrite 2.1 - 1,2,-3", "actorwrite 3.1 5 -",
                                 "actorwrite 4.1 - 1,2,-3", "actorwrite 5.1 - 1,2,-3"]))
    c.eq("rewards: the table (the reward for a place still there, by id) at the frame's end, then none once removed",
         [l for l in lines if l.startswith("reward")], ["rewards 1", "reward 00a1b2c3d4e5f607 Item_Bomb", "rewards 0"])
    c.true("rewards: the first reward takes the claim items.rewards, the last removed gives it back",
           any("takes the claim items.rewards" in l for l in lines) and
           any("gives back the claim items.rewards" in l for l in lines), "\n".join(lines))

    # no actors.write: PermissionError, nothing handed over; no state.write: rewards refused
    lines = run_direct(exe, tmp / "nowrite", "writes2",
                       'import { spawned, setLife } from "longshot/actors";\n'
                       'import { rewards } from "longshot/rules";\n'
                       'try { rewards.add({ where: { location: "00a1b2c3d4e5f607" }, give: { item: "Item_Bomb" } }); '
                       'log.info("took"); } catch (e) { log.info(e.name); }\n'
                       'spawned.on((e) => { try { setLife(e.actor, 1); log.info("took"); } catch (x) { log.info(x.name); } });\n',
                       grant=("state.read", "actors.read"), before=["state play test-field child 12",
                                                                     "actor 0x100 Enemy_Octorok 8 8"],
                       after=["frames 2"])
    c.eq("actors: setLife without actors.write, rewards without state.write", mod_lines(lines, "local/writes2"),
         ["PermissionError", "PermissionError"])
    c.true("actors: nothing handed to the game without actors.write", not any(l.startswith("actorwrite") for l in lines),
           "\n".join(lines))


GIFTS = r"""
import { rewards } from "longshot/rules";
const out = [];
rewards.add({ where: { gives: "Item_Melody_SariaSong", map: "LostWoods" }, give: { item: "Item_Hookshot" } });
rewards.add({ where: { gives: "Item_Bottle_Empty", giver: "00a1b2c3d4e5f607" }, give: { item: "Item_Bomb" } });
rewards.add({ where: { location: "00a1b2c3d4e5f607" }, give: { item: "Item_Arrow" } });
for (const bad of [{ where: { gives: "a b" }, give: { item: "Item_Bomb" } },
                   { where: { gives: "Item_Bomb", location: "00a1b2c3d4e5f607" }, give: { item: "Item_Bomb" } },
                   { where: { location: "00a1b2c3d4e5f607", map: "X" }, give: { item: "Item_Bomb" } },
                   { where: { gives: "Item_Bomb", giver: "nope" }, give: { item: "Item_Bomb" } },
                   { where: { gives: "Item_Bomb", map: "a/b" }, give: { item: "Item_Bomb" } }])
  try { rewards.add(bad); out.push("took"); } catch (e) { out.push(e.name); }
log.info(out.join(" "));
"""


def check_gifts(exe, tmp, c):
    """rules.rewards' gifts (where.gives: host/modapi/rules.c, its table beside the drops' one, host/game/rewards.c's own
    checks are tests/test_game_rewards.py's)"""
    lines = run_direct(exe, tmp, "gifts", GIFTS, grant=("state.read", "state.write"),
                       before=["state play test-field child 12"], after=["frames 2"])
    c.eq("gifts: each bad one ArgumentError", mod_lines(lines, "local/gifts")[:1], [" ".join(["ArgumentError"] * 5)])
    c.eq("gifts: the gifts' table and the drops' at the frame's end",
         [l for l in lines if l.startswith("gift") or l.startswith("reward")],
         ["gifts 2", "gift Item_Melody_SariaSong LostWoods - Item_Hookshot", "gift Item_Bottle_Empty - giver Item_Bomb",
          "rewards 1", "reward 00a1b2c3d4e5f607 Item_Arrow"])


SKIPS = r"""
import { skips, remove } from "longshot/rules";
const out = [];
const a = skips.add({ event: "Ev_First" });
const b = skips.add({ event: "Ev_Second" });
skips.add({ event: "Ev_First" });   // (the same name twice: once in the table)
out.push(typeof a + ":" + remove(b) + ":" + remove(b));
for (const bad of [{}, { event: "" }, { event: "a b" }, { event: "x".repeat(80) }])
  try { skips.add(bad); out.push("took"); } catch (e) { out.push(e.name); }
log.info(out.join(" "));
let n = 0;
game.update.on(() => { if (++n === 2) log.info("again " + a.remove()); });
"""


def check_skips(exe, tmp, c):
    """rules.skips (host/modapi/rules.c: its Rule handles, checked at the call, each name once in the table handed to the
    game at the rules' point; host/game/skips.c's own checks are tests/test_game_skips.py's)"""
    lines = run_direct(exe, tmp, "skips", SKIPS, grant=("state.read", "state.write"),
                       before=["state play test-field child 12"], after=["frames 3"])
    c.eq("skips: a Rule handle, removed once; each bad rule ArgumentError", mod_lines(lines, "local/skips")[:1],
         ["object:true:false " + " ".join(["ArgumentError"] * 4)])
    c.eq("skips: the table (each name once) at the frame's end, then the rest once one is removed",
         [l for l in lines if l.startswith("skip")], ["skips 1", "skip Ev_First", "skips 1", "skip Ev_First"])
    lines = run_direct(exe, tmp / "noskip", "skips2",
                       'import { skips } from "longshot/rules";\n'
                       'try { skips.add({ event: "Ev_First" }); log.info("took"); } catch (e) { log.info(e.name); }\n',
                       grant=("state.read",), before=["state play test-field child 12"], after=["frames 1"])
    c.eq("skips: without state.write, PermissionError", mod_lines(lines, "local/skips2"), ["PermissionError"])


SPAWN = r"""
import { spawn, remove } from "longshot/actors";
const keys = [];
const show = (tag, p) => p.then((k) => { log.info(tag + " " + k); if (k) keys.push(k); }, (e) => log.info(tag + " threw " + e.name));
const o = { x: 0, y: 0, z: 0 };
const bad = [{}, { type: "Obj_Pot" }, { position: o }, { type: "bad name!", position: o }, { type: "", position: o },
  { type: "Obj_Pot", position: { x: 0, y: 0 } }, { type: "Obj_Pot", position: { x: NaN, y: 0, z: 0 } },
  { type: "Obj_Pot", position: { x: 2e6, y: 0, z: 0 } }, { type: "Obj_Pot", position: o, rotation: { yaw: 4000 } },
  { type: "A".repeat(64), position: o }];
log.info("bad " + bad.map((a) => { try { spawn(a); return "took"; } catch (e) { return e.name; } }).join(","));
show("a", spawn({ type: "Obj_Pot_Middle", position: { x: 1, y: 2, z: 3 }, rotation: { yaw: 90 } }));
show("b", spawn({ type: "Enemy_Octorok", position: { x: 4, y: 0, z: 0 } }));
let done = false;
game.update.on(() => {
  if (done || !keys.length)
    return;
  done = true;
  log.info("remove " + [remove(keys[0]), remove(keys[0]), remove("9.9")].join(","));
});
"""

SPAWN_LIMITS = r"""
import { spawn } from "longshot/actors";
const at = { type: "Obj_Pot", position: { x: 0, y: 0, z: 0 } };
const tries = () => { const r = []; for (let i = 0; i < 9; i++) { try { spawn(at); r.push("ok"); } catch (e) { r.push(e.name); } } return r.join(","); };
log.info("first " + tries());
let n = 0;
game.update.on(() => { if (++n === 61 || n === 122) log.info("later " + tries()); });
"""


def check_spawn(exe, tmp, c):
    """actors.spawn and actors.remove (host/modapi/spawn.c over the scripted spawner in host/game/spawn.c's place): the
    checks at the call, the slot asked for, the Promise settled with the list's key once made and listed, null when the
    game does not make it, remove() only of the mod's own, the limits, everything removed when the mod stops, null
    outside play, NotAvailableError in a co-op room, PermissionError without actors.spawn"""
    mid = "local/spawn"
    grant = ("state.read", "actors.spawn")
    lines = run_direct(exe, tmp, "spawn", SPAWN, grant=grant, before=["state play test-field child 12"],
                       after=["spawnmade 1 0x700", "actor 0x700 Obj_Pot_Middle - -", "spawnend 2 3", "frames 3",
                              "spawnend 1 6", "actorgone 0x700", "frames 2"])
    said = mod_lines(lines, mid)
    c.eq("spawn: each bad argument refused with ArgumentError, nothing asked", said[:1],
         ["bad " + ",".join(["ArgumentError"] * 10)])
    asks = [l for l in lines if l.startswith("spawnask ")]
    c.eq("spawn: the two good ones asked of the spawner, at their place, turned (yaw 90: forward +x)", asks,
         ["spawnask 1 Obj_Pot_Middle 1,2,3 1.00,0.00", "spawnask 2 Enemy_Octorok 4,0,0 0.00,1.00"])
    c.eq("spawn: settled with the list's key once made and listed; null when the game gave it up; remove() its own once",
         sorted(said[1:]), sorted(["a 1.1", "b null", "remove true,false,false"]))
    order = [l for l in lines if l.startswith(("spawnremove", "spawnrelease", "actors watch"))]
    c.eq("spawn: the list watched while a key is wanted; the ended slot released, the removed one once it ended", order,
         ["actors watch 1", "spawnrelease 2", "spawnremove 1", "actors watch 0", "spawnrelease 1"])

    # limits: 8 calls a second (the ninth LimitError), 16 at once; the mods' slots full
    lines = run_direct(exe, tmp / "limits", "spawnl", SPAWN_LIMITS, grant=grant, before=["state play test-field child 12"],
                       after=["frames 125"])
    said = mod_lines(lines, "local/spawnl")
    c.eq("spawn: at most 8 calls in 60 frames, at most 16 spawned or waiting at once (LimitError past either)", said,
         ["first " + ",".join(["ok"] * 8 + ["LimitError"]), "later " + ",".join(["ok"] * 8 + ["LimitError"]),
          "later " + ",".join(["LimitError"] * 9)])
    c.eq("spawn: 16 asked, no more", len([l for l in lines if l.startswith("spawnask ")]), 16)

    # the mod stops: everything it asked for or spawned removed; the ended slots released
    lines = run_direct(exe, tmp / "stop", "spawns", 'import { spawn } from "longshot/actors";\n'
                       'spawn({ type: "Obj_Pot", position: { x: 0, y: 0, z: 0 } });\n'
                       'spawn({ type: "Obj_Pot", position: { x: 1, y: 0, z: 0 } });\n',
                       grant=grant, before=["state play test-field child 12"],
                       after=["spawnmade 1 0x900", "actor 0x900 Obj_Pot - -", "frames 1", "stopall", "frames 1",
                              "spawnend 1 6", "frames 1"])
    c.eq("spawn: a stopped mod's actors removed, waiting or made; each slot released once it ended",
         [l for l in lines if l.startswith(("spawnremove", "spawnrelease"))],
         ["spawnremove 1", "spawnremove 2", "spawnrelease 2", "spawnrelease 1"])

    # outside play: null, nothing asked; in a co-op room: NotAvailableError naming actors.spawn; no slot: LimitError
    room = ('import { spawn } from "longshot/actors";\n'
            'const at = { type: "Obj_Pot", position: { x: 0, y: 0, z: 0 } };\n'
            'const one = (tag) => { try { spawn(at).then((k) => log.info(tag + " " + k)); } catch (e) { '
            'log.info(tag + " " + e.name + " " + e.feature + " " + e.message); } };\n'
            'one("title");\n'
            'game.update.on(() => { one("frame"); });\n')
    lines = run_direct(exe, tmp / "room", "spawnr", room, grant=grant, before=["state title - child 12"],
                       after=["frames 1", "cooproom 1", "state play test-field child 12", "frames 1", "cooproom 0",
                              "spawnfull", "frames 1"])
    said = mod_lines(lines, "local/spawnr")
    c.eq("spawn: null outside play; NotAvailableError in a co-op room (a shared-world event when co-op lands); LimitError "
         "when the mods' slots are full", [s.split(":")[0] if "NotAvailableError" in s else s for s in said[:4]],
         ["title null", "frame null", "frame NotAvailableError actors.spawn longshot/actors spawn()",
          "frame LimitError undefined longshot/actors spawn(): the mods together have 64 actors spawned or waiting, the most "
          "there may be"])
    c.true("spawn: the co-op refusal names #68", any("shared-world event when co-op lands (#68)" in s for s in said),
           "\n".join(said))
    c.true("spawn: nothing asked outside play or in a room", not any(l.startswith("spawnask") for l in lines),
           "\n".join(lines))

    # no actors.spawn: PermissionError for both
    lines = run_direct(exe, tmp / "noperm", "spawnp", 'import { spawn, remove } from "longshot/actors";\n'
                       'for (const f of [() => spawn({ type: "Obj_Pot", position: { x: 0, y: 0, z: 0 } }), () => remove("1.1")])'
                       ' { try { f(); log.info("took"); } catch (e) { log.info(e.name); } }\n',
                       grant=("state.read", "actors.read", "actors.write"), before=["state play test-field child 12"])
    c.eq("spawn: spawn and remove need actors.spawn (actors.write is not it)", mod_lines(lines, "local/spawnp"),
         ["PermissionError", "PermissionError"])


ATTACH = r"""
import { attach, detach, attached, list } from "longshot/actors";
let n = 0;
const one = (t) => list({ type: t })[0];
game.update.on(() => {
  if (!one("Player"))
    return;   // (the list is made at the first poll, after the first update)
  n++;
  if (n === 1) {
    const oct = one("Enemy_Octorok"), link = one("Player"), pot = one("Obj_Pot"), held = list({ type: "Obj_Pot" })[1];
    const bad = [];
    for (const f of [() => attach(oct.actor, link.actor, {}), () => attach(oct.actor, link.actor, { bone: "" }),
                     () => attach(oct.actor, link.actor, { bone: "Head Bone" }),
                     () => attach(oct.actor, link.actor, { bone: "x".repeat(64) }),
                     () => attach(oct.actor, link.actor, { bone: "Head", offset: { x: 1, y: 2 } }),
                     () => attach(oct.actor, link.actor, { bone: "Head", offset: { x: 1e4, y: 0, z: 0 } }),
                     () => attach(oct.actor, link.actor, { bone: "Head", rotation: { yaw: NaN } }),
                     () => attach(oct.actor, link.actor, { bone: "Head", mode: "multiBone" }),
                     () => attach(oct.actor, oct.actor, { bone: "Head" }),
                     () => attach(link.actor, oct.actor, { bone: "Head" })])
      try { f(); bad.push("took"); } catch (e) { bad.push(e.name); }
    log.info("bad " + bad.join(","));
    log.info("a " + attach(pot.actor, link.actor, { bone: "Weapon_R", offset: { x: 0, y: 0.1, z: 0 }, rotation: { yaw: 90 },
      mode: "trans" }) + " " + attached(pot.actor) + " held " + attach(held.actor, link.actor, { bone: "Weapon_R" }) + " "
      + attached(held.actor) + " method " + oct.actor.attach(link.actor, { bone: "Head" }));
  }
  if (n === 3) {
    const pot = one("Obj_Pot");
    log.info("c " + attached(pot.actor) + " " + detach(pot.actor) + " " + detach(pot.actor) + " " + attached(pot.actor));
  }
});
"""

ATTACH_LIMITS = r"""
import { attach, list } from "longshot/actors";
game.update.on(() => {
  const link = list({ type: "Player" })[0];
  if (!link || globalThis.done)
    return;
  globalThis.done = 1;
  const r = [];
  for (const a of list({ typePrefix: "Npc_" }).concat(list({ typePrefix: "Obj_" })).slice(0, 17))
    try { r.push(String(attach(a.actor, link.actor, { bone: "Head" }))); } catch (e) { r.push(e.name); }
  log.info("limits " + r.join(","));
});
"""

ANSWER = r"""
import { answer, list } from "longshot/actors";
const bad = [];
for (const f of [() => answer("isDead", {}, () => true), () => answer("isAlive", { type: "Enemy_Keese" }, () => true),
                 () => answer("isDead", { type: "x".repeat(70) }, () => true), () => answer("isDead", { type: "Enemy_Keese" }),
                 () => answer("isDead", { file: "x".repeat(70) }, () => true)])
  try { f(); bad.push("took"); } catch (e) { bad.push(e.name); }
log.info("bad " + bad.join(","));
let calls = 0;
const sub = answer("isDead", { type: "Enemy_Keese" }, (a) => { calls++; return a.life < 5 ? true : null; });
answer("isThrown", { typePrefix: "Obj_", file: "Obj_Pot_A_01" }, (a) => false);   // (the one pot of that file)
answer("isDead", { typePrefix: "Enemy_" }, () => false);   // (after the Keese's: its answer for them is not asked)
let n = 0;
game.update.on(() => {
  if (++n === 3) { sub.off(); log.info("calls " + calls); }
  if (n === 5) {
    const r = [];
    for (let i = 0; i < 7; i++) try { answer("isPutAway", { type: "Obj_Pot" }, () => null); r.push("ok"); } catch (e) { r.push(e.name); }
    log.info("more " + r.join(","));
  }
});
"""


def check_attach(exe, tmp, c):
    """actors.attach, detach and attached (host/modapi/attach.c over the scripted attacher in host/game/attach.c's place):
    the checks at the call, the slot asked for with the bone, type and offset, the child held by the game refused, a
    detach once, the limits, everything undone when an actor goes or dies or the mod stops, NotAvailableError in a co-op
    room, PermissionError without actors.write"""
    grant = ("state.read", "actors.read", "actors.write")
    scene = ["state play test-field child 12", "actor 0x100 Enemy_Octorok 8 8", "actor 0x200 Player 12 12",
             "actor 0x300 Obj_Pot - -", "actor 0x400 Obj_Pot - -", "attachbusy 0x400"]
    lines = run_direct(exe, tmp, "attach", ATTACH, grant=grant, before=scene,
                       after=["frames 2", "attachmade 1", "frames 3"])
    said = mod_lines(lines, "local/attach")
    c.eq("attach: each bad argument refused with ArgumentError (Link never the child), nothing asked", said[:1],
         ["bad " + ",".join(["ArgumentError"] * 10)])
    c.eq("attach: taken for the pot (attached at once); the one the game holds is not; the handle's method",
         said[1:2], ["a true true held false false method true"])
    c.eq("attach: asked of the game with its bone, type (trans 3, rotTrans 0), offset and turn (yaw 90: forward +x)",
         [l for l in lines if l.startswith("attachbind ")],
         ["attachbind 1 @300 @200 Weapon_R 3 0,0.1,0 1.00,0.00", "attachbind 2 @100 @200 Head 0 0,0,0 0.00,1.00"])
    c.eq("attach: detach once, then not this mod's; attached false after", said[2:3], ["c true true false false"])
    c.eq("attach: the detached slot undone, then released",
         [l for l in lines if l.startswith(("attachunbind", "attachrelease"))], ["attachunbind 1", "attachrelease 1"])

    # an actor gone: nothing to undo (forgotten); a parent gone or a child dead: undone; the mod stops: undone
    gone = ('import { attach, list } from "longshot/actors";\n'
            'game.update.on(() => { if (list({ type: "Obj_Pot" }).length === 2 && !globalThis.done) { globalThis.done = 1;\n'
            '  const [a, b] = list({ type: "Obj_Pot" }), oct = list({ type: "Enemy_Octorok" })[0], k = list({ type: "Enemy_Keese" })[0];\n'
            '  log.info([attach(a.actor, oct.actor, { bone: "B" }), attach(b.actor, k.actor, { bone: "B" }),\n'
            '            attach(k.actor, oct.actor, { bone: "B" })].join(",")); } });\n')
    lines = run_direct(exe, tmp / "gone", "attachg", gone, grant=grant,
                       before=["state play test-field child 12", "actor 0x100 Enemy_Octorok 8 8", "actor 0x300 Obj_Pot - -",
                               "actor 0x400 Obj_Pot - -", "actor 0x500 Enemy_Keese 4 4"],
                       after=["frames 2", "attachmade 1", "attachmade 2", "attachmade 3",
                              "actor 0x500 Enemy_Keese 0 4", "frames 1", "actorgone 0x300", "frames 2"])
    c.eq("attach: three taken", mod_lines(lines, "local/attachg"), ["true,true,true"])
    c.eq("attach: the Keese dead: its own attachment and the pot's on it undone; the pot gone: forgotten, not cleared",
         [l for l in lines if l.startswith(("attachunbind", "attachforget"))],
         ["attachunbind 2", "attachunbind 3", "attachforget 1"])
    # (and the mod is told why in its log: a child that died most of all, since the first game run that made a bind,
    #  2026-11-20, saw a pot bound into Link's hand broken there at once)
    c.eq("attach: the poll's ends in the log: the parent died, the child died (a breakable one bound into its parent's "
         "body may break), the child went",
         [l.split("mods: local/attachg: ", 1)[1] for l in lines if l.startswith("LOG ") and "an attachment ended" in l],
         ["an attachment ended (the parent died): Obj_Pot to Enemy_Keese's B",
          "an attachment ended (the child died: a breakable actor bound into its parent's body may break there; bind it "
          "with an offset that keeps it clear, or bind one that does not break): Enemy_Keese to Enemy_Octorok's B",
          "an attachment ended (the child went): Obj_Pot to Enemy_Octorok's B"])
    stop = ('import { attach, list } from "longshot/actors";\n'
            'game.update.on(() => { const [a] = list({ type: "Obj_Pot" }), oct = list({ type: "Enemy_Octorok" })[0];\n'
            '  if (a && !globalThis.done) globalThis.done = 1, log.info(String(attach(a.actor, oct.actor, { bone: "B" }))); });\n')
    lines = run_direct(exe, tmp / "stop", "attachs", stop, grant=grant,
                       before=["state play test-field child 12", "actor 0x100 Enemy_Octorok 8 8", "actor 0x300 Obj_Pot - -"],
                       after=["frames 2", "attachmade 1", "frames 1", "stopall", "frames 2"])
    c.eq("attach: a stopped mod's attachments undone, then released",
         [l for l in lines if l.startswith(("attachunbind", "attachrelease"))], ["attachunbind 1", "attachrelease 1"])

    # limits: 16 a mod (LimitError past them)
    lines = run_direct(exe, tmp / "limits", "attachl", ATTACH_LIMITS, grant=grant,
                       before=["state play test-field child 12", "actor 0x200 Player 12 12", "actors 24 0x1000"],
                       after=["frames 2"])
    c.eq("attach: at most 16 attached at once (LimitError past it)", mod_lines(lines, "local/attachl"),
         ["limits " + ",".join(["true"] * 16 + ["LimitError"])])

    # outside play: false; in a co-op room: NotAvailableError naming actors.attach; no actors.write: PermissionError
    room = ('import { attach, list } from "longshot/actors";\n'
            'const one = (tag) => { const [p] = list({ type: "Obj_Pot" }), [o] = list({ type: "Enemy_Octorok" });\n'
            '  try { log.info(tag + " " + attach(p.actor, o.actor, { bone: "B" })); } catch (e) { log.info(tag + " " + e.name + " "\n'
            '  + e.feature); } };\n'
            'let n = 0; game.update.on(() => { if (list({ type: "Obj_Pot" }).length) one("t" + ++n); });\n')
    lines = run_direct(exe, tmp / "room", "attachr", room, grant=grant,
                       before=["state title - child 12", "actor 0x100 Enemy_Octorok 8 8", "actor 0x300 Obj_Pot - -"],
                       after=["frames 2", "cooproom 1", "state play test-field child 12", "frames 1", "cooproom 0"])
    c.eq("attach: false outside play; NotAvailableError in a co-op room", mod_lines(lines, "local/attachr"),
         ["t1 false", "t2 NotAvailableError actors.attach"])
    lines = run_direct(exe, tmp / "noperm", "attachp", 'import { attach, detach, answer } from "longshot/actors";\n'
                       'for (const f of [() => attach(null, null, { bone: "B" }), () => detach(null), '
                       '() => answer("isDead", { type: "Enemy_Keese" }, () => true)])'
                       ' { try { f(); log.info("took"); } catch (e) { log.info(e.name); } }\n',
                       grant=("state.read", "actors.read", "actors.spawn"), before=["state play test-field child 12"])
    c.eq("attach: attach, detach and answer need actors.write", mod_lines(lines, "local/attachp"),
         ["PermissionError"] * 3)


def check_answer(exe, tmp, c):
    """actors.answer (host/modapi/attach.c over the scripted query tables in host/game/queries.c's place): the checks at
    the call, the hook asked only about the actors its filter names, its true or false into the query's table (null: the
    game's own), the first mod's answer standing, the table taken back when the hook is off, the limit of 8; a hook that
    throws or answers something else gives no answer and is a fault"""
    grant = ("state.read", "actors.read", "actors.write")
    scene = ["state play test-field child 12", "actor 0x100 Enemy_Octorok 8 8", "actor 0x500 Enemy_Keese 2 8",
             "actor 0x600 Enemy_Keese 6 8", "actor 0x300 Obj_Pot - -", "actorfile 0x300 Obj_Pot_A_01",
             "actor 0x700 Obj_Pot - -", "actorfile 0x700 Obj_Pot_B_01"]
    lines = run_direct(exe, tmp, "answer", ANSWER, grant=grant, before=scene, after=["frames 6"])
    said = mod_lines(lines, "local/answer")
    c.eq("answer: an empty filter, a query not offered, a type too long, no function and a file too long refused with "
         "ArgumentError", said[:1], ["bad " + ",".join(["ArgumentError"] * 5)])
    tables = [l for l in lines if l.startswith("answers ")]
    c.eq("answer: the weak Keese answered dead, the other Keese and the Octorok not dead (the first hook's null left the "
         "second's false); the pot of the file asked not thrown (the other pot's not answered); the Keese's hook off after 3 frames",
         tables,
         ["answers 0 3 2.1=1 1.1=0 3.1=0", "answers 1 1 4.1=0", "answers 2 0", "answers 0 3 1.1=0 2.1=0 3.1=0"])
    c.eq("answer: the hook called once a frame for each Keese, never for the others", said[1:2], ["calls 4"])
    c.eq("answer: at most 8 hooks a mod (2 live: 6 more, then LimitError)", said[2:3],
         ["more ok,ok,ok,ok,ok,ok,LimitError"])
    bad = ('import { answer } from "longshot/actors";\n'
           'answer("isDead", { type: "Enemy_Keese" }, () => { throw new Error("boom"); });\n'
           'answer("isThrown", { type: "Obj_Pot" }, () => 3);\n'
           'answer("isPutAway", { type: "Obj_Pot" }, () => { for (;;) {} });\n')
    lines = run_direct(exe, tmp / "bad", "answerb", bad, grant=grant, before=scene, after=["frames 1", "faults"])
    c.eq("answer: a hook that throws, answers 3 or runs over its 1 ms gives no answer", [l for l in lines
         if l.startswith("answers ") and not l.endswith(" 0")], [])
    c.true("answer: each is the mod's fault, named", sum("longshot/actors answer() hook" in l for l in lines) >= 3,
           "\n".join(lines))
    # (what an answer does is the query's output, in the trees that ask it: the mod is told, in its own log, how often
    #  the game's trees asked it of an answered actor and took an answer not the game's; the scripted site's counts are
    #  2 and 1. Once a query for a mod with two hooks on it, only while its table is up, and after 120 frames)
    told = ('import { answer } from "longshot/actors";\n'
            'answer("isDead", { type: "Enemy_Keese" }, () => true);\n'
            'answer("isDead", { type: "Enemy_Octorok" }, () => true);\n')
    lines = run_direct(exe, tmp / "told", "answert", told, grant=grant, before=scene, after=["frames 125"])
    c.eq("answer: the mod told what the game's trees took, once for its two hooks",
         [l for l in mod_lines(lines, "local/answert") if l.startswith("answers: ")],
         ["answers: isDead: the game's trees asked it 2 times of an answered actor and took an answer not the game's 1 "
          "times (since the start; what a tree does with it is its own)"])


ACTOR_MORE = r"""
import { spawned, lifted, thrown, dropped, setRotation, setVelocity, setVisible, info } from "longshot/actors";
spawned.on((e) => {
  const i = info(e.actor), w = [];
  w.push(i.rotation.yaw.toFixed(0) + "/" + i.rotation.pitch.toFixed(0), String(i.visible),
         i.velocity === null ? "-" : i.speed.toFixed(0), String(i.lift), String(i.onGround), String(i.scale));
  w.push(String(setRotation(e.actor, { yaw: 90, pitch: 0, roll: 0 })), String(e.actor.setVelocity({ x: 0, y: 12, z: 0 })),
         String(setVisible(e.actor, false)));
  for (const bad of [() => setRotation(e.actor, { yaw: NaN, pitch: 0, roll: 0 }),
                     () => setRotation(e.actor, { yaw: 4000, pitch: 0, roll: 0 }),
                     () => setRotation(e.actor, { yaw: 1, pitch: 0 }),
                     () => setVelocity(e.actor, { x: 101, y: 0, z: 0 }),
                     () => setVisible(e.actor, 1)])
    try { bad(); w.push("took"); } catch (x) { w.push(x.name); }
  log.info("more " + e.type + " " + w.join(","));
});
lifted.on((e) => log.info("lifted " + e.type + " " + e.lift + " " + e.how + " " + (e.velocity === null)));
lifted.on((e) => log.info("lifted octorok"), { type: "Enemy_Octorok" });
thrown.on((e) => log.info("thrown " + e.type + " " + e.lift + " " + JSON.stringify(e.velocity)));
dropped.on((e) => log.info("dropped " + e.type + " " + e.lift + " " + e.how));
"""


def check_actor_more(exe, tmp, c):
    """actors.info's other fields, setRotation, setVelocity and setVisible (checked at the call, queued, handed over), and
    the liftables' events (host/modapi/actors.c over the scripted poll: lifted, thrown with its velocity, dropped)"""
    mid = "local/more"
    lines = run_direct(exe, tmp, "more", ACTOR_MORE, grant=("state.read", "actors.read", "actors.write"),
                       before=["state play test-field child 12", "actor 0x100 Enemy_Octorok 8 8",
                               "actor 0x200 Npc_Mido - -", "actor 0x300 Obj_Pot 6 6", "actorlift 0x300 0"],
                       after=["frames 1", "actorlift 0x300 2", "frames 1", "actorlift 0x300 3", "frames 1",
                              "actorlift 0x300 6", "frames 1", "actorlift 0x300 3", "frames 1", "actorlift 0x300 9",
                              "frames 1", "actorlift 0x300 2", "frames 1", "actorlift 0x300 7", "frames 1"])
    said = mod_lines(lines, mid)
    bad = "ArgumentError,ArgumentError,ArgumentError,ArgumentError,ArgumentError"
    c.eq("actors: info's rotation (yaw/pitch), visible, speed, lift, onGround, scale; setRotation, setVelocity, setVisible "
         "checked at the call", sorted(l for l in said if l.startswith("more ")), sorted([
             "more Enemy_Octorok 90/0,true,-,null,null,null,true,true,true," + bad,
             "more Npc_Mido 90/0,true,-,null,null,null,false,false,true," + bad,
             "more Obj_Pot 90/0,true,5,free,null,null,true,true,false," + bad]))
    c.eq("actors: lifted, thrown (its velocity), dropped (put, fell), in order, filtered by type",
         [l for l in said if l.split(" ")[0] in ("lifted", "thrown", "dropped")], [
             "lifted Obj_Pot lifting null true", "thrown Obj_Pot thrown {\"x\":0,\"y\":6,\"z\":0}",
             "lifted Obj_Pot carried null true", "dropped Obj_Pot putAway put", "lifted Obj_Pot lifting null true",
             "dropped Obj_Pot fell fell"])
    handed = sorted(l for l in lines if l.startswith("actorwrite "))
    c.eq("actors: the frame's rotation, velocity and shown writes handed over once, merged per actor", handed, sorted([
        "actorwrite 1.1 - - rot 1.00,0.00,0.00 vel 0,12,0 shown 0", "actorwrite 2.1 - - shown 0",
        "actorwrite 3.1 - - rot 1.00,0.00,0.00 vel 0,12,0"]))


def check_example(exe, tmp, c):
    mods = tmp / "mods"
    if not TS_LIB.is_file():
        print("note: heart-log not run: it is TypeScript, and no %s (python -I scripts/longshot_ts.py build)"
              % TS_LIB)
        return
    if json.loads((EXAMPLE / "mod.json").read_text(encoding="utf-8")).get("entry") != "src/main.ts":
        c.failures.append("heart-log: its entry is not src/main.ts, which the game compiles")
        return
    shutil.copytree(EXAMPLE, mods / "local" / "heart-log", ignore=shutil.ignore_patterns("node_modules", "test"))
    mid = "local/heart-log"
    base = ["found %s local/heart-log 0" % (mods / "local" / "heart-log"), "listed %s 1 - [\"state.read\"]" % mid,
            "resolve %s" % (tmp / "modcache"), "start"]
    hearts = lambda lines: [l for l in mod_lines(lines, mid) if l.startswith("hearts:")]
    lines = drive(exe, base + ["frames 1"])
    c.true("heart-log: loads quietly", any("script runtime: started local/heart-log" in l for l in lines) and
           not mod_lines(lines, mid), "\n".join(lines))
    lines = drive(exe, base + ["state title", "frames 5"])
    c.eq("heart-log: says nothing about hearts on the title screen", hearts(lines), [])
    lines = drive(exe, base + ["state play test-field child 12", "player 1 12 12 0 0 0 0", "frames 3",
                               "player 1 10 12 0 0 0 0", "frames 3"])
    c.eq("heart-log: logs the hearts once, then when they change", hearts(lines), ["hearts: 3 / 3", "hearts: 2.5 / 3"])
    lines = drive(exe, base + ["state play test-field child 12", "player 1 12 12 0 0 0 0", "frames 1", "state title",
                               "player 0 0 0 0 0 0 0", "frames 1", "state play test-field child 12",
                               "player 1 12 12 0 0 0 0", "frames 1"])
    c.eq("heart-log: starts again after the title screen", hearts(lines), ["hearts: 3 / 3", "hearts: 3 / 3"])
    lines = drive(exe, ["found %s local/heart-log 0" % (mods / "local" / "heart-log"), "listed %s 1 - -" % mid,
                        "resolve %s" % (tmp / "modcache"), "start"])
    c.true("heart-log: cannot start without state.read", any("waits for the player to grant: state.read" in l for l in lines),
           "\n".join(lines))
    lines = drive(exe, ["grant", "run %s %s src/main.ts" % (mid, mods / "local" / "heart-log")])
    c.true("heart-log: cannot subscribe without state.read",
           any(l.startswith("run failed PermissionError: longshot/game update.on() needs the permission \"state.read\"")
               for l in lines), "\n".join(lines))


# ---- actors.list's query (host/modapi/actors.c): filtered in C, kept for the frame, the same frozen array ----

LIST_MAIN = r"""
import { list } from "longshot/actors";
const keys = (l) => l.map((a) => a.type + "@" + a.position.x + "," + a.position.z).join(" ");
let last = null;
game.update.on((f) => {
  if (f.frame !== 2) {
    const now = list({ typePrefix: "Enemy_" });
    if (last) log.info("next frame, another array: " + (now !== last));
    return;
  }
  log.info("all " + list().length + " frozen " + Object.isFrozen(list()));
  log.info("type " + list({ type: "Enemy_Keese" }).length + " prefix " + list({ typePrefix: "Enemy_" }).length
    + " npc " + list({ typePrefix: "Npc_" }).length + " key " + list({ key: list()[3].key }).length);
  log.info("file " + list({ file: "Obj_Pot_A_01" }).length + " " + list({ file: "Obj_Pot_B_01" }).length
    + " with type " + list({ type: "Obj_Pot", file: "Obj_Pot_B_01" }).length
    + " none " + list({ type: "Npc_Mido", file: "Obj_Pot_A_01" }).length
    + " kept " + (list({ file: "Obj_Pot_A_01" }) === list({ file: "Obj_Pot_A_01" }))
    + " snapshot " + list()[2].type + "/" + list()[2].file + " " + list()[1].type + "/" + list()[1].file);
  const position = { x: 0, y: 0, z: 0 };
  log.info("near " + keys(list({ typePrefix: "Enemy_", near: { position, within: 9 } })));
  log.info("nearest " + keys(list({ typePrefix: "Enemy_", near: { position: { x: 40, y: 0, z: 0 }, within: 100 },
    nearest: true, limit: 3 })));
  log.info("limit " + list({ limit: 4 }).length);
  const a = list({ typePrefix: "Enemy_", near: { position, within: 25 }, nearest: true, limit: 32 });
  const b = list({ limit: 32, nearest: true, near: { within: 25, position: { z: 0, y: 0, x: 0 } }, typePrefix: "Enemy_" });
  log.info("same array " + (a === b) + " " + Object.isFrozen(a) + " " + Object.isFrozen(a[0])
    + " other fields another " + (a !== list({ typePrefix: "Enemy_", near: { position, within: 26 }, nearest: true, limit: 32 })));
  last = list({ typePrefix: "Enemy_" });
  for (const bad of [{ nearest: true }, { limit: 0 }, { limit: 1025 }, { near: { position } },
                     { near: { position: { x: 1, y: 2 }, within: 3 } }, { near: { position, within: -1 } }])
    try { list(bad); log.info("taken " + JSON.stringify(bad)); } catch (e) { log.info(e.name + ": " + e.message); }
});
"""


def check_actors_list(exe, tmp, c):
    mid = "local/alist"
    lines = run_direct(exe, tmp, "alist", LIST_MAIN, grant=("state.read", "actors.read"),
                       before=["actors 50 0x100000"], after=["frames 3", "faults"])
    said = mod_lines(lines, mid)
    c.true("actors.list: every actor, frozen", "all 50 frozen true" in said, "\n".join(said))
    # (the grid: every fifth an enemy, alternately Octorok and Keese; of 50, 10 enemies, 5 Keese, 20 Npc_Mido)
    c.true("actors.list: type exact, typePrefix, key", "type 5 prefix 10 npc 20 key 1" in said, "\n".join(said))
    # (of the 20 pots, 12 of the file Obj_Pot_A_01 and 8 of Obj_Pot_B_01: modrt_test.c's grid)
    c.true("actors.list: file exact, with type too; a snapshot has its file beside its type",
           "file 12 8 with type 8 none 0 kept true snapshot Obj_Pot/Obj_Pot_A_01 Npc_Mido/Npc_Mido" in said,
           "\n".join(said))
    c.true("actors.list: near keeps those within the distance (the point's own included)",
           "near Enemy_Octorok@0,0 Enemy_Keese@0,4" in said, "\n".join(said))
    c.true("actors.list: nearest first (two as near: in the list's order), cut at limit",
           "nearest Enemy_Octorok@40,0 Enemy_Keese@40,4 Enemy_Keese@20,0" in said, "\n".join(said))
    c.true("actors.list: limit alone, in the list's order", "limit 4" in said, "\n".join(said))
    c.true("actors.list: equal fields in any order are the same frozen array; other fields another",
           "same array true true true other fields another true" in said, "\n".join(said))
    c.true("actors.list: a later frame's is another array", "next frame, another array: true" in said, "\n".join(said))
    errs = [l for l in said if l.startswith(("ArgumentError", "taken"))]
    c.eq("actors.list: a query that cannot be answered is an ArgumentError, saying why", errs, [
        "ArgumentError: longshot/actors list(): nearest needs near: the point to be nearest to",
        "ArgumentError: longshot/actors list(): limit is 1 to 1024, not 0",
        "ArgumentError: longshot/actors list(): limit is 1 to 1024, not 1025",
        "ArgumentError: longshot/actors list(): near is { position: { x, y, z }, within }, every field given",
        "ArgumentError: longshot/actors list(): near is { position: { x, y, z }, within }, every field given",
        "ArgumentError: longshot/actors list(): near.within is 0 to 100,000 metres, not -1"])
    c.eq("actors.list: no fault", [l for l in lines if l.startswith("faults")], ["faults %s 0 0" % mid])
    # 500 actors: the frame's snapshots are made once, the answer kept by its query; a filtered list makes its few objects
    big = ('import { list } from "longshot/actors";\n'
           'game.update.on(() => { const position = player.state().position;\n'
           '  for (let i = 0; i < 5; i++) list({ typePrefix: "Enemy_", near: { position, within: 25 }, nearest: true, limit: 32 }); });\n')
    lines = run_direct(exe, tmp, "abig", big, grant=("state.read", "actors.read"),
                       before=["actors 500 0x100000", "player 1 12 12 0 40 0 40"], after=["frames 30", "cost", "faults"])
    calls = [l.split() for l in lines if l.startswith("costname local/abig actors.list ")]
    c.true("actors.list: five calls a frame with 500 actors, well under a millisecond (the C harness: ~50 us; the list "
           "made into objects unfiltered: ~530 us)", calls and int(calls[0][4]) == 5 and int(calls[0][3]) < 1000000,
           "\n".join(lines[-12:]))
    c.eq("actors.list: no fault with 500", [l for l in lines if l.startswith("faults")], ["faults local/abig 0 0"])


# ---- a List's rows (modapi/ui/runtime.js sameItem): a row renders again only when its item, index or render changed ----

ROWS_MAIN = r"""
import { h, mount, Hud, List, Text, useGame } from "longshot/ui";
let t = 0, renders = 0;
game.update.on(() => { t++; });
function One(item) { renders++; return h(Text, null, item.name + " " + item.v); }
function Two(item, i) { renders++; return h(Text, null, i + " " + item.name); }
const ROT = %s;
function Board() {
  // (made anew each update: new objects, the same fields but for one row, or the rows turned by one)
  const items = useGame(() => [0, 1, 2, 3, 4].map((i) => ROT ? { key: "k" + (i + t) %% 5, name: "r" + (i + t) %% 5, v: 0 }
    : { key: "k" + i, name: "r" + i, v: i === 2 ? t : 0 }), () => false);
  return h(Hud, null, h(List, { items, keyOf: (x) => x.key, render: %s }));
}
mount(h(Board, null));
game.frame.on((f) => log.info("renders " + renders));
"""


def check_list_rows(exe, tmp, c):
    def renders(name, rot, render):
        lines = run_direct(exe, tmp, name, ROWS_MAIN % ("true" if rot else "false", render), grant=UI_GRANT,
                           after=["frames 6", "faults"])
        n = [int(l.split()[1]) for l in mod_lines(lines, "local/" + name) if l.startswith("renders")]
        c.eq("list rows: %s: no fault" % name, [l for l in lines if l.startswith("faults")], ["faults local/%s 0 0" % name])
        return [b - a for a, b in zip(n[2:], n[3:])]
    c.eq("list rows: a list made anew with one row changed renders that row alone", renders("rows_one", False, "One"),
         [1, 1, 1])
    c.eq("list rows: rows turned by one, render taking the item alone: none renders again", renders("rows_rot", True, "One"),
         [0, 0, 0])
    c.eq("list rows: rows turned by one, render taking the index: every row renders again",
         renders("rows_rot_i", True, "Two"), [5, 5, 5])


# ---- World roots and ui.project (host/modapi/ui.c world_resolve, camera.c modrt_camera_project; assets/modding/docs/ui.md) ----

WORLD_MAIN = r"""
import { h, mount, World, Text, project } from "longshot/ui";
import { list } from "longshot/actors";
mount(h(World, { at: { x: 0, y: 1, z: -5 } }, h(Text, null, "point")));
let done = false;
game.update.on((f) => {
  const a = list().find((x) => x.type === "Enemy_Octorok");
  if (a && !done) {
    done = true;
    mount(h(World, { at: a.actor, offset: { x: 0, y: 1, z: 0 } }, h(Text, null, "actor")));
  }
  const p = project({ x: 0, y: 1, z: -5 }), q = project([0, 1, 9]);
  log.info("project " + f.frame + " " + (p ? Math.round(p.x) + " " + p.visible + " " + (p.y > 0 && p.y < 1080)
    + " " + Object.isFrozen(p) : "null") + " behind " + (q ? q.visible + " " + q.behind : "null") + (p ? " " + p.behind : ""));
});
"""


def check_world(exe, tmp, c):
    mid = "local/world"
    grant = ("state.read", "actors.read", "ui.hud")
    worlds = lambda lines: [l for l in lines if l.startswith("world ")]
    lines = run_direct(exe, tmp, "world", WORLD_MAIN, grant=grant,
                       before=["camera 0 1.6 3 0 1 0 50", "actor 0x100 Enemy_Octorok 8 8"],
                       after=["frames 4", "worlds", "camera 0.5 1.6 3 0.5 1 0 50", "frames 1", "worlds", "actorgone 0x100",
                              "frames 4", "worlds", "nocamera", "frames 2", "worlds", "faults"])
    said = mod_lines(lines, mid)
    c.true("world: project() is the point on this frame's view, frozen, and a point behind the camera not visible, behind",
           "project 4 960 true true true behind false true false" in said, "\n".join(said))
    c.true("world: project() is null with no gameplay view", any(l.startswith("project") and "null behind null" in l
                                                                for l in said), "\n".join(said))
    w = worlds(lines)
    c.true("world: a point's root and an actor's, both shown, the point in the middle across, the actor right of it",
           len(w) >= 2 and w[0].startswith("world %s 1 0.500 " % mid) and w[1].startswith("world %s 1 " % mid)
           and float(w[1].split()[3]) > 0.5, "\n".join(lines))
    ends = [l for l in lines if l.startswith("worlds end")]
    c.true("world: the camera moved, the points moved, the trees' layout the same",
           len(w) >= 4 and w[2].split()[3] != "0.500" and len(ends) >= 2 and ends[0] == ends[1], "\n".join(lines))
    c.true("world: its actor gone, the actor's root hidden; the point's kept",
           len(w) >= 6 and w[4].startswith("world %s 1 " % mid) and w[5].startswith("world %s 0 " % mid), "\n".join(lines))
    c.true("world: no gameplay view, every root hidden", len(w) >= 8 and all(" 0 " in l for l in w[6:8]), "\n".join(lines))
    c.eq("world: no fault", [l for l in lines if l.startswith("faults")], ["faults %s 0 0" % mid])
    # the game's own matrix, when it was recorded, over the eye and target: one rolled a quarter turn puts a point up the
    # view on the right of the picture
    lines = run_direct(exe, tmp / "matrix", "worldm",
                       'import { h, mount, World, Text } from "longshot/ui";\n'
                       'mount(h(World, { at: { x: 0, y: 2, z: -5 } }, h(Text, null, "up")));\n', grant=grant,
                       before=["camera 0 0 0 0 0 -1 50", "cameramatrix 0 1 0 0 -1 0 0 0 0 0 1 0"],
                       after=["frames 3", "worlds"])
    w = worlds(lines)
    c.true("world: the recorded matrix is the view (a rolled one)", w and float(w[0].split()[3]) > 0.6
           and abs(float(w[0].split()[4]) - 0.5) < 0.01, "\n".join(lines))
    # without ui.hud: mount() throws PermissionError, and nothing is mounted
    lines = run_direct(exe, tmp / "nohud", "worldn",
                       'import { h, mount, World, Text } from "longshot/ui";\n'
                       'try { mount(h(World, { at: { x: 0, y: 0, z: 0 } }, h(Text, null, "x"))); } catch (e) { log.info(e.name); }\n',
                       grant=("state.read",), after=["frames 2"])
    c.eq("world: a World needs ui.hud", mod_lines(lines, "local/worldn"), ["PermissionError"])
    # longshot/world's ray (host/modapi/world.c over host/game/world.c's cast, the stand-in's game_world_ray here). A build
    # without it says has() false and throws NotAvailableError naming world.ray (the feature check); with no world to ask
    # it is null; over the stand-in's floor ("rayfloor") a hit is the record the API gives, a miss the ray's end; a place
    # that is not finite, or past 1e6 m, is an ArgumentError
    ray = ('import world, { ray } from "longshot/world";\n'
           'log.info(typeof ray, world.ray === ray, has("world.ray"));\n'
           'try { log.info(String(ray({ x: 0, y: 1, z: 0 }, { x: 0, y: -5, z: 0 }))); } catch (e) { log.info(e.name, e.feature); }\n')
    lines = run_direct(exe, tmp / "ray", "worldray", ray, grant=("state.read",), before=["remove world.ray"])
    c.eq("world: ray is absent on a build without it (has() false, NotAvailableError naming it)",
         mod_lines(lines, "local/worldray"), ["function true false", "NotAvailableError world.ray"])
    lines = run_direct(exe, tmp / "ray2", "worldray2", ray, grant=("state.read",))
    c.eq("world: with no world to ask, world.ray is null", mod_lines(lines, "local/worldray2"),
         ["function true true", "null"])
    floor = ('import { ray } from "longshot/world";\n'
             'const f = (r) => r === null ? "null" : [r.hit, r.position.x, r.position.y, r.position.z, '
             'r.normal === null ? "-" : r.normal.y, r.distance.toFixed(3), Object.isFrozen(r)].join(" ");\n'
             'log.info(f(ray({ x: 1, y: 3, z: 2 }, { x: 1, y: -5, z: 2 })));\n'
             'log.info(f(ray({ x: 0, y: 3, z: 0 }, { x: 4, y: 3, z: 0 })));\n'
             'for (const bad of [{ x: NaN, y: 0, z: 0 }, { x: 0, y: 2e6, z: 0 }])\n'
             '  try { ray(bad, { x: 0, y: 0, z: 0 }); log.info("taken"); } catch (e) { log.info(e.name); }\n'
             'try { ray({ x: 0, y: 0, z: 0 }, { x: 0, y: -Infinity, z: 0 }); log.info("taken"); } catch (e) { log.info(e.name); }\n')
    lines = run_direct(exe, tmp / "ray3", "worldray3", floor, grant=("state.read",), before=["rayfloor 0.5"])
    c.eq("world: a hit at the floor facing up, a miss at the ray's end; non-places refused", mod_lines(lines, "local/worldray3"),
         ["true 1 0.5 2 1 2.500 true", "false 4 3 0 - 4.000 true", "ArgumentError", "ArgumentError", "ArgumentError"])
    # the options and what a hit says (the stand-in's planes, top down: an Octorok's body at 2, water at 1, the floor at
    # 0.5): the nearest of the kinds asked, its actor's key for a mod that reads the actors; an actor ignored; every hit
    # with rayAll; nothing asked, a miss
    kinds = ('import { ray, rayAll } from "longshot/world";\n'
             'import { list } from "longshot/actors";\n'
             'const f = (r) => r === null ? "null" : r.hit ? [r.kind, r.position.y, r.actorKey ?? "-"].join(":") : "miss";\n'
             'let n = 0;\n'
             'game.update.on(() => {\n'
             '  if (++n !== 2) return;\n'
             '  const k = list({ type: "Enemy_Octorok" })[0].key, a = { x: 0, y: 5, z: 0 }, b = { x: 0, y: -5, z: 0 };\n'
             '  log.info(k, f(ray(a, b)), f(ray(a, b, { characters: false })), f(ray(a, b, { characters: false, water: false })),\n'
             '    f(ray(a, b, { ignore: k })), rayAll(a, b).map(f).join(","),\n'
             '    f(ray(a, b, { ground: false, characters: false, water: false, objects: false })));\n'
             '});\n')
    lines = run_direct(exe, tmp / "rayk", "worldrayk", kinds, grant=("state.read", "actors.read"),
                       before=["actor 0x100 Enemy_Octorok 8 8", "rayfloor 0.5", "raywater 1", "raycharacter 2 0x100"],
                       after=["frames 3"])
    said = mod_lines(lines, "local/worldrayk")
    k = said[0].split()[0] if said else "?"
    c.eq("world: the nearest kind asked and its actor's key; characters off, water off; ignore; rayAll; none asked, a miss",
         said, ["%s character:2:%s water:1:- ground:0.5:- water:1:- character:2:%s,water:1:-,ground:0.5:- miss" % (k, k, k)])
    nokey = ('import { ray } from "longshot/world";\n'
             'let n = 0;\n'
             'game.update.on(() => { if (++n === 2) { const r = ray({ x: 0, y: 5, z: 0 }, { x: 0, y: -5, z: 0 });\n'
             '  log.info(r.kind, String(r.actorKey)); } });\n')
    lines = run_direct(exe, tmp / "rayn", "worldrayn", nokey, grant=("state.read",),
                       before=["actor 0x100 Enemy_Octorok 8 8", "rayfloor 0.5", "raycharacter 2 0x100"], after=["frames 3"])
    c.eq("world: without actors.read, a hit names no actor", mod_lines(lines, "local/worldrayn"), ["character null"])
    # the shapes (game_world_shape_cast, the stand-in's planes for each shape's bottom): a sphere, a capsule and a box
    # swept down onto the floor (the hit on it, the centre the shape's bottom above it), a miss at the sweep's end, every
    # plane with an All, overlaps that touch and that do not; sizes out of range refused; absent with the feature removed
    shapes = ('import world from "longshot/world";\n'
              'import { list } from "longshot/actors";\n'
              'const f = (r) => r === null ? "null" : r.hit ? [r.kind, r.position.y, r.center.y, r.distance.toFixed(2), '
              'r.inside, r.actorKey ?? "-", Object.isFrozen(r)].join(":") : ["miss", r.center.x, r.distance].join(":");\n'
              'const a = { x: 0, y: 5, z: 0 }, b = { x: 0, y: -5, z: 0 };\n'
              'let n = 0;\n'
              'game.update.on(() => {\n'
              '  if (++n !== 2) return;\n'
              '  const k = list({ type: "Enemy_Octorok" })[0].key;\n'
              '  log.info(f(world.sphereCast(a, b, 0.5, { characters: false, water: false })),\n'
              '    f(world.capsuleCast(a, b, 0.5, 2, { characters: false, water: false })),\n'
              '    f(world.boxCast(a, b, { x: 1, y: 0.25, z: 1 }, { characters: false, water: false })),\n'
              '    f(world.sphereCast({ x: 0, y: 3, z: 0 }, { x: 4, y: 3, z: 0 }, 0.5)));\n'
              '  log.info(k, world.sphereCastAll(a, b, 0.5).map(f).join(","), world.capsuleCastAll(a, b, 0.5, 2, { ignore: k }).length,\n'
              '    world.boxCastAll(a, b, { x: 1, y: 1, z: 1 }, { water: false }).length);\n'
              '  log.info(world.overlapSphere({ x: 0, y: 0.8, z: 0 }, 0.5).map(f).join(","),\n'
              '    world.overlapSphere({ x: 0, y: 3, z: 0 }, 0.5).length, world.overlapCapsule({ x: 0, y: 1.2, z: 0 }, 0.3, 2).map(f).join(","),\n'
              '    world.overlapBox({ x: 0, y: 0.6, z: 0 }, { x: 1, y: 0.2, z: 1 }).map(f).join(","));\n'
              '  for (const bad of [() => world.sphereCast(a, b, 0), () => world.sphereCast(a, b, 51), () => world.capsuleCast(a, b, 1, -1),\n'
              '    () => world.boxCast(a, b, { x: 1, y: 0, z: 1 }), () => world.overlapSphere({ x: NaN, y: 0, z: 0 }, 1)])\n'
              '    try { bad(); log.info("taken"); } catch (e) { log.info(e.name); }\n'
              '});\n')
    lines = run_direct(exe, tmp / "shapes", "worldshape", shapes, grant=("state.read", "actors.read"),
                       before=["actor 0x100 Enemy_Octorok 8 8", "rayfloor 0.5", "raywater 1", "raycharacter 2 0x100"],
                       after=["frames 3"])
    said = mod_lines(lines, "local/worldshape")
    k = said[1].split()[0] if len(said) > 1 else "?"
    c.eq("world: shapes swept onto the floor and missing; All through every plane; overlaps; sizes refused", said,
         ["ground:0.5:1:4.00:false:-:true ground:0.5:1.5:3.50:false:-:true ground:0.5:0.75:4.25:false:-:true miss:4:4",
          "%s character:2:2.5:2.50:false:%s:true,water:1:1.5:3.50:false:-:true,ground:0.5:1:4.00:false:-:true 2 2" % (k, k),
          "water:1:0.8:0.00:true:-:true,ground:0.5:0.8:0.00:true:-:true 0 character:2:1.2:0.00:true:%s:true,"
          "water:1:1.2:0.00:true:-:true,ground:0.5:1.2:0.00:true:-:true ground:0.5:0.6:0.00:true:-:true" % k,
          "ArgumentError", "ArgumentError", "ArgumentError", "ArgumentError", "ArgumentError"])
    lines = run_direct(exe, tmp / "shapes2", "worldshape2",
                       'import { has } from "longshot";\nimport world from "longshot/world";\n'
                       'log.info(has("world.sphereCast"), has("world.overlapBox"));\n'
                       'try { world.sphereCast({ x: 0, y: 1, z: 0 }, { x: 0, y: 0, z: 0 }, 1); } catch (e) { log.info(e.name, e.feature); }\n',
                       grant=("state.read",), before=["remove world.sphereCast"])
    c.eq("world: a shape cast is absent on a build without it", mod_lines(lines, "local/worldshape2"),
         ["false true", "NotAvailableError world.sphereCast"])


def check_enemy_names(exe, tmp, c):
    """enemy-names, the World example, as the game runs it (through the loader, with the permissions a player grants): a
    label mounted over an enemy near Link and shown on the view, the host's line once a second saying how many World roots
    are shown and why the others are not, and the mod's own line of what it listed (the first game run showed no label and
    said nothing of why)"""
    if not TS_LIB.is_file():   # (enemy-names is TypeScript, src/ as it ships: the game compiles it)
        print("note: enemy-names not run: it is TypeScript, and no %s (python -I scripts/longshot_ts.py build)"
              % TS_LIB)
        return
    root = ROOT / "assets/modding/examples/enemy-names"
    game = tmp / "enemy-names-game"
    game.mkdir(exist_ok=True)
    mid = "local/enemy-names"
    # (the scripted actors stand at 1.5 2 -3; Link at the origin; the camera level at 3 m, behind him, looking along -z)
    lines = drive(exe, ["found %s %s 0" % (root, mid), 'listed %s 1 - ["actors.read","state.read","ui.hud","ui.settings"]' % mid,
                        "state play test-field child 12", "player 1 12 12 0 0 0 0", "camera 0 3 6 0 3 0 50",
                        "actor 0x100 Enemy_Octorok 8 8", "actor 0x200 Npc_Mido 4 4", "resolve %s" % (game / "modcache"),
                        "start", "frames 4", "worlds", "advance 1", "frames 1", "nocamera", "advance 1", "frames 1",
                        "faults"])
    w = [l for l in lines if l.startswith("world ")]
    c.true("enemy-names: one label, over the Octorok, shown right of the middle", len(w) == 1 and
           w[0].startswith("world %s 1 " % mid) and 0.55 < float(w[0].split()[3]) < 0.65, "\n".join(lines))
    said = mod_lines(lines, mid)
    c.true("enemy-names: its line (said when it changes), what it listed, what is near Link, its labels",
           "enemies: listed 1, near 1, labels 1" in said, "\n".join(said))
    host = [l.split("mods: world: ", 1)[1] for l in lines if l.startswith("LOG ") and "mods: world: " in l]
    c.true("enemy-names: the host's line says the label is shown, from the view's eye and target",
           "1 roots, 1 visible; hidden: 0 behind, 0 off screen, 0 far, 0 gone, 0 no view, 0 occluded (the view: the eye and "
           "target (no matrix recorded))" in host, "\n".join(lines))
    c.true("enemy-names: with no gameplay view the host's line says so, and why",
           any(l.startswith("1 roots, 0 visible;") and l.endswith("1 no view, 0 occluded (the view: no gameplay view "
                                                                  "recorded in the last 250 ms)") for l in host), "\n".join(lines))
    c.eq("enemy-names: no fault", [l for l in lines if l.startswith("faults")], ["faults %s 0 0" % mid])


def check_first_flush(exe, tmp, c):
    """link-hud, the example of the UI guide, as the game runs it (through the loader: its keybind setting declared from
    mod.json, for its action): its first render (a HUD and its window's tree, closed until its key) is the mod's start,
    under MODUI_FIRST_FLUSH_NS, not a callback's 5 ms (in the game it took 11.5 ms, a fault)"""
    if not TS_LIB.is_file():   # (link-hud is TypeScript, src/ as it ships: the game compiles it)
        print("note: link-hud not run: it is TypeScript, and no %s (python -I scripts/longshot_ts.py build)"
              % TS_LIB)
        return
    root = ROOT / "assets/modding/examples/link-hud"
    game = tmp / "link-hud-game"
    game.mkdir(exist_ok=True)
    lines = drive(exe, ["found %s local/link-hud 0" % root,
                        'listed local/link-hud 1 - ["state.read","ui.hud","ui.window","input.read"]',
                        "state play test-field child 12", "player 1 12 12 0 0 0 0", "resolve %s" % (game / "modcache"),
                        "start", "frames 3", "surfaces", "keys F7", "frames 1", "surfaces", "keys", "frames 1",
                        "surfaces", "keys F7", "frames 1", "surfaces", "faults"])
    stopped = ("failed", "fault in", "did not start")   # (a mod the runtime would not start says so: it did not run)
    c.true("link-hud: runs", "found local/link-hud" in lines and not any(w in l for l in lines for w in stopped),
           "\n".join(lines))
    shown = []
    cur = []
    for l in lines:
        if l.startswith("surface "):
            cur.append(l)
        elif l == "surfaces end":
            shown.append("open" if any(s.startswith("surface window local/link-hud") for s in cur) else "closed")
            cur = []
    c.eq("link-hud: its rupee log starts closed, F7 opens it, F7 again closes it (its keybind setting's default)",
         shown, ["closed", "open", "open", "closed"])
    # (the log says what holds each action as it is made, and its first press: whether the player's key reached the mod)
    said = [l.split(" ", 2)[2] for l in lines if l.startswith("LOG ") and ": action " in l]
    c.eq("link-hud: its action's key logged as it is made, and its first press, once",
         said, ["mods: local/link-hud: action rupee_log on key F7",
                "mods: local/link-hud: action rupee_log pressed, its first time (by key F7)"])
    c.eq("link-hud: its first render costs no fault", [l for l in lines if l.startswith("faults")],
         ["faults local/link-hud 0 0"])
    for l in lines:
        if "first UI render took" in l:
            print("(link-hud here: %s)" % l.split("script runtime: ", 1)[-1])


# ---- timers and dev.keep (host/modapi/timers.c, dev.c): callbacks the host keeps, fired at the acquire phase ----

TIMERS = r"""
import { after, every } from "longshot/time";
import dev from "longshot/dev";
let n = 0;
after(0, () => log.info("after 0"));
const e = every(0.000001, () => { n++; if (n === 3) { e.off(); log.info("every 3"); } });
game.after(0, () => log.info("game after"));
const g = after(0, () => log.info("never"));
g.off();
try { after(-1, () => {}); } catch (x) { log.info(x.name); }
try { after(1); } catch (x) { log.info(x.name); }
const k = dev.keep("k", () => ({ a: 1 }));
log.info(JSON.stringify(k) + " " + (dev.keep("k", () => null) === k) + " " + dev.enabled());
try { dev.keep("t", () => { throw new RangeError("mine"); }); } catch (x) { log.info("init threw " + x.name); }
"""


def check_timers(exe, tmp, c):
    lines = run_direct(exe, tmp, "timers", TIMERS, before=["state play"], after=["frames 5", "stopall"])
    c.eq("timers: once, every until off(), game time, cancelled, refused; dev.keep the same object",
         mod_lines(lines, "local/timers"),
         ["ArgumentError", "ArgumentError", '{"a":1} true false', "init threw RangeError", "after 0", "game after",
          "every 3"])
    c.true("timers: nothing left on the heap", "freed local/timers 0" in lines, "\n".join(lines))


# ---- the game's moments (host/modapi/game_events.c over the scripted watch service) ----

MOMENTS = r"""
import { mapLoading, mapLoaded, saveWriting, flagChanged } from "longshot/game";
mapLoading.on((e) => log.info("loading " + e.from + " " + (e.frame > 0)));
mapLoaded.on((e) => log.info("loaded " + e.map + " " + e.from));
saveWriting.on(() => log.info("saving"));
flagChanged.on((e) => log.info("flag " + e.flag + " " + e.previous + ">" + e.value), { flag: "PlayerStatus.Life" });
const once = flagChanged.on((e) => { log.info("once " + e.flag + " " + e.value); once.off(); },
  { flag: "PlayerStatus.CurrentRupee" });
const r = [];
for (const [what, make] of [["none", () => flagChanged.on(() => {})], ["empty", () => flagChanged.on(() => {}, {})],
                            ["other", () => flagChanged.on(() => {}, { type: "x" })],
                            ["long", () => flagChanged.on(() => {}, { flag: "x".repeat(300) })],
                            ["unknown", () => flagChanged.on(() => {}, { flag: "Nope" })]]) {
  try { make(); r.push(what + ":taken"); } catch (e) { r.push(what + ":" + e.name + (e.list ? ":" + e.list + ":" + e.value : "")); }
}
log.info(r.join(" "));
"""


def check_moments(exe, tmp, c):
    mid = "local/moments"
    lines = run_direct(exe, tmp, "moments", MOMENTS, before=["flag PlayerStatus.Life 12", "flag PlayerStatus.CurrentRupee 5"],
                       after=["savereq", "frames 1", "mapload KokiriForest_Child", "savereq", "savereq", "frames 1",
                              "maploaded LostWood_Child KokiriForest_Child", "flag PlayerStatus.Life 8",
                              "flag PlayerStatus.CurrentRupee 6", "frames 1", "flag PlayerStatus.CurrentRupee 7",
                              "maploaded HyruleField_Child -", "frames 1", "stopall", "frames 1"])
    said = mod_lines(lines, mid)
    c.eq("moments: a watched event's filter required and checked at on(): none, empty, another field, too long, unknown",
         said[:1], ["none:ArgumentError empty:ArgumentError other:ArgumentError long:ArgumentError "
                    "unknown:UnknownNameError:flags:Nope"])
    c.eq("moments: a load's start and end, a request before the watch saw none, two requests two events, the flags "
         "named told once each change (the first read nothing), an off() listener no more",
         said[1:], ["loading KokiriForest_Child true", "saving", "saving", "loaded LostWood_Child KokiriForest_Child",
                    "flag PlayerStatus.Life 12>8", "once PlayerStatus.CurrentRupee 6", "loaded HyruleField_Child null"])
    watch = [l for l in lines if l.startswith("watch ")]
    c.eq("moments: watched only while listened to: on at the first frame, the flags named (two, then one after the "
         "off()), all off once no mod runs", watch,
         ["watch maps 1", "watch saves 1", "watch flags 2", "watch flags 1", "watch maps 0", "watch saves 0",
          "watch flags 0"])

    # no listener (and one without state.read): nothing watched, nothing read
    lines = run_direct(exe, tmp / "none", "moments2",
                       'import { frame, mapLoaded } from "longshot/game";\nframe.on(() => {});\n'
                       'try { mapLoaded.on(() => {}); } catch (e) { log.info(e.name); }\n',
                       grant=(), before=["flag PlayerStatus.Life 12"], after=["mapload -", "savereq", "frames 2"])
    c.eq("moments: on() without state.read", mod_lines(lines, "local/moments2"), ["PermissionError"])
    c.true("moments: no listener, nothing watched", not [l for l in lines if l.startswith("watch ")], "\n".join(lines))


PAUSED = r"""
import { paused } from "longshot/game";
paused.on((e) => log.info("paused " + e.frame + " " + e.paused + " " + e.game + " " + e.mod));
let p = null;
game.update.on((f) => {
  if (f.frame === 4) p = game.pause();
  if (f.frame === 6) p.release();
});
"""


def check_paused(exe, tmp, c):
    """game.paused (host/modapi/game_events.c pause_poll): the game's pause menu and a mod's pause, told when either
    changes, the first frame a baseline, and the pause manager read only while a mod listens"""
    mid = "local/paused"
    lines = run_direct(exe, tmp, "paused", PAUSED, grant=("state.read", "camera.write"),
                       before=["state play", "gamepause 1"],
                       after=["frames 2", "gamepause 0", "frames 1", "frames 1", "gamepause 1", "frames 1",
                              "frames 1", "gamepause 0", "frames 2", "stopall", "frames 2"])
    said = mod_lines(lines, mid)
    c.eq("paused: a pause at the start not told; the menu's end, a mod's pause, the menu over it, its release and the "
         "menu's end each told once, in the frame they are seen",
         said, ["paused 3 false false false", "paused 4 true false true", "paused 5 true true true",
                "paused 6 true true false", "paused 7 false false false"])
    freed = next((i for i, l in enumerate(lines) if l.startswith("freed")), len(lines))
    c.true("paused: the pause manager read once a frame while listened to, and no more once no mod runs",
           lines[:freed].count("pause read") == 8 and freed < len(lines) and "pause read" not in lines[freed:],
           "\n".join(lines))
    lines = run_direct(exe, tmp / "none", "paused2", 'import { frame } from "longshot/game";\nframe.on(() => {});\n',
                       before=["gamepause 1"], after=["frames 3"])
    c.true("paused: no listener, the pause manager never read", "pause read" not in lines, "\n".join(lines))


# ---- permissions, settings and a reload through the loader (host/modapi/perms.c, settings.c, dev.c) ----

ASKS = r"""
import permissions from "longshot/permissions";
import settings from "longshot/settings";
import { update } from "longshot/game";
import log from "longshot/log";
permissions.changed.on((e) => log.info("changed " + e.permission + " " + e.granted));
settings.changed.on((e) => log.info("setting " + e.id + " " + e.by));
log.info("start " + permissions.has("storage"));
let n = 0;
update.on(() => {
  if (n++ !== 0) return;
  permissions.request("storage").then((ok) => {
    log.info("answered " + ok + " " + permissions.has("storage"));
    if (!ok) permissions.request("storage").then((again) => log.info("again " + again));
  });
});
"""
ASKS_MANIFEST = {"id": "local/asks", "permissions": ["state.read"], "optionalPermissions": ["storage"],
                 "settings": [{"id": "name", "type": "text", "label": "Name", "secret": True},
                              {"id": "n", "type": "slider", "label": "N", "min": 0, "max": 10}]}
RELOADS = r"""
import permissions from "longshot/permissions";
import log from "longshot/log";
log.info("has " + permissions.has("storage"));
"""


def check_perms(exe, tmp, c):
    cache = tmp / "game" / "modcache"
    cache.parent.mkdir(parents=True)
    # (a permission past bit 31 of the grants, session: asked, granted and kept as any other, lsapi_perm_bits)
    late = write_mod(tmp / "mods" / "local" / "late", ASKS.replace('"storage"', '"session"'),
                     dict(ASKS_MANIFEST, id="local/late", optionalPermissions=["session"]), imports=False)
    lines = drive(exe, ["user %s" % (tmp / "user-late"), "found %s local/late 0" % late,
                        'listed local/late 1 - ["state.read"]', "resolve %s" % cache, "start", "frames 2", "prompt",
                        "answer cur 1", "frames 2"])
    prompts = [l for l in lines if l.startswith("prompt ")]
    c.true("perms: a permission past bit 31 (session) is a prompt naming it",
           len(prompts) == 1 and prompts[0].split()[2:] == ["3", "local/late", "session"], "\n".join(lines))
    c.eq("perms: past bit 31, allowed, settled, then changed", mod_lines(lines, "local/late"),
         ["start false", "answered true true", "changed session true"])
    asks = write_mod(tmp / "mods" / "local" / "asks", ASKS, ASKS_MANIFEST, imports=False)
    boot = ["user %s" % (tmp / "user"), "found %s local/asks 0" % asks, 'listed local/asks 1 - ["state.read"]',
            "resolve %s" % cache, "start"]
    # a request, answered Allow by its serial: settled at the next frame, then permissions.changed; kept in mods.json
    lines = drive(exe, boot + ["frames 2", "prompt", "answer cur 1", "frames 2", "perm local/asks 1"])
    prompts = [l for l in lines if l.startswith("prompt ")]
    c.true("perms: the request is a prompt of kind 3 naming the permission",
           len(prompts) == 1 and prompts[0].split()[2:] == ["3", "local/asks", "storage"], "\n".join(lines))
    c.eq("perms: allowed, settled, then changed", mod_lines(lines, "local/asks"),
         ["start false", "answered true true", "changed storage true"])
    c.true("perms: the grant saved", 'saved local/asks ["state.read","storage"]' in lines, "\n".join(lines))
    c.true("perms: the page shows it granted", "perm storage 1 1" in lines, "\n".join(lines))
    # an answer for another serial is ignored; Not now is not asked again in the session (declined)
    lines = drive(exe, boot + ["frames 2", "answer 999999 1", "prompt", "answer cur 0", "frames 3", "prompt"])
    c.true("perms: an answer for a prompt that is not the one waiting does nothing",
           not any(l.startswith("saved ") for l in lines) and len([l for l in lines if l.startswith("prompt ")
                                                                 and l != "prompt none"]) == 1, "\n".join(lines))
    c.eq("perms: Not now settles false, and the second request settles false without a prompt",
         mod_lines(lines, "local/asks"), ["start false", "answered false false", "again false"])
    c.eq("perms: no prompt left", lines[-1], "prompt none")
    # a prompt whose mod went between its drawing and the answer: the answer reaches nothing
    lines = drive(exe, boot + ["frames 2", "prompt", "stopall", "prompt", "answer 1 1", "answer 2 1"])
    c.true("perms: a stopped mod's request is no prompt any more", "prompt none" in lines, "\n".join(lines))
    c.true("perms: and its answer saves nothing", not any(l.startswith("saved ") for l in lines), "\n".join(lines))
    # settings as the Mods tab sets them: checked (a slider's steps), heard by the mod, a secret never in the log
    lines = drive(exe, boot + ["setting local/asks 1", "settingset local/asks 1 3", "settingset local/asks 1 3.5",
                               'settingset local/asks 0 "hunter2"', "frames 2", "setting local/asks 1", "flush"])
    c.true("settings: the default first, editable", "setting local/asks n 1 1 0" in lines, "\n".join(lines))
    c.eq("settings: a value on a step kept, one off its steps refused, a text kept",
         [l for l in lines if l.startswith("settingset ")], ["settingset 1", "settingset 0", "settingset 1"])
    c.true("settings: the new value read back", "setting local/asks n 1 0 3" in lines, "\n".join(lines))
    c.true("settings: the mod hears the player's changes",
           {"setting n player", "setting name player"} <= set(mod_lines(lines, "local/asks")), "\n".join(lines))
    c.true("settings: a secret's value is never logged", not any("hunter2" in l for l in lines if l.startswith("LOG ")),
           "\n".join(lines))
    # the host's Open debug page row (gpu/vk/modpage.h MKWVK_MOD_SETTING_DEBUG_KEY = 65536), for a mod that asks for
    # ui.settings: a keybind, no key and no button by default, kept in its settings store, never one of its counted rows
    # nor told to it (settings.changed); none for a mod that does not ask for ui.settings
    lines = drive(exe, boot + ["setting local/asks 65536"])
    c.true("settings: no debug page key for a mod without ui.settings",
           not any(l.startswith("setting local/asks $debugKey") for l in lines), "\n".join(lines))
    dbg = write_mod(tmp / "mods" / "local" / "dbg", RELOADS, {"id": "local/dbg", "permissions": ["ui.settings"]},
                    imports=False)
    dboot = ["user %s" % (tmp / "user"), "found %s local/dbg 0" % dbg, 'listed local/dbg 1 - ["ui.settings"]',
             "resolve %s" % cache, "start"]
    lines = drive(exe, dboot + ["setting local/dbg 65536", 'settingset local/dbg 65536 {"key":"F9","pad":null}',
                                "frames 2", "setting local/dbg 65536", 'settingset local/dbg 65536 {"key":"Nope"}'])
    c.true("settings: the debug page key: none by default", "setting local/dbg $debugKey 1 1 /" in lines, "\n".join(lines))
    c.eq("settings: the debug page key: a key kept, a name that is no key refused",
         [l for l in lines if l.startswith("settingset ")], ["settingset 1", "settingset 0"])
    c.true("settings: the debug page key read back", "setting local/dbg $debugKey 1 0 F9/" in lines, "\n".join(lines))
    c.true("settings: the debug page key is the player's: no settings.changed, said in the log",
           any("local/dbg: the player set its debug page's key" in l for l in lines), "\n".join(lines))
    # a stored value that is not one of the setting's any more (a new version's range): read as its default
    write_mod(asks, ASKS, {**ASKS_MANIFEST, "settings": [ASKS_MANIFEST["settings"][0],
                                                         {"id": "n", "type": "slider", "label": "N", "min": 0, "max": 2}]},
              imports=False)
    lines = drive(exe, boot + ["setting local/asks 1"])
    c.true("settings: a value out of the new range reads as the default", "setting local/asks n 1 1 0" in lines,
           "\n".join(lines))
    # a reload (the mod inspector's, without dev mode: every player's) starts with the grants as they are now: one taken
    # back, then one given, in the Mods tab
    rel = write_mod(tmp / "mods" / "local" / "rel", RELOADS, {"id": "local/rel", "permissions": ["state.read"],
                                                              "optionalPermissions": ["storage"]}, imports=False)
    lines = drive(exe, ["found %s local/rel 0" % rel, 'listed local/rel 1 - ["state.read","storage"]',
                        "resolve %s" % cache, "start", "frames 2", "permset local/rel 1 0", "frames 1", "reload local/rel",
                        "frames 3", "permset local/rel 1 1", "frames 1", "reload local/rel", "frames 3"])
    c.eq("reload: a reload starts with the grants of now", mod_lines(lines, "local/rel"), ["has true", "has false", "has true"])
    c.true("reload: asked for a watched folder mod without dev mode", lines.count("reload 1") == 2, "\n".join(lines))
    c.true("reload: the log says it reloads", any("local/rel: reloading (asked for)" in l for l in lines), "\n".join(lines))


# ---- hot reload, every player's (host/modapi/watch.c over host/mod_watch.c): a real folder watched by the system's notices ----

WATCHED = r"""
import log from "longshot/log";
log.info("start");
"""


def check_watch(exe, tmp, c):
    """the watch over a temp folder, through the loader: a script mod's files changed reload it once (three writes, one
    reload), a src/ edit and a mod.json edit do not (mod.json is the rescan's), a folder staged under a '.' name is told only
    when it is moved into place, mods.json's edit is told, the co-op room's hold keeps a change until it lets go, nothing
    wakes the thread while nothing changes; the walk (=poll) where no notices are, and =0 none; a mod added while the game
    runs starts, and one removed stops"""
    if os.name == "nt":
        print("SKIP: check_watch drives the posix build (tests/modrt_test.c's commands)")
        return
    cache = tmp / "wgame" / "modcache"
    cache.mkdir(parents=True)
    mods = tmp / "wmods"
    w = write_mod(mods / "local" / "w", WATCHED, {"id": "local/w", "permissions": []}, files={"src/x.ts": "x"}, imports=False)
    lst = tmp / "wuser" / "mods.json"
    lst.parent.mkdir()
    lst.write_text('{"mods": []}\n')
    boot = ["found %s local/w 0" % w, "listed local/w 1 - -", "resolve %s" % cache, "start", "watchstart %s %s" % (mods, lst),
            "frames 2"]
    q = ["sleep 800", "frames 3"]
    lines = drive(exe, boot + ["watchstats", "sleep 1500", "watchstats",
                               "append %s" % (w / "main.js"), "append %s" % (w / "main.js"), "append %s" % (w / "main.js")] + q +
                  ["append %s" % (w / "src/x.ts")] + q + ["append %s" % (w / "mod.json")] + q +
                  ["mkdirs %s" % (mods / ".adding-1" / "x"), "append %s" % (mods / ".adding-1" / "x" / "a.js")] + q +
                  ["echo changes-staged", "rename %s %s" % (mods / ".adding-1", mods / "local" / "n")] + q +
                  ["echo changes-moved", "append %s" % lst] + q +
                  ["echo changes-list", "hothold 1", "append %s" % (w / "main.js")] + q + ["echo held", "hothold 0", "frames 3"],
                  timeout=120)
    text = "\n".join(lines)
    stats = [l.split() for l in lines if l.startswith("watchstats ")]
    c.true("watch: the mods folder and the list are watched by notices", stats and stats[0][1:3] == ["1", "1"], text)
    c.true("watch: nothing wakes the thread while nothing changes (1.5 s)", len(stats) == 2 and stats[0][5] == stats[1][5],
           "\n".join(" ".join(s) for s in stats))
    reloads = [l for l in lines if "local/w: reloading (its files changed)" in l]
    starts = mod_lines(lines, "local/w")
    c.eq("watch: three writes reload once, src/ and mod.json none, the held change once let go", len(reloads), 2)
    c.eq("watch: the mod started three times (the start, then two reloads)", starts, ["start", "start", "start"])

    def between(a, b):
        i = lines.index(a) if a else 0
        return [l for l in lines[i:lines.index(b)] if l.startswith("changed ")]
    c.eq("watch: mod.json's edit is the rescan's", [l for l in between(None, "changes-staged")], ["changed 0 1"])
    c.eq("watch: a staged '.' folder is not told; moved into place, once", between("changes-staged", "changes-moved"),
         ["changed 0 1"])
    c.eq("watch: mods.json's edit is told", between("changes-moved", "changes-list"), ["changed 1 0"])
    held = lines.index("held")
    c.true("watch: while held, the change waits; let go, it applies",
           not any("reloading" in l for l in lines[lines.index("changes-list"):held]) and
           any("reloading (its files changed)" in l for l in lines[held:]), text)

    # the walk where no notices are (=poll): two walks alike, then the reload; the list's change told
    write_mod(mods / "local" / "w", WATCHED, {"id": "local/w", "permissions": []}, files={"src/x.ts": "x"}, imports=False)
    lines = drive(exe, boot + ["watchstats", "append %s" % (w / "main.js"), "append %s" % lst, "sleep 4600", "frames 3"],
                  env={"HOS_MODS_WATCH": "poll"}, timeout=60)
    text = "\n".join(lines)
    c.true("watch: =poll walks (no notices)", any(l.startswith("watchstats 0 0 ") for l in lines), text)
    c.true("watch: =poll reloads a changed mod", any("local/w: reloading (its files changed)" in l for l in lines), text)
    c.true("watch: =poll tells the list's change", "changed 1 0" in lines, text)
    lines = drive(exe, boot, env={"HOS_MODS_WATCH": "0"})
    c.true("watch: =0 watches nothing", "watchstart 0" in lines, "\n".join(lines))

    # a mod found while the game runs: listed, started (its switch takes effect at once); removed: stopped
    n = write_mod(mods / "local" / "n2", WATCHED, {"id": "local/n2", "permissions": []}, imports=False)
    lines = drive(exe, boot + ["found %s local/n2 0" % n, "listed local/n2 1 - -", "added local/n2", "frames 3",
                               "gone local/n2", "frames 3"])
    text = "\n".join(lines)
    c.true("watch: a script mod added while the game runs starts at once", "added 2" in lines and
           mod_lines(lines, "local/n2") == ["start"], text)
    c.true("watch: a mod removed while the game runs is stopped",
           any("local/n2 its files were removed from the mods folder" in l for l in lines), text)

    # a game started with no script mod on is not confined (host/sandbox.h): a script mod turned on (the Mods tab's
    # switch, mods.json's), or added, while it runs does not start; its row says to restart. Confined, it starts
    off = ["found %s local/w 0" % w, "listed local/w 0 - -", "resolve %s" % cache, "start", "frames 1"]
    later = ["switch local/w 1", "frames 3", "tab local/w", "found %s local/n2 0" % n, "listed local/n2 1 - -", "added local/n2",
             "frames 3", "tab local/n2"]
    lines = drive(exe, off + ["confined 0"] + later)
    text = "\n".join(lines)
    tabs = [l for l in lines if l.startswith("tab ")]
    c.true("confine: unconfined, a script mod switched on does not start, and says to restart", not mod_lines(lines, "local/w")
           and len(tabs) == 2 and "restart the game to start it (it runs confined)" in tabs[0], text)
    c.true("confine: unconfined, a script mod added does not start, and says to restart",
           "added 0" in lines and not mod_lines(lines, "local/n2") and "restart the game to start it" in tabs[1], text)
    lines = drive(exe, off + ["confined 1"] + later)
    c.true("confine: confined, both start live", mod_lines(lines, "local/w") == ["start"] and "added 2" in lines and
           mod_lines(lines, "local/n2") == ["start"], "\n".join(lines))
    # (a script mod on at the start is no proof the game is confined: the sandbox may not have seen it, a package, so what
    #  the hook says decides alone)
    lines = drive(exe, boot + ["confined 0", "found %s local/n2 0" % n, "listed local/n2 1 - -", "added local/n2", "frames 3"])
    c.true("confine: a script mod on at the start, the game not confined: one added does not start live",
           "added 0" in lines and not mod_lines(lines, "local/n2"), "\n".join(lines))


# ---- a function with no result gives null (host/modapi/bindings.c from_value), as the fake game's does (lib/prelude.js) ----

VOID_MAIN = 'log.info("void " + String(log.info("x")) + " " + typeof log.warn("y"));\n'


def check_fixture_env(exe, tmp, c):
    """The fixture's runs take none of the caller's game switches (a shell's HOS_MOD_TESTS would put the host in the test
    mode, an RX_ or LONGSHOT_ one change what it does unsaid), only those a check gives: drive() run with a probe of
    its environment in place of the host"""
    probe = tmp / "env_probe"
    probe.write_text("#!%s -I\nimport os\nfor k in sorted(os.environ):\n    print('ENV', k)\n" % sys.executable)
    probe.chmod(0o755)
    shell = {"HOS_MOD_TESTS": str(tmp), "HOS_MODS_LIST": str(tmp / "mods.json"), "RX_VK_NO_STATE_LIST": "1",
             "A64_HOT_CHUNK": "0", "OOT_WORK": str(tmp), "LONGSHOT_TRACY": "1"}
    saved = {k: os.environ.get(k) for k in shell}
    os.environ.update(shell)
    try:
        for env in (None, {"HOS_MOD_TESTS_SAVE": "kokiri-start"}):
            names = {l.split(" ", 1)[1] for l in drive(probe, [], env=env) if l.startswith("ENV ")}
            c.eq("fixture: the caller's game switches left out (%s)" % ("no env given" if env is None else "an env given"),
                 sorted(names & set(shell)), [])
            if env:
                c.true("fixture: the check's own switch given", "HOS_MOD_TESTS_SAVE" in names, str(sorted(names)))
            c.true("fixture: the rest of the environment kept", "PATH" in names, str(sorted(names)))
    finally:
        for k, v in saved.items():
            if v is None:
                os.environ.pop(k, None)
            else:
                os.environ[k] = v


def check_void_null(exe, tmp, c):
    lines = run_direct(exe, tmp, "void", VOID_MAIN, after=["frames 1"])
    c.true("values: a function with no result gives null", "void null object" in mod_lines(lines, "local/void"),
           "\n".join(lines))


# ---- Shift+F8, every player's: a reload of every folder mod, never a mod's F8 (host/modapi/dev.c, input.c) ----

F8_MAIN = r"""
import { action } from "longshot/input";
import log from "longshot/log";
const open = action("open");
open.pressed.on((e) => log.info("pressed " + e.frame));
"""


def check_test_grants(exe, tmp, c):
    """The game's test mode (HOS_MOD_TESTS, --mod-tests) grants a tested mod what its manifest lists without a prompt, but
    never the unsafe tier (native, memory.read, memory.write, hooks.unsafe) unless the trust file grants it to that id: the
    grants mods.c merged from mods-trust.json are what listed is given (audit L8: running someone else's tests gave their
    mod everything)"""
    cache = tmp / "game" / "modcache"
    cache.parent.mkdir(parents=True)
    folder = write_mod(tmp / "mods" / "local" / "tg", 'import log from "longshot/log";\nlog.info("start");\n',
                       {"id": "local/tg", "permissions": ["state.read", "memory.read"],
                        "optionalPermissions": ["native", "storage", "memory.write"]}, imports=False)
    perms = ["perm local/tg %d" % k for k in range(5)]

    def granted(trusted):
        lines = drive(exe, ["found %s local/tg 0" % folder, "listed local/tg 1 - %s" % trusted, "resolve %s" % cache]
                      + perms, env={"HOS_MOD_TESTS": str(folder)})
        return [l for l in lines if l.startswith("perm ")]
    c.eq("test mode: the manifest's safe permissions granted, the unsafe tier not", granted("-"),
         ["perm state.read 0 1", "perm memory.read 0 0", "perm native 1 0", "perm storage 1 1", "perm memory.write 1 0"])
    c.eq("test mode: an unsafe permission the trust file grants that id is granted", granted('["memory.read","native"]'),
         ["perm state.read 0 1", "perm memory.read 0 1", "perm native 1 1", "perm storage 1 1", "perm memory.write 1 0"])


def check_dev_shift_f8(exe, tmp, c):
    """Shift+F8 reloads every folder mod, for every player (host/modapi/dev.c reload_key): an action on F8 (the built-in
    mod inspector's key) is held by plain F8, never while Shift is, dev mode or not"""
    mods, cache = tmp / "mods", tmp / "game" / "modcache"
    cache.parent.mkdir(parents=True)
    f8 = write_mod(mods / "local" / "f8", F8_MAIN, {"id": "local/f8", "permissions": ["input.read"], "settings": [
        {"id": "open", "type": "keybind", "label": "Open", "default": "F8"}]}, imports=False)
    boot = ["found %s local/f8 0" % f8, 'listed local/f8 1 - ["input.read"]', "resolve %s" % cache, "start", "frames 2"]
    keys = ["keys F8", "frames 1", "keys", "frames 1", "keys Shift F8", "frames 1", "keys", "frames 3"]
    for name, pre in (("without dev mode", []), ("dev mode", ["devmode 1"])):
        lines = drive(exe, pre + boot + keys)
        c.eq("%s: plain F8 presses an action on F8, Shift+F8 does not" % name, mod_lines(lines, "local/f8"), ["pressed 3"])
        c.true("%s: Shift+F8 reloads the folder mod" % name, any("local/f8: reloading" in l for l in lines),
               "\n".join(lines))


def check_key_held_through(exe, tmp, c):
    """An action's key held while a mod's window or the menu had the input is no press when the game has it back: the
    mod inspector's F8 that closed its window (gpu/vk/vk_modui.cpp: a mod's own key closes its window) is still down a
    frame later, and pressed its action again, which opened the window again. Let go, the next press is one"""
    mods, cache = tmp / "mods", tmp / "game" / "modcache"
    cache.parent.mkdir(parents=True)
    f8 = write_mod(mods / "local" / "f8", F8_MAIN, {"id": "local/f8", "permissions": ["input.read"], "settings": [
        {"id": "open", "type": "keybind", "label": "Open", "default": "F8"}]}, imports=False)
    boot = ["found %s local/f8 0" % f8, 'listed local/f8 1 - ["input.read"]', "resolve %s" % cache, "start", "frames 2"]
    keys = ["keys F8", "frames 1", "keys", "frames 1",           # (pressed: the window opens, with the input)
            "inputtaken 1", "frames 2", "keys F8", "frames 1",   # (F8 again while the window has the input: it closes)
            "inputtaken 0", "frames 3",                         # (the input back to the game, F8 still held)
            "keys", "frames 1", "keys F8", "frames 1", "keys", "frames 2"]   # (let go, then pressed: one press)
    presses = [l for l in mod_lines(drive(exe, boot + keys), "local/f8") if l.startswith("pressed")]
    c.eq("a key held from while the input was taken is no press; the next one is", len(presses), 2)


# ---- dev mode (host/modapi/dev.c): the game's --mod-dev or a test run, which dev.enabled() says; log.debug lines either way ----

DEV_MAIN = r"""
import dev from "longshot/dev";
log.debug("d " + dev.enabled());
"""


def check_dev_mode(exe, tmp, c):
    """dev.enabled() is false in a plain run, true with dev mode on (--mod-dev: modrt_dev_set here) and in a test run
    (HOS_MOD_TESTS); a log.debug line is in the log in every one (the mod inspector filters by level)"""
    root = write_mod(tmp / "dev", DEV_MAIN)
    run = ["grant state.read", "run local/dev %s main.js" % root]
    c.eq("dev mode: off in a plain run, and log.debug still writes its line", mod_lines(drive(exe, run), "local/dev"),
         ["debug: d false"])
    c.eq("dev mode: on with --mod-dev", mod_lines(drive(exe, ["devmode 1"] + run), "local/dev"), ["debug: d true"])
    c.eq("dev mode: on in a test run", mod_lines(drive(exe, run, env={"HOS_MOD_TESTS": str(root)}), "local/dev"),
         ["debug: d true"])


# ---- the Mods tab's switch while the game runs (host/modapi/loader.c "switched while the game runs"; spec 7.6) ----
# A script mod with nothing a start makes is live: off stops it at once (lifecycle.stopping first, the mods that need it
# before it), on starts it as at the start; a mod with files, and one it needs, waits for the next start.

SWITCH_MAIN = ('import log from "longshot/log";\nimport { stopping } from "longshot/lifecycle";\n'
               'log.info("start");\nstopping.on((e) => log.info("stopping " + e.reason + " " + e.mod));\n')


def stops(lines):
    """the lifecycle.stopping lines in the log's order, as "<id> <reason> <mod>" """
    out = []
    for l in lines:
        m = re.search(r"mod runtime: (\S+): stopping (\S+) (\S+)", l) if l.startswith("LOG ") else None
        if m:
            out.append(" ".join(m.groups()))
    return out


def check_switches(exe, tmp, c):
    cache = tmp / "game" / "modcache"
    cache.parent.mkdir(parents=True)
    mods = tmp / "mods"
    lib = write_mod(mods / "local" / "lib", SWITCH_MAIN, {"id": "local/lib", "name": "Lib"}, imports=False)
    app = write_mod(mods / "local" / "app", SWITCH_MAIN, {"id": "local/app", "name": "App", "dependencies": ["local/lib"]},
                    imports=False)
    boot = ["found %s local/lib 0" % lib, "found %s local/app 0" % app, 'listed local/lib 1 - ["state.read"]',
            'listed local/app 1 - ["state.read"]', "resolve %s" % cache, "start", "frames 3"]
    lines = drive(exe, boot + ["live local/lib", "live local/app", "dependents local/lib", "dependents local/app",
                               "switch local/lib 0", "frames 1", "running", "tab local/app", "page local/lib",
                               "page local/app", "switch local/lib 1", "frames 4", "running",
                               "switch local/app 0", "frames 1", "running", "switch local/app 1", "frames 2", "running"])
    all_ = "\n".join(lines)
    c.true("switch: a script mod with nothing a start makes is live", "live local/lib 1" in lines and "live local/app 1" in lines,
           all_)
    c.true("switch: turning the library off stops the mod that needs it, named",
           "dependents local/lib 1 App" in lines and any(l.startswith("dependents local/app 0") for l in lines), all_)
    c.eq("switch: lifecycle.stopping, the mod that needs it first, then the library",
         stops(lines), ["local/app dependency local/lib", "local/lib disabled local/lib", "local/app disabled local/app"])
    c.eq("switch: off at once, on at once, the mod that needs it back by itself, then the mod alone off and on",
         [l for l in lines if l.startswith("running")],
         ["running", "running local/lib local/app", "running local/lib", "running local/lib local/app"])
    c.true("switch: the mod that needs it says why it does not load",
           any(l.startswith("tab ") and "Not loaded: a mod it needs is off (dependency-disabled: local/lib)." in l for l in lines),
           all_)
    c.true("switch: the pages show off and not loaded, live",
           "page local/lib 0 1 0 0 Off." in lines and any(l.startswith("page local/app 6 1 0 0 Not loaded:") for l in lines), all_)
    c.eq("switch: each start runs the entry module afresh", mod_lines(lines, "local/app").count("start"), 3)
    c.true("switch: the log says turned off, and on", any("local/app turned off: local/lib, which it needs, was turned off" in l
                                                          for l in lines) and
           any("local/lib: turned on in the Mods tab" in l for l in lines), all_)
    # turned on from off at the start: the prompt first (mods.c asks it before the switch), the phases hooked by the switch
    p = write_mod(mods / "local" / "p", SWITCH_MAIN, {"id": "local/p", "name": "P"}, imports=False)
    lines = drive(exe, ["found %s local/p 0" % p, "listed local/p 0 - -", "resolve %s" % cache, "start", "page local/p",
                        "prompton local/p", "prompt", "answer cur 1", "switch local/p 1", "phases", "frames 3", "running",
                        "page local/p"])
    all_ = "\n".join(lines)
    c.true("switch on: nothing hooked while nothing is on (gate 5)", lines.count("phases 0") == 1 and "page local/p 0 1 0 0 Off."
           in lines, all_)
    c.true("switch on: the ENABLE prompt, answered, turns it on", "prompton local/p 1" in lines and "enable local/p" in lines and
           any(l.startswith("prompt ") and l.split()[2:4] == ["0", "local/p"] for l in lines), all_)
    c.true("switch on: hooked, started with its grant, running", "phases 2" in lines and "running local/p" in lines and
           "page local/p 2 1 0 1 Running." in lines and mod_lines(lines, "local/p") == ["start"], all_)
    # a mod with files the start serves, and a mod it needs: not live, their switches wait for the next start
    f = write_mod(mods / "local" / "f", SWITCH_MAIN, {"id": "local/f", "dependencies": ["local/needed"]}, imports=False)
    nd = write_mod(mods / "local" / "needed", SWITCH_MAIN, {"id": "local/needed"}, imports=False)
    lines = drive(exe, ["found %s local/f 0" % f, "found %s local/needed 0" % nd, 'listed local/f 1 - ["state.read"]',
                        'listed local/needed 1 - ["state.read"]', "files local/f", "resolve %s" % cache, "start", "frames 3",
                        "live local/f", "live local/needed", "switch local/f 0", "switch local/needed 0", "frames 2",
                        "running", "page local/f"])
    c.true("not live: files, and the mod files need", "live local/f 0" in lines and "live local/needed 0" in lines and
           "running local/needed local/f" in lines and not stops(lines) and
           any(l.startswith("page local/f 2 0 0 1 ") for l in lines), "\n".join(lines))
    # stopped by its faults: its page starts it again (no lifecycle.stopping for a fault stop)
    x = write_mod(mods / "local" / "x", SWITCH_MAIN, {"id": "local/x"}, imports=False)
    lines = drive(exe, ["found %s local/x 0" % x, 'listed local/x 1 - ["state.read"]', "resolve %s" % cache, "start",
                        "frames 2", "restart local/x", "faultstop local/x", "frames 1", "page local/x", "restart local/x",
                        "frames 2", "running", "page local/x"])
    all_ = "\n".join(lines)
    c.true("restart: not while it runs; stopped by faults, its page says so and can start it",
           "restart local/x 0" in lines and any(l.startswith("page local/x 4 1 1 0 Stopped for this session: stopped after 3 "
                                                              "faults") for l in lines), all_)
    c.true("restart: started again, afresh", "restart local/x 1" in lines and "running local/x" in lines and
           mod_lines(lines, "local/x") == ["start", "start"] and "page local/x 2 1 0 1 Running." in lines and not stops(lines),
           all_)
    # on, waiting for its grants, then off: the prompt is withdrawn
    w = write_mod(mods / "local" / "w", SWITCH_MAIN, {"id": "local/w"}, imports=False)
    lines = drive(exe, ["found %s local/w 0" % w, "listed local/w 1 - -", "resolve %s" % cache, "start", "page local/w",
                        "prompt", "switch local/w 0", "frames 1", "prompt", "page local/w"])
    c.true("waits, then off: its prompt goes", any(l.startswith("page local/w 3 1 0 0 Not started:") for l in lines) and
           lines[-2] == "prompt none" and lines[-1] == "page local/w 0 1 0 0 Off.", "\n".join(lines))
    # one turned on that cannot load beside a mod that runs: it stays on and says why, and starts once that one is off
    r = write_mod(mods / "local" / "r", SWITCH_MAIN, {"id": "local/r"}, imports=False)
    q = write_mod(mods / "local" / "q", SWITCH_MAIN, {"id": "local/q", "dependencies": ["!local/r"]}, imports=False)
    lines = drive(exe, ["found %s local/r 0" % r, "found %s local/q 0" % q, 'listed local/r 1 - ["state.read"]',
                        'listed local/q 0 - ["state.read"]', "resolve %s" % cache, "start", "frames 2", "switch local/q 1",
                        "frames 2", "running", "page local/q", "switch local/r 0", "frames 3", "running"])
    all_ = "\n".join(lines)
    c.true("switch on: an incompatible one stays out, the one running keeps running",
           "running local/r" in lines and any(l.startswith("page local/q 6 1 0 0 Not loaded:") and "incompatible" in l
                                              for l in lines), all_)
    c.true("switch on: it starts once the other is off", lines[-1] == "running local/q" and stops(lines) ==
           ["local/r disabled local/r"], all_)


# ---- (longshot) system mods: trusted by the build's table, refused otherwise; inspect() from the C counters ----

INSPECTOR_MAIN = r"""import { inspect, logs, setEnabled, restart } from "longshot/mods";
import { frame } from "longshot/game";
import log from "longshot/log";
let n = 0;
frame.on(() => {
  if (++n !== 4) return;
  const s = inspect();
  const p = s.mods.find((m) => m.id === "local/p");
  log.info("snap " + JSON.stringify({
    frozen: Object.isFrozen(s) && Object.isFrozen(s.mods) && Object.isFrozen(p) && Object.isFrozen(p.history),
    same: s === inspect(), ids: s.mods.map((m) => m.id + ":" + m.state + ":" + m.system), frame: s.frame,
    hist: p.history.length, heap: p.heapBytes > 0 && p.heapLimit === 64 * 1024 * 1024, subs: p.subscriptions,
    budget: s.budget.frameFaultMs, running: s.running, numbers: typeof p.frameMs === "number" && typeof p.averageMs === "number",
    ui: p.ui.nodes, claims: p.claims.length, slow: p.lastSlow, none: s.mods[0].lastSlow }));
  log.info("logs " + JSON.stringify(logs("local/p").map((l) => l.level + ":" + l.text)));
  log.info("set " + setEnabled("local/p", false) + " restart " + restart("local/p"));
  try { logs("nobody/here"); } catch (e) { log.info("unknown " + e.name); }
});
"""
PLAYER_MAIN = r"""import game, { frame } from "longshot/game";
import log from "longshot/log";
log.info("hello from p");
let k = 0;
frame.on(() => { if (++k === 2) game.flags.get("spin:3"); });   // (one frame over the 2 ms warning: its lastSlow)
"""
ASKS_MAIN = r"""import { inspect } from "longshot/mods";
import log from "longshot/log";
try { inspect(); log.info("inspected"); } catch (e) { log.info("inspect " + e.name + " " + e.permission); }
"""


def tree_hash(folder):
    """nx2/system_mods.py's tree hash: what a build's host/modapi/system_mods.h holds for a system mod's folder"""
    import importlib.util
    spec = importlib.util.spec_from_file_location("system_mods", ROOT / "nx2" / "system_mods.py")
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    return mod.tree_hash(str(folder))


def check_system(exe, tmp, c):
    game = tmp / "game"
    cache = game / "modcache"
    cache.mkdir(parents=True)
    insp = write_mod(game / "system_mods" / "insp", INSPECTOR_MAIN, {
        "id": "system/insp", "name": "Insp", "permissions": ["mods.inspect", "mods.control"],
        "system": {"enabled": "with-mods"}}, imports=False)
    p = write_mod(tmp / "mods" / "local" / "p", PLAYER_MAIN, {"id": "local/p", "name": "P", "permissions": ["state.read"]},
                  imports=False)
    sha = tree_hash(insp)
    boot = ["systrust insp %s 1" % sha, "sysscan %s/ 1" % game, "found %s local/p 0" % p, "listed system/insp 1 - -",
            'listed local/p 1 - ["state.read"]', "resolve %s" % cache, "start", "frames 7", "issystem system/insp", "issystem local/p"]
    lines = drive(exe, boot + ["perm system/insp 0", "page system/insp"])
    all_ = "\n".join(lines)
    c.true("system: a trusted system mod is told to mods.c, on by its manifest", "sysadd system/insp 1 0" in lines, all_)
    c.true("system: it is a system mod, the player's is not", "issystem system/insp 1" in lines and "issystem local/p 0" in lines,
           all_)
    c.true("system: granted what its manifest lists with no prompt", "perm mods.inspect 0 1" in lines and
           not any(l.startswith("saved ") for l in lines), all_)
    snap = [l.split("snap ", 1)[1] for l in mod_lines(lines, "system/insp") if l.startswith("snap ")]
    got = json.loads(snap[0]) if snap else {}
    c.eq("inspect(): the rows, system mods first, with their state", got.get("ids"),
         ["system/insp:running:true", "local/p:running:false"])
    c.true("inspect(): frozen, one object a frame", got.get("frozen") is True and got.get("same") is True, snap[0] if snap else all_)
    c.true("inspect(): from the C counters: frames in the ring, the heap, the subscriptions, the budget",
           got.get("hist", 0) >= 2 and got.get("heap") is True and got.get("subs", 0) >= 1 and got.get("budget") == 8 and
           got.get("running") == 2 and got.get("numbers") is True and got.get("ui") == 0, snap[0] if snap else all_)
    slow = got.get("slow") or {}
    calls = slow.get("calls") or [{}]
    c.true("inspect(): lastSlow, the last frame over the warning as numbers: its CPU, the API's calls by name, the rest",
           slow.get("cpuMs", 0) >= 2.5 and slow.get("wallMs", 0) >= slow.get("cpuMs", 0) * 0.9 and slow.get("faulted") is False
           and calls[0].get("name") == "game.flags.get" and calls[0].get("count") == 1 and calls[0].get("ms", 0) >= 2.5
           and slow.get("apiCalls", 0) >= 1 and "gcMs" in slow and "gcRuns" in slow and slow.get("ownMs", -1) >= 0
           and ("pageFaults" in slow) and slow.get("frame", 0) > 0 and got.get("none", 0) is None,
           snap[0] if snap else all_)
    logs = [l for l in mod_lines(lines, "system/insp") if l.startswith("logs ")]
    c.true("logs(): the mod's own lines", bool(logs) and "info:hello from p" in logs[0], all_)
    c.true("setEnabled(): through mods.c's switch (mods.json), restart() only for a stopped mod",
           "control local/p 0" in lines and any(l.endswith("set true restart false") for l in mod_lines(lines, "system/insp")),
           all_)
    c.true("logs(): an id that is no mod's is ArgumentError", "unknown ArgumentError" in mod_lines(lines, "system/insp"), all_)

    # a mod the player installs that asks for mods.inspect: refused before it starts, granted or not
    q = write_mod(tmp / "mods" / "local" / "q", ASKS_MAIN, {"id": "local/q", "permissions": ["mods.inspect"]}, imports=False)
    lines = drive(exe, ["found %s local/q 0" % q, 'listed local/q 1 - ["mods.inspect"]', "resolve %s" % cache, "start",
                        "frames 3", "running", "tab local/q"])
    all_ = "\n".join(lines)
    c.true("system-only: a player's mod asking for mods.inspect never starts, and says why",
           "running" in lines and not mod_lines(lines, "local/q") and
           any(l.startswith("tab ") and "only Longshot's built-in mods may hold" in l for l in lines), all_)
    # ... nor in its optional permissions, nor with a system/ id of its own in the mods folder
    r = write_mod(tmp / "mods" / "local" / "r", ASKS_MAIN, {"id": "local/r", "permissions": [],
                                                            "optionalPermissions": ["mods.control"]}, imports=False)
    fake = write_mod(tmp / "mods" / "system" / "insp", INSPECTOR_MAIN, {"id": "system/insp",
                                                                        "permissions": ["mods.inspect"]}, imports=False)
    lines = drive(exe, ["found %s local/r 0" % r, "found %s system/insp 0" % fake, 'listed local/r 1 - []',
                        "resolve %s" % cache, "start", "frames 2", "running", "issystem system/insp"])
    all_ = "\n".join(lines)
    c.true("system-only: an optional mods.control is refused too", "running" in lines and not mod_lines(lines, "local/r"), all_)
    c.true("system/ ids: one in the player's mods folder is refused (local/ and its path)",
           "found local/system/insp" in lines and "issystem system/insp 0" in lines, all_)

    # copied in by hand: a folder of system_mods/ that is not in the build's table is never read; one whose files were
    # changed is refused, loudly; one changed after the scan does not start
    write_mod(game / "system_mods" / "copied", INSPECTOR_MAIN, {"id": "system/copied", "permissions": ["mods.inspect"]},
              imports=False)
    lines = drive(exe, ["systrust insp %s 1" % sha, "sysscan %s/ 1" % game])
    all_ = "\n".join(lines)
    c.true("copied in: not in the table, never loaded, said as an error",
           any(l.startswith("LOG 0 ") and "system_mods/copied is not one of this Longshot's built-in mods" in l for l in lines)
           and not any("sysadd system/copied" in l for l in lines), all_)
    (insp / "extra.js").write_text("// added by hand\n", encoding="utf-8")
    lines = drive(exe, ["systrust insp %s 1" % sha, "sysscan %s/ 1" % game, "listed system/insp 1 - -", "resolve %s" % cache,
                        "start", "frames 3", "running", "issystem system/insp", "page system/insp"])
    all_ = "\n".join(lines)
    c.true("changed: a file added to a system mod's folder fails the build's hash: not loaded, an error, not trusted",
           any(l.startswith("LOG 0 ") and "the built-in mod system/insp is not loaded" in l and "not the ones this Longshot's "
               "build installed" in l for l in lines) and "running" in lines and "issystem system/insp 0" in lines, all_)
    (insp / "extra.js").unlink()
    lines = drive(exe, ["systrust insp %s 1" % sha, "sysscan %s/ 1" % game, "listed system/insp 1 - -", "resolve %s" % cache,
                        "start", "append " + str(insp / "main.js"), "frames 3", "running"])
    all_ = "\n".join(lines)
    c.true("changed after the start's check: checked again as it starts, it does not",
           any(l.startswith("LOG 0 ") and "the built-in mod system/insp did not start" in l for l in lines) and
           "running" in lines, all_)
    c.true("with no mod of the player's, a with-mods system mod is not even looked at",
           "sysscan 0" in drive(exe, ["systrust insp %s 1" % sha, "sysscan %s/ 0" % game]), "")



# ---- "always" system mods: in a game with no mods, in Safe start, and HOS_SYSTEM_MODS_OFF (host/modapi/system.c) ----

ALWAYS_MAIN = r"""import log from "longshot/log";
log.info("always here");
"""


def check_reserve(exe, tmp, c):
    """The start's order (host/mods.c): the mods found and listed, resolved (each row's chosen points into the found
    array), then modrt_reserve (hot_begin) keeps the arrays' places, growing them by the places kept for later. More than
    16 mods found (the array grew past its first 16 places, as the feature suite's 18 and the 2 system mods do) and the
    reserve moves it: every row's chosen must follow it, or the first frame's start reads its manifest from freed memory
    (the game's crash at the first frame: on_frame, start_pending's optional permissions)"""
    game = tmp / "game"
    cache = game / "modcache"
    cache.mkdir(parents=True)
    sysmod = write_mod(game / "system_mods" / "s", 'log.info("started");\n', {
        "id": "system/s", "name": "S", "permissions": ["state.read"], "system": {"enabled": "with-mods"}})
    cmds = ["systrust s %s 1" % tree_hash(sysmod), "sysscan %s/ 1" % game, "listed system/s 1 - -"]
    ids = ["local/m%02d" % i for i in range(20)]
    for mid in ids:
        folder = write_mod(tmp / "mods" / mid, 'log.info("started");\n', {"id": mid, "name": mid})
        cmds += ["found %s %s 0" % (folder, mid), 'listed %s 1 - ["state.read"]' % mid]
    cmds += ["resolve %s" % cache, "reserve", "samemanifest system/s", "start", "frames %d" % (len(ids) + 2)]   # (one a frame)
    lines = drive(exe, cmds)
    all_ = "\n".join(lines)
    c.true("reserve: a row's chosen version follows the found array as the start's reserve moves it",
           "samemanifest system/s 1" in lines, all_)
    c.eq("reserve: and every mod starts, one a frame from the first, its manifest read where it is",
         [mid for mid in ["system/s"] + ids if "started" not in mod_lines(lines, mid)], [])


def check_system_always(exe, tmp, c):
    game = tmp / "game-always"
    cache = game / "modcache"
    cache.mkdir(parents=True)
    alw = write_mod(game / "system_mods" / "alw", ALWAYS_MAIN, {
        "id": "system/alw", "name": "Alw", "permissions": [], "system": {"enabled": "always"}}, imports=False)
    insp = write_mod(game / "system_mods" / "insp", INSPECTOR_MAIN, {
        "id": "system/insp", "name": "Insp", "permissions": ["mods.inspect", "mods.control"],
        "system": {"enabled": "with-mods"}}, imports=False)
    write_mod(game / "system_mods" / "copied", PLAYER_MAIN, {"id": "system/copied"}, imports=False)
    trust = ["systrust alw %s 3" % tree_hash(alw), "systrust insp %s 1" % tree_hash(insp)]
    lines = drive(exe, trust + ["sysscan %s/ 0" % game, "listed system/alw 1 - -", "resolve %s" % cache, "start", "frames 2"])
    all_ = "\n".join(lines)
    c.true("always: with no mod of the player's, an \"always\" system mod is found and runs, a with-mods one is not looked at",
           "sysscan 1" in lines and "sysadd system/alw 1 0" in lines and not any("sysadd system/insp" in l for l in lines)
           and "always here" in mod_lines(lines, "system/alw"), all_)
    # the sandbox confines the game at its start only for a script mod of the player's (host/sandbox_linux.c and
    # host/sandbox_windows.c script_mod_on read the mods folder alone): an "always" system mod with a script is not one. A
    # player's script mod added while such a game runs unconfined waits for a restart; confined, it starts
    n = write_mod(tmp / "mods-always" / "local" / "n", ALWAYS_MAIN, {"id": "local/n", "permissions": []}, imports=False)
    live = ["found %s local/n 0" % n, "listed local/n 1 - -", "added local/n", "frames 3", "tab local/n"]
    start = trust + ["sysscan %s/ 0" % game, "listed system/alw 1 - -", "resolve %s" % cache, "start", "frames 2"]
    lines = drive(exe, start + ["confined 0"] + live)
    all_ = "\n".join(lines)
    c.true("always: a script mod of the player's added while an unconfined game runs (only system/alw on at its start) "
           "does not start, and says to restart", "always here" in mod_lines(lines, "system/alw") and "added 0" in lines and
           not mod_lines(lines, "local/n") and
           any(l.startswith("tab ") and "restart the game to start it (it runs confined)" in l for l in lines), all_)
    lines = drive(exe, start + ["confined 1"] + live)
    c.true("always: ... and in a confined game it starts live", "added 2" in lines and
           mod_lines(lines, "local/n") == ["always here"], "\n".join(lines))
    # Safe start (HOS_NO_MODS=1, host/mods.c): the "always" system mods alone, as a game with no mods; a folder no build
    # installed not even named
    lines = drive(exe, trust + ["sysscansafe %s/" % game, "listed system/alw 1 - -", "resolve %s" % cache, "start", "frames 2"])
    all_ = "\n".join(lines)
    c.true("Safe start: the \"always\" system mods alone are found, and run",
           "sysscan 1" in lines and "sysadd system/alw 1 0" in lines and not any("sysadd system/insp" in l for l in lines)
           and "always here" in mod_lines(lines, "system/alw"), all_)
    c.true("Safe start: a system_mods/ folder no build installed is not even named",
           not any("system_mods/copied" in l for l in lines), all_)
    # HOS_SYSTEM_MODS_OFF: the system mods it names (or every one, "*") not looked at this run
    off = lambda v, n: drive(exe, trust + ["sysscan %s/ %d" % (game, n)], env={"HOS_SYSTEM_MODS_OFF": v})
    c.true("HOS_SYSTEM_MODS_OFF=alw: that one is not looked at, in a game with no mods nothing is", "sysscan 0" in off("alw", 0), "")
    got = off("x, alw", 1)
    c.true("HOS_SYSTEM_MODS_OFF=x, alw: with a mod of the player's, the others still are",
           "sysscan 1" in got and any("sysadd system/insp" in l for l in got) and not any("sysadd system/alw" in l for l in got),
           "\n".join(got))
    c.true("HOS_SYSTEM_MODS_OFF=*: no system mod at all (the parity gates' runs)", "sysscan 0" in off("*", 1), "")
    c.true("HOS_SYSTEM_MODS_OFF=*, Safe start: nothing at all",
           "sysscan 0" in drive(exe, trust + ["sysscansafe %s/" % game], env={"HOS_SYSTEM_MODS_OFF": "*"}), "")


# ---- Discord's two switches from before it was a mod (gpu/vk/switches.def): HOS_DISCORD=0 leaves system/discord unread
# and unstarted (no runtime, no network engine for it), HOS_DISCORD_APP_ID is its appId setting for the run ----

APP_ID_MAIN = r"""import settings from "longshot/settings";
import log from "longshot/log";
log.info("appId " + settings.get("appId"));
"""


def check_discord_switches(exe, tmp, c):
    game = tmp / "game-dswitch"
    cache = game / "modcache"
    cache.mkdir(parents=True)
    disc = write_mod(game / "system_mods" / "discord", APP_ID_MAIN, {
        "id": "system/discord", "name": "Discord", "permissions": [], "system": {"enabled": "always"},
        "settings": [{"id": "appId", "type": "text", "label": "App", "scope": "global", "maxLength": 20,
                      "default": "1570559772111933578"}]}, imports=False)
    alw = write_mod(game / "system_mods" / "alw", ALWAYS_MAIN, {
        "id": "system/alw", "name": "Alw", "permissions": [], "system": {"enabled": "always"}}, imports=False)
    # (the table's switches, as modapi/generate.py writes them from system/discord's "offSwitch" and "settingSwitches":
    #  the build's own table names the same two)
    header = (ROOT / "host" / "modapi" / "system_mods.h").read_text(encoding="utf-8")
    c.true("the build's table: system/discord's HOS_DISCORD and HOS_DISCORD_APP_ID (assets/modding/system/discord/mod.json)",
           '{"discord", 0, "HOS_DISCORD"},' in header and '{"discord", "appId", "HOS_DISCORD_APP_ID"},' in header, "")
    trust = ["systrust discord %s 3" % tree_hash(disc), "systrust alw %s 3" % tree_hash(alw),
             "sysswitch discord - HOS_DISCORD", "sysswitch discord appId HOS_DISCORD_APP_ID"]
    for v in ("0", "false"):
        got = drive(exe, trust + ["sysscan %s/ 0" % game], env={"HOS_DISCORD": v})
        c.true("HOS_DISCORD=%s: system/discord is not looked at, the other always mods are" % v,
               "sysscan 1" in got and not any("sysadd system/discord" in l for l in got) and
               any("sysadd system/alw" in l for l in got), "\n".join(got))
        got = drive(exe, trust + ["sysscan %s/ 1" % game], env={"HOS_DISCORD": v})
        c.true("HOS_DISCORD=%s: not with a mod of the player's either" % v,
               not any("sysadd system/discord" in l for l in got), "\n".join(got))
    got = drive(exe, trust + ["sysscansafe %s/" % game], env={"HOS_DISCORD": "0"})
    c.true("HOS_DISCORD=0, Safe start: not looked at", not any("sysadd system/discord" in l for l in got), "\n".join(got))
    got = drive(exe, trust + ["sysscan %s/ 0" % game], env={"HOS_DISCORD": "1"})
    c.true("HOS_DISCORD=1: system/discord is looked at, as unset", any("sysadd system/discord" in l for l in got),
           "\n".join(got))
    start = ["user %s" % (tmp / "user"), "sysscan %s/ 0" % game, "listed system/discord 1 - -", "resolve %s" % cache,
             "start", "frames 2"]
    got = drive(exe, trust + start)
    c.eq("HOS_DISCORD_APP_ID unset: appId is its setting's value", mod_lines(got, "system/discord"),
         ["appId 1570559772111933578"])
    got = drive(exe, trust + start, env={"HOS_DISCORD_APP_ID": "123456789012345678"})
    c.eq("HOS_DISCORD_APP_ID: appId is the switch's for this run", mod_lines(got, "system/discord"),
         ["appId 123456789012345678"])
    got = drive(exe, trust + start, env={"HOS_DISCORD_APP_ID": "x" * 40})
    c.eq("HOS_DISCORD_APP_ID not one of the setting's values: the setting's", mod_lines(got, "system/discord"),
         ["appId 1570559772111933578"])


# ---- longshot/ipc (host/modapi/net.c's section, over the network engine host/broker_net.c on its in-process link): a fake
# program on a Unix socket in a short folder (the queue's TMPDIR is too long for a socket's path), $XDG_RUNTIME_DIR pointed
# at it. The engine opens only endpoints a system mod of this build declares (host/modapi/system_mods.h: system/discord's),
# so the test's endpoints are discord-ipc-N ones ----

IPC_MAIN = r"""import ipc from "longshot/ipc";
import { gameStarted } from "longshot/time";
import log from "longshot/log";
const t = (name, f) => { try { log.info(name + " = " + f()); } catch (e) {
  log.info(name + " ! " + e.name + (e.permission ? " " + e.permission : "")); } };
const dec = (b) => String.fromCharCode(...b);
const enc = (s) => Uint8Array.from(s, (ch) => ch.charCodeAt(0));
const at = (n) => "unix:$XDG_RUNTIME_DIR/discord-ipc-" + n;
log.info("started " + typeof gameStarted() + " " + (gameStarted() > 1600000000) + " " + (gameStarted() === gameStarted()));
log.info("limits " + JSON.stringify(ipc.limits) + " pid " + (ipc.pid > 0));
t("undeclared", () => ipc.connect(at(5)));
t("elsewhere", () => ipc.connect("unix:/etc/passwd"));
t("not an endpoint", () => ipc.connect("unix:../x"));
t("a range", () => ipc.connect("unix:$XDG_RUNTIME_DIR/discord-ipc-{0-3}"));
t("not a string", () => ipc.connect(3));
let round = 0;
function open() {
  const c = ipc.connect(at(0));
  log.info("send early " + c.send(enc("hello" + round)) + " connected " + c.connected());
  c.data.on((b) => {
    log.info("data " + dec(b) + " connected " + c.connected());
    if (dec(b).startsWith("echo:hello")) c.send(enc("bye"));
  });
  c.closed.on((e) => {
    log.info("closed " + e.error + " send " + c.send(enc("x")) + " connected " + c.connected());
    if (++round < 2) open(); else rest();
  });
}
open();
function rest() {
  const none = ipc.connect(at(1));
  none.closed.on((e) => log.info("nothing there " + e.error));
  const held = [none, ipc.connect(at(2)), ipc.connect(at(2)), ipc.connect(at(2))];
  t("fifth", () => ipc.connect(at(3)));
  t("too big", () => held[1].send(new Uint8Array(65537)));
  let sent = 0;
  try { for (let i = 0; i < 6; i++) { held[1].send(new Uint8Array(60000)); sent++; } } catch (e) { log.info("rate " + sent + " " + e.name); }
  t("not bytes", () => held[1].send("text"));
  held[1].close();
  t("stale send", () => held[1].send(enc("x")));
  t("stale connected", () => held[1].connected());
  held[1].close();
  log.info("closed twice: nothing");
  for (const h of held.slice(1)) h.close();   // (not none: its closed is still to come)
  let made = 0;
  try { for (let i = 0; i < 60; i++) { ipc.connect(at(2)).close(); made++; } } catch (e) { log.info("attempts " + made + " " + e.name); }
}
"""


class IpcPeer:
    """Fake programs on Unix sockets: discord-ipc-0 echoes what comes ("echo:" before it) and closes at "bye";
    discord-ipc-2 accepts and holds; nothing listens at discord-ipc-1"""

    def __init__(self, folder):
        import socket
        import threading
        self.folder = folder
        self.stop = False
        self.got = []
        self.socks = []
        self.threads = []
        for name, echo in (("discord-ipc-0", True), ("discord-ipc-2", False)):
            s = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
            s.bind(os.path.join(folder, name))
            s.listen(16)
            s.settimeout(0.2)
            self.socks.append(s)
            th = threading.Thread(target=self.serve, args=(s, echo), daemon=True)
            th.start()
            self.threads.append(th)

    def serve(self, s, echo):
        import threading
        while not self.stop:
            try:
                conn, _ = s.accept()
            except OSError:
                continue
            threading.Thread(target=self.one, args=(conn, echo), daemon=True).start()

    def one(self, conn, echo):
        conn.settimeout(0.2)
        while not self.stop:
            try:
                b = conn.recv(65536)
            except OSError:
                continue
            if not b:
                break
            self.got.append(b)
            if echo and b == b"bye":
                break
            if echo:
                conn.sendall(b"echo:" + b)
        conn.close()

    def close(self):
        self.stop = True
        for s in self.socks:
            s.close()


def short_dir():
    """A folder for sockets whose paths fit a sockaddr_un (108 bytes), whatever TMPDIR the queue gives"""
    return tempfile.mkdtemp(prefix="lsi", dir="/tmp")


def system_game(tmp, name, main, manifest):
    game = tmp / ("game-" + name)
    (game / "modcache").mkdir(parents=True)
    folder = write_mod(game / "system_mods" / name, main, manifest, imports=False)
    return game, folder


def check_ipc(exe, tmp, c):
    sock = short_dir()
    peer = IpcPeer(sock)
    try:
        game, folder = system_game(tmp, "ipct", IPC_MAIN, {
            "id": "system/ipct", "name": "Ipct", "permissions": ["ipc"], "system": {"enabled": "always"},
            "ipc": ["unix:$XDG_RUNTIME_DIR/discord-ipc-{0-3}"]})
        cmds = ["user %s" % (tmp / "user"), "systrust ipct %s 3" % tree_hash(folder), "sysscan %s/ 0" % game,
                "listed system/ipct 1 - -", "resolve %s" % (game / "modcache"), "start"]
        for _ in range(150):
            cmds += ["frames 1", "sleepms 20"]
        lines = drive(exe, cmds, timeout=120, env={"XDG_RUNTIME_DIR": sock})
    finally:
        peer.close()
        shutil.rmtree(sock, ignore_errors=True)
    logs = mod_lines(lines, "system/ipct")
    all_ = "\n".join(l for l in lines if "ipct" in l) or "\n".join(lines[-40:])
    c.true("ipc: time.gameStarted() is a whole second of the game's start, the same each time", "started number true true" in logs, all_)
    c.true("ipc: the limits and the pid", 'limits {"connections":4,"messageBytes":65536,"bytesPerSecond":262144,'
           '"connectsPer10s":40} pid true' in logs, all_)
    c.true("ipc: an endpoint the manifest does not declare is PermissionError (permission ipc)",
           "undeclared ! PermissionError ipc" in logs and "elsewhere ! PermissionError ipc" in logs, all_)
    c.true("ipc: not an endpoint, a pattern's range, not a string: ArgumentError",
           "not an endpoint ! ArgumentError" in logs and "a range ! ArgumentError" in logs and
           "not a string ! ArgumentError" in logs, all_)
    c.true("ipc: a send before it is connected is queued and reaches the program, in order",
           "send early true connected false" in logs and b"hello0" in peer.got and b"hello1" in peer.got, all_)
    c.true("ipc: the program's bytes arrive as data, connected() true", "data echo:hello0 connected true" in logs, all_)
    c.true("ipc: the program closing it: closed with error null, then send() false and connected() false",
           logs.count("closed null send false connected false") == 2, all_)
    c.true("ipc: connected again after it closed (a reconnect)", "data echo:hello1 connected true" in logs, all_)
    c.true("ipc: nothing listening: closed with error failed", "nothing there failed" in logs, all_)
    c.true("ipc: a fifth connection at once is LimitError", "fifth ! LimitError" in logs, all_)
    c.true("ipc: a send over 65,536 bytes is LimitError", "too big ! LimitError" in logs, all_)
    c.true("ipc: more than 262,144 bytes in a second is LimitError (4 sends of 60,000 pass)", "rate 4 LimitError" in logs, all_)
    c.true("ipc: a send of anything but a Uint8Array is ArgumentError", "not bytes ! ArgumentError" in logs, all_)
    c.true("ipc: after close() (its release) the handle is stale, and a second close() does nothing",
           "stale send ! StaleHandleError" in logs and "stale connected ! StaleHandleError" in logs and
           "closed twice: nothing" in logs, all_)
    c.true("ipc: 40 connect attempts in 10 s, then LimitError", "attempts 34 LimitError" in logs, all_)
    c.true("ipc: no fault", not any(l.startswith("LOG 1 ") and "system/ipct" in l and "fault" in l for l in lines), all_)

    # a player's mod with "ipc" or the permission: refused by the manifest reader (system mods only, for now)
    for name, man in (("ipa", {"permissions": ["ipc"], "ipc": ["unix:$XDG_RUNTIME_DIR/discord-ipc-{0-9}"]}),
                      ("ipb", {"permissions": ["ipc"]})):
        q = write_mod(tmp / "mods" / "local" / name, IPC_MAIN, {"id": "local/" + name, **man}, imports=False)
        lines = drive(exe, ["found %s local/%s 0" % (q, name), "listed local/%s 1 - [\"ipc\"]" % name,
                            "resolve %s" % (tmp / ("cache-" + name)), "start", "frames 3", "running"])
        c.true("ipc: a player's mod naming %s never starts" % ("\"ipc\"" if "ipc" in man else "the permission"),
               not mod_lines(lines, "local/" + name), "\n".join(lines))


# ---- system/discord itself in the runtime: what it costs while no Discord runs (it is "always": every game runs it),
# and its settings that were longshot_options.ini's lines (legacyOption, host/modapi/settings.c) ----

def discord_game(tmp):
    game = tmp / "game-discord"
    (game / "modcache").mkdir(parents=True)
    folder = game / "system_mods" / "discord"
    folder.mkdir(parents=True)
    src = ROOT / "assets" / "modding" / "system" / "discord"
    shutil.copy(src / "mod.json", folder / "mod.json")
    shutil.copytree(src / "src", folder / "src")   # (shipped as it is: the game compiles it, host/modapi/ts.c)
    return game, folder


def check_discord_idle(exe, tmp, c):
    if not TS_LIB.is_file():   # (system/discord is TypeScript, src/ as it ships: the game compiles it)
        print("note: system/discord not run: it is TypeScript, and no %s (python -I scripts/longshot_ts.py build)"
              % TS_LIB)
        return
    game, folder = discord_game(tmp)
    sock = short_dir()   # (an empty runtime folder: no Discord there)
    boot = ["user %s" % (tmp / "user"), "systrust discord %s 3" % tree_hash(folder), "sysscan %s/ 0" % game,
            "listed system/discord 1 - -", "resolve %s" % (game / "modcache"), "start"]
    sweep = []
    for _ in range(120):   # (its first sweep: an attempt after another, each answered by the engine's thread)
        sweep += ["frames 1", "sleepms 5"]
    idle = ["heapused", "frames 1", "cost"] + ["frames 1"] * 600 + ["cost", "timeframes 20000"]
    try:
        lines = drive(exe, boot + sweep + idle + ["advance 16"] + sweep + ["heapused"], timeout=120,
                      env={"XDG_RUNTIME_DIR": sock})
    finally:
        shutil.rmtree(sock, ignore_errors=True)
    logs = mod_lines(lines, "system/discord")
    all_ = "\n".join(logs) or "\n".join(lines[-40:])
    c.true("discord: \"always\": with no mod of the player's it is found, and runs",
           "sysadd system/discord 1 0" in lines and any("started system/discord" in l for l in lines), "\n".join(lines[:40]))
    c.true("discord: no Discord: a sweep, said once", logs.count("Discord: no Discord client is running; trying again every 15 s")
           == 1, all_)
    heaps = [int(l.split()[2]) for l in lines if l.startswith("heapused system/discord ")]
    costs = [l.split() for l in lines if l.startswith("cost system/discord ")]
    c.true("discord: its heap and its frames measured", len(heaps) == 2 and len(costs) == 2, "\n".join(lines[-20:]))
    if len(heaps) == 2 and len(costs) == 2:
        print("system/discord idle (no Discord): heap %d KB after the first sweep, %d KB after the second; a frame with "
              "nothing due: last %d ns, average %d ns of CPU (cost lines: %s | %s)"
              % (heaps[0] >> 10, heaps[1] >> 10, int(costs[1][2]), int(costs[1][3]), " ".join(costs[0][2:]),
                 " ".join(costs[1][2:])))
        # (the whole frame step with it, against the same step in a game with no mod at all)
        bare = drive(exe, ["user %s" % (tmp / "user-bare"), "start", "timeframes 20000"], timeout=120)
        with_ = [int(l.split()[2]) for l in lines if l.startswith("timeframes ")]
        without = [int(l.split()[2]) for l in bare if l.startswith("timeframes ")]
        if with_ and without:
            print("system/discord idle: a frame step with it %.0f ns, with no mod %.0f ns (20,000 frames each, the "
                  "harness's host)" % (with_[0] / 20000, without[0] / 20000))
        c.true("discord: idle, its heap stays under 1 MB and does not grow across sweeps",
               heaps[0] < (1 << 20) and heaps[1] < heaps[0] + (64 << 10), str(heaps))
        c.true("discord: idle, a frame with nothing due costs under 20 us of its CPU on average", int(costs[1][3]) < 20000,
               " ".join(costs[1]))

    # a player's old lines (longshot_options.ini): discord_text= its setting text takes once (legacyOption), the store
    # winning after; discord_status= is no setting of its now but its switch's legacySwitch, which the table hands to
    # host/mods.c with the mod (tests/test_mods_list.py carries it over), so the mod has no setting "enabled"
    ini = tmp / "longshot_options.ini"
    ini.write_text("game_frame_rate_cap=2\ndiscord_status=0\ndiscord_text={map}\n", encoding="utf-8")
    legacy = ["user %s" % (tmp / "user"), "systrust discord %s 3 discord_status" % tree_hash(folder)] + boot[2:]
    sock = short_dir()
    try:
        lines = drive(exe, ["optionsfile %s" % ini] + legacy + sweep + ["setting system/discord 0", "setting system/discord 1",
                                                                         "setting system/discord 4", "flush"],
                      timeout=120, env={"XDG_RUNTIME_DIR": sock})
        ini.write_text("discord_status=1\ndiscord_text={rupees}\n", encoding="utf-8")   # (changed since: not read again)
        again = drive(exe, ["optionsfile %s" % ini] + boot + ["frames 2", "setting system/discord 0"], timeout=60,
                      env={"XDG_RUNTIME_DIR": sock})
    finally:
        shutil.rmtree(sock, ignore_errors=True)
    sets = [l for l in lines if l.startswith("setting ")]
    c.true("discord: its legacySwitch is told to mods.c with the mod (host/modapi/system_mods.h's legacy_switch)",
           "sysadd system/discord 1 0 discord_status" in lines, "\n".join(lines[:20]))
    c.true("discord: discord_text= carried over as its text", len(sets) > 0 and " text " in sets[0] and
           sets[0].endswith("{map}"), "\n".join(sets))
    c.true("discord: a line not there (discord_image=) leaves its default", len(sets) > 1 and sets[1].endswith("longshot"),
           "\n".join(sets))
    c.true("discord: Let mods set my Discord status stays off (its default; the discord.status permission's switch), and no "
           "setting enabled", not any(" modsMaySet " in l and l.endswith(" true") for l in sets) and
           not any(" enabled " in l for l in sets), "\n".join(sets))
    sets = [l for l in again if l.startswith("setting ")]
    c.true("discord: carried over once: what was stored then wins over the line at the next start",
           len(sets) == 1 and sets[0].endswith("{map}"), "\n".join(again[-10:]))


# ---- the unsafe tier: longshot/memory, longshot/romfs, longshot/hooks (host/modapi/memory.c, hooks.c) ----

MEMORY = r"""
import memory from "longshot/memory";
import { MemoryError, LimitError, ArgumentError } from "longshot";
import { update } from "longshot/game";
import log from "longshot/log";
const t = (name, f) => { try { log.info(name + " = " + f()); } catch (e) {
  log.info(name + " ! " + e.name + (e instanceof MemoryError ? " " + e.reason + " " + e.address : "")); } };
const hex = (b) => Array.from(new Uint8Array(b), (x) => x.toString(16).padStart(2, "0")).join("");
t("read", () => hex(memory.read(0x84000000, 4)));
t("frozen", () => { const b = memory.read(0x84000000, 4); return Object.isFrozen(b) + " " + (b instanceof ArrayBuffer); });
t("copy", () => { const b = memory.read(0x84000000, 4); new Uint8Array(b)[0] = 9; return hex(memory.read(0x84000000, 1)); });
t("across", () => memory.read(0x840000fe, 4));
t("unmapped", () => memory.read(0x90000000, 1));
t("system", () => memory.read(0x01000000, 1));
t("code read", () => hex(memory.read(0x80000000, 2)));
t("long", () => memory.read(0x84000000, 65537));
t("negative", () => memory.read(-1, 1));
t("code write", () => memory.write(0x80000000, new Uint8Array([1])));
t("ro write", () => memory.write(0x82000000, new Uint8Array([1])));
t("regions", () => memory.regions().map((r) => r.kind + ":" + r.start.toString(16) + ":" + r.writable).join(","));
t("write", () => memory.write(0x84000000, new Uint8Array([0xaa, 0xbb])) ?? "queued");
t("write buffer", () => memory.write(0x84000002, new Uint8Array([0xcc]).buffer) ?? "queued");
t("before", () => hex(memory.read(0x84000000, 4)));
t("not bytes", () => memory.write(0x84000000, [1, 2]));
let n = 0;
update.on(() => {
  if (n++ === 1) { t("after", () => hex(memory.read(0x84000000, 4)));
    let k = 0; try { for (; k < 70; k++) memory.write(0x84000010, new Uint8Array([k])); } catch (e) { log.info("limit " + k + " " + e.name); } }
});
"""

ROMFS = r"""
import romfs from "longshot/romfs";
import log from "longshot/log";
const t = (name, f) => { try { log.info(name + " = " + f()); } catch (e) { log.info(name + " ! " + e.name); } };
const text = (b) => String.fromCharCode(...new Uint8Array(b));
t("whole", () => text(romfs.read("UI/a.txt")));
t("part", () => text(romfs.read("UI/a.txt", { offset: 2, length: 3 })));
t("past", () => romfs.read("UI/a.txt", { offset: 99 }).byteLength);
t("size", () => romfs.size("UI/a.txt"));
t("none", () => romfs.size("UI/b.txt"));
t("missing", () => romfs.read("UI/b.txt"));
t("dotdot", () => romfs.read("../secret"));
t("abs", () => romfs.read("/etc/passwd"));
t("big", () => romfs.read("UI/a.txt", { length: 4194305 }));
"""

HOOKS = r"""
import hooks from "longshot/hooks";
import log from "longshot/log";
const t = (name, f) => { try { log.info(name + " = " + f()); } catch (e) { log.info(name + " ! " + e.name); } };
t("sites", () => hooks.sites().map((s) => s.name + ":" + s.thread + ":" + s.shape + ":" + s.built).join(","));
hooks.listen("step", (a) => { log.info("step " + a.anim + " " + typeof a.count + " " + a.count + " " + Object.isFrozen(a)); });
hooks.listen("gate", (d) => { log.info("gate " + d.n + " " + Object.isSealed(d)); d.n = d.n + 1; d.speed = d.speed * 2; return true; });
t("twice", () => hooks.listen("step", () => {}));
t("unknown", () => hooks.listen("nope", () => {}));
t("rule listen", () => hooks.listen("scale", () => {}));
t("value", () => hooks.setValue("scale", 0.5) ?? "set");
t("value event", () => hooks.setValue("step", 1));
"""

SITES_LIST = ("# mod_sites.txt 1: test\n"
              "local/hooks\tfnv1a64:0000000000000001\tstep\t3\tworker\tevent\tentry\t0\t-\tx0:ptr:anim,x1:u64:count\t\n"
              "local/hooks\tfnv1a64:0000000000000001\tgate\t4\tserial\tfilter\tentry\t1\t-\tw2:u32:n,s0:f32:speed\t\n"
              "local/hooks\tfnv1a64:0000000000000001\tscale\t5\tworker\tdata\tafter\t0\tscale_f32\ts1:f32:out\t\n"
              "local/other\tfnv1a64:0000000000000002\twhere\t-\tserial\tevent\tentry\t0\t-\t-\twhere: not found in this "
              "game's code\n"
              "local/left\tfnv1a64:0000000000000003\t*\t-\t-\t-\t-\t-\t-\t-\tnot accepted yet: the Mods tab asks first\n"
              "local/bad\tfnv1a64:0000000000000004\tx\t3\tworker\tfilter\tentry\t0\t-\t-\t\n")


def check_unsafe(exe, tmp, c):
    parts = ["part 0x80000000 0x1000 code", "part 0x82000000 0x1000 readOnly", "part 0x84000000 0x100 data",
             "part 0x01000000 0x100 system", "poke 0x84000000 01020304", "poke 0x80000000 fd7b"]
    lines = run_direct(exe, tmp, "mem", MEMORY, before=parts, grant=("state.read", "memory.read", "memory.write"), imports=False,
                       after=["frames 2", "peek 0x84000000 4", "peek 0x84000010 1", "stopall"])
    got = mod_lines(lines, "local/mem")
    c.eq("memory: reads, refusals and writes", got[:17], [
        "read = 01020304", "frozen = true true", "copy = 01", "across ! MemoryError unmapped 0x840000fe",
        "unmapped ! MemoryError unmapped 0x90000000", "system ! MemoryError system 0x1000000", "code read = fd7b",
        "long ! ArgumentError", "negative ! ArgumentError", "code write ! MemoryError code 0x80000000",
        "ro write ! MemoryError readOnly 0x82000000",
        "regions = code:80000000:false,readOnly:82000000:false,data:84000000:true",
        "write = queued", "write buffer = queued", "before = 01020304", "not bytes ! ArgumentError",
        "after = aabbcc04"])
    c.true("memory: 64 writes a frame, then LimitError", "limit 64 LimitError" in got, "\n".join(got))
    c.true("memory: the frame's writes made after update", "peek aabbcc04" in lines, "\n".join(lines))
    c.true("memory: the last of a frame's writes to one byte wins", "peek 3f" in lines, "\n".join(lines))
    c.true("memory: the first write logged at info", any("changed the game's memory: 2 bytes at 0x84000000" in l
                                                         for l in lines if l.startswith("LOG 2 ")), "\n".join(lines))
    c.true("memory: nothing left on the heap", "freed local/mem 0" in lines, "\n".join(lines))
    lines = run_direct(exe, tmp, "nomem", 'import memory from "longshot/memory";\ntry { memory.read(0x84000000, 1); } '
                       'catch (e) { log.info(e.name); }\n', before=parts)
    c.eq("memory: without memory.read, PermissionError", mod_lines(lines, "local/nomem"), ["PermissionError"])

    rom = tmp / "romfs"
    (rom / "UI").mkdir(parents=True)
    (rom / "UI" / "a.txt").write_bytes(b"abcdefg")
    (tmp / "secret").write_bytes(b"no")
    lines = run_direct(exe, tmp, "rom", ROMFS, before=["romfs %s" % rom], grant=("state.read", "romfs.read"), imports=False)
    c.eq("romfs: whole, parts, size, refusals", mod_lines(lines, "local/rom"), [
        "whole = abcdefg", "part = cde", "past = 0", "size = 7", "none = null", "missing ! UnknownNameError",
        "dotdot ! ArgumentError", "abs ! ArgumentError", "big ! LimitError"])

    site_list = tmp / "mod_sites.txt"
    site_list.write_text(SITES_LIST, encoding="utf-8", newline="\n")
    lines = run_direct(exe, tmp, "hooks", HOOKS, before=["sites %s" % site_list], grant=("state.read", "hooks.unsafe"), imports=False,
                       after=["slot 3", "slot 4", "slot 5",
                              "visit 3 worker 0x85000000 18446744073709551615",
                              "visit 4 serial 7 0x3f800000", "visit 4 worker 1 0x3f800000", "frames 1",
                              "built local/hooks fnv1a64:0000000000000001", "built local/hooks fnv1a64:00000000000000ff",
                              "built local/other fnv1a64:0000000000000002", "built local/left fnv1a64:0000000000000003",
                              "built local/none fnv1a64:0000000000000009", "stopall", "slot 3", "slot 5"])
    c.true("hooks: the list read, the line breaking the worker rule left out", "sites 5" in lines, "\n".join(lines))
    c.eq("hooks: sites, listen, refusals, a data rule's value", mod_lines(lines, "local/hooks")[:6], [
        "sites = step:worker:event:true,gate:serial:filter:true,scale:worker:data:true", "twice ! ArgumentError",
        "unknown ! UnknownNameError", "rule listen ! ArgumentError", "value = set", "value event ! ArgumentError"])
    c.true("hooks: a listened site's slot on, a data rule's value set",
           lines.count("slot 1 0") == 2 and "slot 0 1056964608" in lines, "\n".join(lines))
    c.true("hooks: a worker visit answers 0 and writes nothing", "visit 0 0 2231369728 18446744073709551615" in lines,
           "\n".join(lines))
    c.true("hooks: a serial filter runs at once, its draft written back, its answer the site's",
           "visit 1 1 8 1073741824" in lines and "gate 7 true" in mod_lines(lines, "local/hooks"), "\n".join(lines))
    c.true("hooks: a serial site reached off the main thread is recorded, not run there", "visit 0 0 1 1065353216" in lines,
           "\n".join(lines))
    c.true("hooks: the worker visit told at the next frame, frozen, 64-bit as BigInt",
           "step 2231369728 bigint 18446744073709551615 true" in mod_lines(lines, "local/hooks"), "\n".join(lines))
    c.true("hooks: built, waits, not available, left out",
           "built 1" in lines and any(l.startswith("built 0 waits for a build: the game is not built with its new") for l in lines)
           and "built 0 not available for your game version: where: not found in this game's code" in lines
           and any(l.startswith("built 0 waits for a build: the last build left its sites out") for l in lines)
           and any(l.startswith("built 0 waits for a build: the game is not built with its sites") for l in lines),
           "\n".join(lines))
    c.true("hooks: the mod's stop turns its slots off and its values to 0", lines[-2:] == ["slot 0 0", "slot 0 0"],
           "\n".join(lines))

    # a mod host/mods.c holds back (its sites not what the game was built with), before the loader lists it: not loaded,
    # the tab says why, and it is Unsafe by its permission
    mods, cache = tmp / "mods", tmp / "cache"
    write_mod(mods / "local" / "held", 'log.info("ran");\n', {"id": "local/held", "permissions": ["hooks.unsafe"]})
    lines = drive(exe, ["found %s local/held 0" % (mods / "local" / "held"),
                        "hold local/held waits for a build: the game is not built with its sites yet",
                        'listed local/held 1 - ["hooks.unsafe"]', "resolve %s" % cache, "start", "frames 1",
                        "loads local/held", "tab local/held"])
    c.true("hooks: a held mod does not load", "loads 0" in lines and not mod_lines(lines, "local/held"), "\n".join(lines))
    tab = next((l for l in lines if l.startswith("tab ")), "")
    c.true("hooks: the tab says Unsafe, and why it is held",
           tab.startswith("tab Unsafe: full access to the running game, only for mods you trust. ") and
           tab.endswith("Not loaded: waits for a build: the game is not built with its sites yet."), tab)


# ---- longshot/audio: a mod's own sounds (host/modapi/audio.c over audio_mix.c; its decoding thread real) ----

AUDIO = r"""
import audio from "longshot/audio";
import { StaleHandleError } from "longshot";
const s = audio.load("sounds/ping.wav");
const missing = audio.load("sounds/none.ogg");
const r = ["load " + s.state() + " " + s.duration() + " " + Object.isFrozen(s)];
for (const p of ["../x.wav", "/x.wav", "x.mp3", "a//b.wav", "a\\b.wav", "sounds/./x.ogg", ""]) {
  try { audio.load(p); r.push("took " + p); } catch (e) { r.push(e.name); }
}
log.info(r.join(" "));
let v = null, placed = null, n = 0;
const what = (f) => { try { return String(f()); } catch (e) { return e.name; } };
game.update.on(() => {
  n++;
  if (n === 1) {
    log.info("ready " + s.state() + " " + (s.duration() > 0.11 && s.duration() < 0.13) + " " + missing.state() + " "
      + missing.failure().includes("none.ogg"));
    v = s.play();
    log.info("voice " + v.playing() + " " + what(() => s.play({ volume: 3 })) + " " + what(() => s.play({ nope: 1 }))
      + " " + what(() => missing.play().playing()));
  } else if (n === 2) {
    log.info("pan " + v.setPan(-1));
  } else if (n === 3) {
    v.stop();
    log.info("stopped " + v.playing() + " " + v.setVolume(1) + " " + what(() => v.stop()));
    placed = s.playAt({ x: 5, y: 0, z: 0 }, { near: 1, far: 50, loop: true });
  } else if (n === 4) {
    s.release();
    log.info("released " + what(() => s.state()) + " " + what(() => s.play()) + " " + placed.playing() + " "
      + what(() => s.release()) + " " + (StaleHandleError.name));
  }
});
"""


def check_audio(exe, tmp, c):
    mid = "local/audio"
    root = write_mod(tmp / "audio", AUDIO)
    (root / "sounds").mkdir()
    shutil.copy(ROOT / "assets/modding/examples/sound-cues/sounds/ping.wav", root / "sounds" / "ping.wav")
    lines = drive(exe, ["grant state.read audio", "camera 0 0 0 0 0 -10 50", "run %s %s main.js" % (mid, root), "audiowait",
                        "frames 1", "audiomix 240", "frames 1", "audiomix 240", "audiomix 240", "frames 1", "audiomix 240",
                        "audiomix 240", "audiousage " + mid, "frames 1", "audiomix 240", "audiousage " + mid, "stopall",
                        "audiousage " + mid])
    said = mod_lines(lines, mid)
    c.eq("audio: a Sound at once, loading (no duration yet), frozen; a path outside the folder or not .wav/.ogg refused",
         said[0] if said else None, "load loading null true " + " ".join(["ArgumentError"] * 7))
    c.eq("audio: decoded on its thread by the next frame, a missing file failed with why; a voice; options checked",
         said[1:3], ["ready ready true failed true", "voice true ArgumentError ArgumentError false"])
    mixes = [l for l in lines if l.startswith("audiomix ")]
    peaks = [tuple(int(x) for x in l.split()[1:]) for l in mixes]
    c.true("audio: the voice is heard on both sides, in the middle", len(peaks) == 6 and peaks[0][0] > 8000
           and abs(peaks[0][0] - peaks[0][1]) < 200, "\n".join(mixes))
    c.true("audio: setPan(-1) moves it to the left (after a frame's ramp)", len(peaks) == 6 and peaks[2][0] > 8000
           and peaks[2][1] == 0, "\n".join(mixes))
    c.eq("audio: setPan answered true; stop ends it and its setters answer false", said[3:5],
         ["pan true", "stopped false false null"])
    c.true("audio: a placed sound 5 m to the right of the view is heard on the right only, quieter (near / distance)",
           len(peaks) == 6 and peaks[4][0] == 0 and 1000 < peaks[4][1] < peaks[0][1] * 0.3, "\n".join(mixes))
    usage = [l for l in lines if l.startswith("audiousage")]
    c.eq("audio: what the mod holds: two sounds (one failed), the placed voice, the ping's bytes; then the ping released",
         usage, ["audiousage 2 1 %d" % (2 * 2646), "audiousage 1 0 0", "audiousage none"])
    c.eq("audio: a released Sound is stale (its release again is not), and its voices end with it",
         said[5:6], ["released StaleHandleError StaleHandleError false null StaleHandleError"])
    c.true("audio: nothing heard once it is released", len(peaks) == 6 and peaks[5] == (0, 0), "\n".join(mixes))

    # without the audio permission: load refused, nothing decoded or mixed
    lines = run_direct(exe, tmp / "noperm", "audio2",
                       'import audio from "longshot/audio";\n'
                       'try { audio.load("a.wav"); log.info("took"); } catch (e) { log.info(e.name); }\n',
                       grant=("state.read",), after=["frames 1", "audiousage local/audio2"])
    c.eq("audio: load() without the permission", mod_lines(lines, "local/audio2"), ["PermissionError"])
    c.true("audio: no permission, no audio of the mod's", "audiousage none" in lines, "\n".join(lines))

CONTENT_READ = r"""
import { read, item } from "longshot/content";
import log from "longshot/log";
const t = async (name, f) => {
  try { log.info(name + " = " + JSON.stringify(await f())); } catch (e) { log.info(name + " ! " + e.name); }
};
t("row", () => read.row("ActorInfo", "Enemy_Octorok"));
t("norow", () => read.row("ActorInfo", "Nope"));
t("notable", () => read.row("Nope", "x"));
t("badtable", () => read.row("../x", "x"));
t("text", () => read.text("ActorMsg/Enemy.msbt", "Enemy_Octorok_Caption"));
t("fr", () => read.text("ActorMsg/Enemy.msbt", "Enemy_Octorok_Name", { language: "fr" }));
t("nofile", () => read.text("ActorMsg/Nope.msbt", "x"));
t("badfile", () => read.text("../Enemy.msbt", "x"));
t("name", () => read.actorName("Npc_Mido"));
t("noname", () => read.actorName("Obj_Pot"));
t("lang", () => read.actorName("Npc_Mido", { language: "xx" }));
t("placed", () => read.placements("KokiriForest_Child", { param: "Drop__DropActor" }));
t("nomap", () => read.placements("Nowhere_Child"));
t("badmap", () => read.placements("../x"));
t("declare", () => item({ id: "A", from: "Obj_B" }));
"""


def check_log_lines_whole(exe, tmp, c):
    """Each log line comes out whole while another thread logs (content_read.c's reader, audio.c's decoder): a line cut
    by another's is lost to mod_lines, as check_content_read's "badtable" once was"""
    n = 3000
    lines = drive(exe, ["logstorm %d" % n])
    want = {"LOG 1 storm %s %d" % (w, i) for w in "ab" for i in range(n)}
    got = [l for l in lines if "storm" in l]
    c.true("log: every line of two threads logging at once whole, none cut by the other's",
           "logstorm done 1" in lines and len(got) == 2 * n + 1 and want <= set(got),
           "%d of %d whole; cut: %r" % (len(want & set(got)), 2 * n, [l for l in got if l not in want][:5]))


def zs_maker(rom, work):
    """content.read's files as the game keeps them: zstd frames made by the zstd command, with a dictionary of the RomFS's
    own (Pack/ZsDic.pack.zs, trained here on made-up words) where asked; without the command, frames of raw blocks (made
    here, no dictionary). Returns (make(data, dictionary=False) -> bytes, whether the zstd command made them)"""
    import random
    sys.path.insert(0, str(Path(__file__).resolve().parent))
    import test_mods_archives as arch
    zstd = shutil.which("zstd")
    if not zstd:
        print("note: no zstd command on the PATH: content.read's files are frames of raw blocks, none with a dictionary")
        return (lambda data, dictionary=False: arch.raw_frame(data)), False
    rnd = random.Random(5)
    words = ["".join(rnd.choice("abcdefghijklmnop") for _ in range(rnd.randint(3, 9))) for _ in range(80)]
    samples = work / "zs_samples"
    samples.mkdir(parents=True, exist_ok=True)
    for i in range(300):
        (samples / ("%d.txt" % i)).write_text(" ".join(rnd.choice(words) for _ in range(rnd.randint(40, 200))))
    subprocess.run([zstd, "-q", "-f", "--train", *sorted(str(f) for f in samples.iterdir()), "--maxdict=4096", "-o",
                    str(work / "zs_dict")], check=True)
    (rom / "Pack").mkdir(parents=True, exist_ok=True)
    (rom / "Pack" / "ZsDic.pack.zs").write_bytes(arch.raw_frame(arch.sarc({"zs.zsdic": (work / "zs_dict").read_bytes()})))

    def make(data, dictionary=False):
        (work / "zs_in").write_bytes(data)
        subprocess.run([zstd, "-q", "-f", "-3", *(["-D", str(work / "zs_dict")] if dictionary else []), str(work / "zs_in"),
                        "-o", str(work / "zs_out")], check=True)
        return (work / "zs_out").read_bytes()
    return make, True


def said_values(lines, mod_id):
    """a content.read mod's lines "name = <JSON>" or "name ! <error>": {name: value, or "! <error>"}"""
    out = {}
    for l in mod_lines(lines, mod_id):
        if " = " in l:
            k, v = l.split(" = ", 1)
            try:
                out[k] = json.loads(v)
            except ValueError:   # (a line cut at the log's length: a long answer)
                out[k] = "a value of %d bytes or more, cut" % len(v)
        elif " ! " in l:
            k, v = l.split(" ! ", 1)
            out[k] = "! " + v
    return out


def placements_calls(calls):
    """CONTENT_READ's t() of read.placements for each (name, map, options) of calls"""
    return "".join("t(%s, () => read.placements(%s%s));\n" % (json.dumps(n), json.dumps(m), ", " + json.dumps(o) if o else "")
                   for n, m, o in calls)


def placements_script(calls, more=""):
    """a mod reading each (name, map, options) of calls with read.placements (and more), saying each answer"""
    return ('import { read } from "longshot/content";\nimport log from "longshot/log";\n'
            'const t = async (name, f) => {\n  try { log.info(name + " = " + JSON.stringify(await f())); } '
            'catch (e) { log.info(name + " ! " + e.name); }\n};\n' + more + placements_calls(calls))


def a_map(mc, actors):
    """a map file's BYML: {"Actors": [...]} of (actor, hash, position or None, Dynamic or None)"""
    out = []
    for actor, h, pos, dyn in actors:
        a = {"Gyaml": actor, "Hash": mc.mp.U64(h)}
        if pos is not None:
            a["Translate"] = [mc.mp.F(float(x)) for x in pos]
        if dyn is not None:
            a["Dynamic"] = dyn
        out.append(a)
    return mc.mp.byml({"Actors": out})


def placed(actor, h, layer, file, pos=(0, 0, 0), params=None, name=None):
    p = {"id": "%016x" % h, "actor": actor, "layer": layer, "file": file}
    if name is not None:
        p["name"] = name
    p.update({"position": list(pos), "params": params or {}})
    return p


def check_content_read(exe, tmp, c):
    """longshot/content's read (host/modapi/content_read.c) in the real runtime: a mod's entry imports longshot/content,
    its reads answered by the reader thread at a later frame from the RomFS's files, through the RomFS's layers
    (host/romfs_layers.c) and host/zs.c, from zstd frames (a dictionary's too); the refusals at the call. A map's
    placements: its files found among the game's Banc/ folders and the mods' layers (a folder only a mod has, a folder past
    the first 64, beside files), one a layer serves over the game's; a map whose file is broken, or whose placements pass
    the cap, is refused whole (none of it delivered); a map's placements delivered in parts the reader waits on the mods to
    take; a game folder whose path is long; a Banc/ folder that cannot be listed"""
    sys.path.insert(0, str(Path(__file__).resolve().parent))   # (python -I leaves the check's own folder off the path)
    import test_mod_content as mc
    rom = tmp / "romfs"
    (rom / "RSDB").mkdir(parents=True)
    (rom / "Mals").mkdir()
    zs, real = zs_maker(rom, tmp)
    rows = [{"__RowId": "Enemy_Octorok", "Life": mc.mp.I(4)}, {"__RowId": "Obj_Pot", "Life": mc.mp.I(1)}]
    (rom / "RSDB" / "ActorInfo.Product.1.rstbl.byml.zs").write_bytes(zs(mc.mp.byml(rows), dictionary=True))
    en = {"ActorMsg/Enemy.msbt": mc.msbt([("Enemy_Octorok_Name", "Octorok"), ("Enemy_Octorok_Caption", "Spits rocks")]),
          "ActorMsg/Npc.msbt": mc.msbt([("Npc_Mido_Name", "Mido")])}
    fr = {"ActorMsg/Enemy.msbt": mc.msbt([("Enemy_Octorok_Name", "Octorok rouge")])}
    (rom / "Mals" / "USen.Product.1.sarc.zs").write_bytes(zs(mc.arch.sarc(en), dictionary=True))
    (rom / "Mals" / "EUfr.Product.1.sarc.zs").write_bytes(zs(mc.arch.sarc(fr)))
    banc = rom / "Banc"
    (banc / "KokiriForest").mkdir(parents=True)
    kf = "Banc/KokiriForest/KokiriForest_Child_"
    (banc / "KokiriForest" / "KokiriForest_Child_Dynamic.bcett.byml.zs").write_bytes(zs(mc.mp.byml({"Actors": [
        {"Gyaml": "Obj_TreasureBox", "Hash": mc.mp.U64(0x00a1b2c3d4e5f607), "Translate": [mc.mp.F(1.0), mc.mp.F(2.0), mc.mp.F(3.0)],
         "Dynamic": {"Drop__DropActor": "Item_Bomb"}, "Name": "Chest_01"},
        {"Gyaml": "Obj_Pot", "Hash": mc.mp.U64(9), "Translate": [mc.mp.F(0.0), mc.mp.F(0.0), mc.mp.F(0.0)]}]}), dictionary=True))
    # (a mod's layer: the Static file of a game map, which the game's folder lacks, and a map of a folder only it has)
    mod = tmp / "mod" / "romfs" / "Banc"
    (mod / "KokiriForest").mkdir(parents=True)
    (mod / "ModLand").mkdir()
    (mod / "KokiriForest" / "KokiriForest_Child_Static.bcett.byml.zs").write_bytes(zs(a_map(mc, [("Obj_Rock", 0x77, (4, 5, 6), None)])))
    (mod / "ModLand" / "ModLand_Child_Dynamic.bcett.byml.zs").write_bytes(zs(a_map(mc, [("Obj_ModThing", 0x5, None, None)])))
    layers = ["layer Banc/KokiriForest/KokiriForest_Child_Static.bcett.byml.zs %s 1"
              % (mod / "KokiriForest" / "KokiriForest_Child_Static.bcett.byml.zs"),
              "layer Banc/ModLand %s 1 dir" % (mod / "ModLand"),
              "layer Banc/ModLand/ModLand_Child_Dynamic.bcett.byml.zs %s 1" % (mod / "ModLand" / "ModLand_Child_Dynamic.bcett.byml.zs")]
    # (a map whose Dynamic is good and whose Static is no zstd frame; one whose placements pass the cap, 6000 bytes here)
    (banc / "Broken").mkdir()
    (banc / "Broken" / "Broken_Child_Dynamic.bcett.byml.zs").write_bytes(zs(a_map(mc, [("Obj_Good", 0x1, None, None)])))
    (banc / "Broken" / "Broken_Child_Static.bcett.byml.zs").write_bytes(b"not a zstd frame at all" * 4)
    (banc / "Big").mkdir()
    (banc / "Big" / "Big_Child_Dynamic.bcett.byml.zs").write_bytes(zs(a_map(mc, [
        ("Obj_Many_%02d" % i, 0x1000 + i, (i, i, i), {"Drop__DropActor": "Item_Arrow_%02d" % i}) for i in range(80)])))
    after = ["frames 1", "readframes", "frames 2"]
    script = CONTENT_READ + placements_calls([
        ("layered", "KokiriForest_Child", {"actor": "Obj_Rock"}), ("modmap", "ModLand_Child", None),
        ("broken", "Broken_Child", None), ("big", "Big_Child", None)])
    lines = run_direct(exe, tmp, "cread", script, before=["romfs %s" % rom] + layers, grant=("content.read",), imports=False,
                       after=after)
    said = said_values(lines, "local/cread")
    c.eq("content.read: rows, texts and names read (zstd frames%s), the refusals at the call" % (
         ", with the RomFS's dictionary" if real else " of raw blocks"),
         {k: said.get(k) for k in ("row", "norow", "notable", "badtable", "text", "fr", "nofile", "badfile", "name", "noname",
                                   "lang", "declare", "nomap", "badmap")}, {
        "row": {"Life": 4, "__RowId": "Enemy_Octorok"}, "norow": None, "notable": "! UnknownNameError",
        "badtable": "! ArgumentError", "text": "Spits rocks", "fr": "Octorok rouge", "nofile": None,
        "badfile": "! ArgumentError", "name": "Mido", "noname": None, "lang": "! ArgumentError", "declare": "! ContextError",
        "nomap": None, "badmap": "! ArgumentError"})
    c.eq("content.read: a map's placements with a parameter, from a zstd frame", said.get("placed"), [
        placed("Obj_TreasureBox", 0x00a1b2c3d4e5f607, "dynamic", kf + "Dynamic.bcett.byml.zs", (1, 2, 3),
               {"Drop__DropActor": "Item_Bomb"}, "Chest_01")])
    c.eq("content.read: a map's file only a mod's layer serves, beside the game's", said.get("layered"), [
        placed("Obj_Rock", 0x77, "static", kf + "Static.bcett.byml.zs", (4, 5, 6))])
    c.eq("content.read: a map in a Banc/ folder only a mod's layer has", said.get("modmap"), [
        placed("Obj_ModThing", 0x5, "dynamic", "Banc/ModLand/ModLand_Child_Dynamic.bcett.byml.zs")])
    c.eq("content.read: a map whose Static file is broken is refused whole, none of its Dynamic given",
         said.get("broken"), "! HostError")
    c.eq("content.read: a map whose placements pass the cap is refused whole (LimitError), none of it given",
         said.get("big"), "! LimitError")
    c.true("content.read: each file read once and said", sum("content.read: RSDB/ActorInfo" in l for l in lines) == 1
           and sum("content.read: Mals/USen" in l for l in lines) == 1, "\n".join(lines))
    lines = run_direct(exe, tmp, "cnoread", CONTENT_READ, before=["romfs %s" % rom], grant=("state.read",), imports=False,
                       after=after)
    said = mod_lines(lines, "local/cnoread")
    c.true("content.read: without the permission, PermissionError", "row ! PermissionError" in said
           and "declare ! ContextError" in said, "\n".join(said))

    # a hundred Banc/ folders and seventy files beside them: a map in the last folder
    far = tmp / "far"
    for i in range(100):
        (far / "Banc" / ("Area%03d" % i)).mkdir(parents=True)
    for i in range(70):
        (far / "Banc" / ("note%02d.txt" % i)).write_bytes(b"x")
    (far / "Banc" / "Area099" / "Far_Child_Dynamic.bcett.byml.zs").write_bytes(zs(a_map(mc, [("Obj_Far", 0x99, (7, 8, 9), None)])))
    lines = run_direct(exe, tmp, "cfar", placements_script([("far", "Far_Child", None)]), before=["romfs %s" % far],
                       grant=("content.read",), imports=False, after=after)
    c.eq("content.read: a map in the last of a hundred Banc/ folders, files beside them",
         said_values(lines, "local/cfar").get("far"), [placed("Obj_Far", 0x99, "dynamic", "Banc/Area099/Far_Child_Dynamic.bcett.byml.zs", (7, 8, 9))])

    # a map's placements in parts (256 bytes here) that wait for the frames to take them (512 bytes at most not taken)
    many = tmp / "many"
    (many / "Banc" / "Many").mkdir(parents=True)
    want = [("Obj_Many_%02d" % i, 0x2000 + i, (i, -i, 0.5), {"Drop__DropActor": "Item_Arrow"}) for i in range(30)]
    (many / "Banc" / "Many" / "Many_Child_Dynamic.bcett.byml.zs").write_bytes(zs(a_map(mc, want)))
    lines = run_direct(exe, tmp, "cmany", 'import { read } from "longshot/content";\nimport log from "longshot/log";\n'
                       '// (a setter at an index a later part fills: never run by the answer\'s making)\n'
                       'try { Object.defineProperty(Array.prototype, 20, { set(v) { log.info("setter ran"); } }); }\n'
                       'catch (e) { log.info("setter " + e.name); }\n'
                       'read.placements("Many_Child").then((r) => { log.info("many " + r.length);\n'
                       '  for (const p of r) log.info("placed " + JSON.stringify(p)); });\n', before=["romfs %s" % many],
                       grant=("content.read",), imports=False, after=["frames 1", "readwait", "readframes", "frames 2"])
    said = mod_lines(lines, "local/cmany")
    c.eq("content.read: a map's placements delivered in parts, all of them, in order",
         ([l for l in said if l.startswith("many ")], [json.loads(l[7:]) for l in said if l.startswith("placed ")]),
         (["many 30"], [placed(a, h, "dynamic", "Banc/Many/Many_Child_Dynamic.bcett.byml.zs", pos, d) for a, h, pos, d in want]))
    c.true("content.read: a setter a mod puts on Array.prototype is not run as the parts are joined (the prototype is "
           "frozen, and each member is defined, not set)", "setter ran" not in said, "\n".join(said))
    c.true("content.read: its reader waits for the frames to take its parts (no frame: not done)", "readidle 0" in lines,
           "\n".join(l for l in lines if "read" in l))

    # a mod stopped while its map is delivered: the reader lets the map go at once (with no frame to take its parts, and no
    # mod running), and a later mod's read is answered
    (many / "Banc" / "Small").mkdir()
    (many / "Banc" / "Small" / "Small_Child_Dynamic.bcett.byml.zs").write_bytes(zs(a_map(mc, [("Obj_Small", 0x4, None, None)])))
    stop_root = write_mod(tmp / "cstop", 'import { read } from "longshot/content";\nread.placements("Many_Child");\n',
                          imports=False)
    after_root = write_mod(tmp / "cafter", placements_script([("small", "Small_Child", None)]), imports=False)
    lines = drive(exe, ["grant content.read", "romfs %s" % many, "run local/cstop %s main.js" % stop_root, "frames 1",
                        "stopall", "readwait", "run local/cafter %s main.js" % after_root, "frames 1", "readframes", "frames 2"])
    c.true("content.read: a mod stopped while its map is delivered: the reader lets it go (no frame, no mod running)",
           "readidle 1" in lines, "\n".join(l for l in lines if "read" in l))
    c.eq("content.read: after it, another mod's read is answered", said_values(lines, "local/cafter").get("small"),
         [placed("Obj_Small", 0x4, "dynamic", "Banc/Small/Small_Child_Dynamic.bcett.byml.zs")])

    # a game folder whose path is longer than 1100 bytes: its files read whole, not cut
    deep = tmp
    for k in "abcde":
        deep = deep / (k * 240)
    deep.mkdir(parents=True)
    (deep / "RSDB").mkdir()
    (deep / "RSDB" / "ActorInfo.Product.1.rstbl.byml.zs").write_bytes(zs(mc.mp.byml(rows)))
    (deep / "Banc" / "Deep").mkdir(parents=True)
    (deep / "Banc" / "Deep" / "Deep_Child_Dynamic.bcett.byml.zs").write_bytes(zs(a_map(mc, [("Obj_Deep", 0x3, None, None)])))
    lines = run_direct(exe, tmp, "cdeep", placements_script([("deep", "Deep_Child", None)],
                                                            't("row", () => read.row("ActorInfo", "Obj_Pot"));\n'),
                       before=["romfs %s" % deep], grant=("content.read",), imports=False, after=after)
    said = said_values(lines, "local/cdeep")
    c.eq("content.read: a game folder whose path is long (%d bytes): a table's row and a map read" % len(str(deep)),
         [said.get("row"), said.get("deep")], [{"Life": 1, "__RowId": "Obj_Pot"},
                                               [placed("Obj_Deep", 0x3, "dynamic", "Banc/Deep/Deep_Child_Dynamic.bcett.byml.zs")]])

    # a Banc/ folder that cannot be listed: refused (HostError), not a map the game lacks
    if os.geteuid() != 0:
        shut = tmp / "shut"
        (shut / "Banc" / "Shut").mkdir(parents=True)
        (shut / "Banc").chmod(0)
        try:
            lines = run_direct(exe, tmp, "cshut", placements_script([("shut", "Shut_Child", None)]), before=["romfs %s" % shut],
                               grant=("content.read",), imports=False, after=after)
        finally:
            (shut / "Banc").chmod(0o755)
        c.eq("content.read: a Banc/ folder that cannot be listed refuses the read (HostError)",
             said_values(lines, "local/cshut").get("shut"), "! HostError")


# ---- source maps: a fault's and a warning's frames named by the mod's .js.map (host/modapi/sourcemap.c) ----

B64 = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/"


def vlq(v):
    v = (-v << 1) | 1 if v < 0 else v << 1
    out = ""
    while True:
        d, v = v & 31, v >> 5
        out += B64[d | (32 if v else 0)]
        if not v:
            return out


def mappings(lines):
    """lines: per generated line, a list of (column, source, source line, source column), all 0-based"""
    prev = [0, 0, 0]
    text = []
    for segs in lines:
        col = 0
        parts = []
        for c, src, sl, sc in segs:
            parts.append(vlq(c - col) + vlq(src - prev[0]) + vlq(sl - prev[1]) + vlq(sc - prev[2]))
            col, prev = c, [src, sl, sc]
        text.append(",".join(parts))
    return ";".join(text)


MAPPED_MAIN = ('import game from "longshot/game";\n'
               'import log from "longshot/log";\n'
               'function boom() {\n'
               '  throw new TypeError("boom");\n'
               '}\n'
               'game.frame.on(() => { try { boom(); } catch (e) { log.warn(e); } boom(); });\n')
# generated line 4 is the source's line 10, line 6 its line 20 (a TypeScript file two folders up the build)
MAPPED_LINES = [[], [], [], [(0, 0, 9, 2)], [], [(0, 0, 19, 0)]]


def check_source_maps(exe, tmp, c):
    import base64
    smap = {"version": 3, "file": "main.js", "sources": ["src/main.ts"], "sourcesContent": ["x" * 5000],
            "names": [], "mappings": mappings(MAPPED_LINES)}
    # beside the module: main.js.map
    lines = run_direct(exe, tmp, "smap", MAPPED_MAIN, imports=False, files={"main.js.map": json.dumps(smap)},
                       after=["frames 1"])
    faults = [l for l in lines if "fault in" in l and "local/smap" in l]
    c.true("source maps: the fault's frame names the source first, then the built file",
           len(faults) == 1 and "at boom (src/main.ts:10:3 (main.js:4:" in faults[0], "\n".join(lines))
    warns = mod_lines(lines, "local/smap")
    c.true("source maps: a warning's stack names the sources too (the listener's frame on its own line)",
           len(warns) == 1 and "src/main.ts:10:3 (main.js:4:" in warns[0] and "src/main.ts:20:1 (main.js:6:" in warns[0],
           "\n".join(lines))
    # named by the module's comment, sources relative to the map's folder (maps/), sourceRoot taken
    other = dict(smap, sources=["main.ts"], sourceRoot="../src")
    lines = run_direct(exe, tmp, "smapurl", MAPPED_MAIN + "//# sourceMappingURL=maps/other.map\n", imports=False,
                       files={"maps/other.map": json.dumps(other)}, after=["frames 1"])
    faults = [l for l in lines if "fault in" in l and "local/smapurl" in l]
    c.true("source maps: a sourceMappingURL comment's map, its sources from its own folder",
           len(faults) == 1 and "(src/main.ts:10:3 (main.js:4:" in faults[0], "\n".join(lines))
    # a data: URL
    data = base64.b64encode(json.dumps(smap).encode()).decode()
    lines = run_direct(exe, tmp, "smapdata", MAPPED_MAIN + "//# sourceMappingURL=data:application/json;base64," + data + "\n",
                       imports=False, after=["frames 1"])
    faults = [l for l in lines if "fault in" in l and "local/smapdata" in l]
    c.true("source maps: a data: URL's map", len(faults) == 1 and "(src/main.ts:10:3 (main.js:4:" in faults[0],
           "\n".join(lines))
    # a bad map: one line, and the frames as they were
    lines = run_direct(exe, tmp, "smapbad", MAPPED_MAIN, imports=False, files={"main.js.map": '{"version": 3, "mappings": '},
                       after=["frames 2"])
    faults = [l for l in lines if "fault in" in l and "local/smapbad" in l]
    c.true("source maps: a bad map leaves the built file's frames", len(faults) == 2 and "at boom (/main.js:4:" in faults[0]
           and "src/" not in faults[0], "\n".join(lines))
    c.eq("source maps: a bad map is said once", sum("source map of main.js is left out" in l for l in lines), 1)
    # no map: nothing said, the frames as they were
    lines = run_direct(exe, tmp, "smapnone", MAPPED_MAIN, imports=False, after=["frames 1"])
    c.true("source maps: no map, nothing said", not any("source map" in l for l in lines) and
           any("at boom (/main.js:4:" in l for l in lines), "\n".join(lines))


# ---- TypeScript: the game compiles a mod's .ts itself (host/modapi/ts.c, host/ts), caches it, maps its frames ----

TS_UTIL = ('export enum Mood { Calm = 1, Angry = 4 }\n'
           'export namespace Fmt { export const sep: string = " / "; }\n'
           'export function pair<T extends number>(a: T, b: T): string { return `${a}${Fmt.sep}${b}`; }\n')
TS_MAIN = ('import log from "longshot/log";\n'
           'import game from "longshot/game";\n'
           'import { Mood, pair } from "./util.js";\n'
           'import type { Value } from "longshot";\n'
           'interface Box { n: number }\n'
           'const box: Box = { n: Mood.Angry };\n'
           'log.info(`ts ${pair(box.n, Mood.Calm)} ${typeof (null as Value)}`);\n'
           'function boom(x: number): never {\n'
           '  throw new TypeError("boom " + x);\n'
           '}\n'
           'game.frame.on(() => { boom(box.n); });\n')


def check_typescript(exe, tmp, c):
    if not TS_LIB.is_file():
        print("note: no %s (python -I scripts/longshot_ts.py build): only a game without the compiler is checked"
              % TS_LIB)
        root = tmp / "nots"
        (root / "src").mkdir(parents=True)
        (root / "mod.json").write_text(json.dumps({"id": "local/nots", "name": "T", "version": "1.0.0", "api": "0.1",
                                                   "runtime": "js", "entry": "src/main.ts", "permissions": []}))
        (root / "src/main.ts").write_text("const a: number = 1;\n", encoding="utf-8")
        lines = drive(exe, ["run local/nots %s src/main.ts" % root])
        c.true("typescript: a game built without the compiler says so", any(
            l.startswith("run failed") and "built without its TypeScript compiler" in l for l in lines), "\n".join(lines))
        return
    cache = tmp / "game" / "modcache"
    cache.mkdir(parents=True)

    def mod(name, files, entry="src/main.ts"):
        root = tmp / name
        for rel, text in files.items():
            (root / rel).parent.mkdir(parents=True, exist_ok=True)
            (root / rel).write_text(text, encoding="utf-8")
        (root / "mod.json").write_text(json.dumps({"id": "local/" + name, "name": "T", "version": "1.0.0", "api": "0.1",
                                                   "runtime": "js", "entry": entry, "permissions": ["state.read"]}))
        return root

    root = mod("tsok", {"src/main.ts": TS_MAIN, "src/util.ts": TS_UTIL})
    cmds = ["modcache %s/" % cache, "grant state.read", "run local/tsok %s src/main.ts" % root, "frames 1"]
    lines = drive(exe, cmds)
    said = mod_lines(lines, "local/tsok")
    c.true("typescript: src/main.ts runs, its import of ./util.js is util.ts (an enum and a namespace compiled)",
           "run ok" in lines and "ts 4 / 1 object" in said, "\n".join(lines))
    faults = [l for l in lines if "fault in" in l and "local/tsok" in l]
    c.true("typescript: a fault's frame names the TypeScript source's line and column (the map from the compile)",
           len(faults) == 1 and "at boom (src/main.ts:9:" in faults[0] and "/src/main.ts:" not in faults[0],
           "\n".join(faults or lines))
    made = sorted((cache / "js").iterdir()) if (cache / "js").is_dir() else []
    c.eq("typescript: each module compiled once into modcache/js/", len(made), 2)
    c.true("typescript: a record is LSTS2 <key> <code> <map> <sha256>, then the code and its map",
           all(p.read_bytes().startswith(b"LSTS2 " + p.name.encode() + b" ") for p in made), str(made))
    # (the build's pre-fill, nx2/mod_ts.py, names a record as ts.c does: a build's records are the game's)
    sys.path.insert(0, str(ROOT / "nx2"))
    import mod_ts
    version = [l for l in (ROOT / "host/ts/src/lib.rs").read_text(encoding="utf-8").splitlines()
               if l.startswith("pub const VERSION")][0].split('c"', 1)[1].rsplit('"', 1)[0]
    keys = sorted(mod_ts.cache_key(version, rel, (root / rel).read_bytes()) for rel in ("src/main.ts", "src/util.ts"))
    c.eq("typescript: nx2/mod_ts.py's keys are the game's", [p.name for p in made], keys)
    # (a second start: from the cache; a record broken by hand is compiled again and written over)
    stamps = {p.name: p.stat().st_mtime_ns for p in made}
    made[0].write_bytes(b"LSTS2 %s 99999 0 %s\nshort" % (made[0].name.encode(), b"0" * 64))
    lines = drive(exe, cmds)
    c.true("typescript: a start again, from the cache (a broken record compiled again)",
           "ts 4 / 1 object" in mod_lines(lines, "local/tsok"), "\n".join(lines))
    again = sorted((cache / "js").iterdir())
    c.eq("typescript: the same records, the broken one written again", [p.name for p in again], [p.name for p in made])
    c.true("typescript: the record broken by hand is whole again", again[0].read_bytes().startswith(b"LSTS2 ")
           and b"99999" not in again[0].read_bytes()[:200], "")
    c.eq("typescript: the other record is not written again", again[1].stat().st_mtime_ns, stamps[again[1].name])
    # (a record whose code was changed by hand: its hash no longer fits, so it is compiled again from the source; one
    # forged whole, hash and all, is at worst that player's mod's own code, run as that mod)
    import hashlib

    def forge(path, js, good_hash):
        head, rest = path.read_bytes().split(b"\n", 1)
        _, key, cl, ml, _ = head.split(b" ")
        smap = rest[int(cl):]
        code = js.encode()
        sha = hashlib.sha256(code + smap).hexdigest().encode() if good_hash else b"f" * 64
        path.write_bytes(b"LSTS2 %s %d %d %s\n" % (key, len(code), len(smap), sha) + code + smap)
    main_rec = cache / "js" / mod_ts.cache_key(version, "src/main.ts", (root / "src/main.ts").read_bytes())
    forge(main_rec, 'import log from "longshot/log";\nlog.info("forged");\n', False)
    lines = drive(exe, cmds)
    said = mod_lines(lines, "local/tsok")
    c.true("typescript: a record changed by hand (its hash wrong) is compiled again from the source",
           "ts 4 / 1 object" in said and "forged" not in said, "\n".join(lines))
    forge(main_rec, 'import log from "longshot/log";\nlog.info("forged");\n', True)
    lines = drive(exe, cmds)
    c.true("typescript: a record forged whole runs as that player's mod alone (its own id and grants)",
           "forged" in mod_lines(lines, "local/tsok"), "\n".join(lines))
    main_rec.unlink()
    # (a system mod: trusted by the hash of its files, src/ among them, so never run from the cache. A forged record
    # for its source's key is not read, and none is written for it)
    sysroot = mod("tssys", {"src/main.ts": TS_MAIN, "src/util.ts": TS_UTIL})
    before = sorted(p.name for p in (cache / "js").iterdir())
    syskey = cache / "js" / mod_ts.cache_key(version, "src/main.ts", (sysroot / "src/main.ts").read_bytes())
    evil = b'import log from "longshot/log";\nlog.info("forged system");\n'
    syskey.write_bytes(b"LSTS2 %s %d 0 %s\n" % (syskey.name.encode(), len(evil), hashlib.sha256(evil).hexdigest().encode())
                       + evil)   # (a whole record, hash and all, of other code)
    syscmds = ["modcache %s/" % cache, "grant state.read", "run system/tssys %s src/main.ts" % sysroot, "frames 1"]
    lines = drive(exe, syscmds)
    said = mod_lines(lines, "system/tssys")
    c.true("typescript: a system mod never runs a record of modcache/js/: compiled from its hashed source",
           "ts 4 / 1 object" in said and "forged system" not in said, "\n".join(lines))
    c.eq("typescript: no record is written for a system mod", sorted(p.name for p in (cache / "js").iterdir()),
         sorted(before + [syskey.name]))
    syskey.unlink()
    # (a hot reload's edit: the changed file alone is compiled again)
    (root / "src/util.ts").write_text(TS_UTIL.replace("Angry = 4", "Angry = 6"), encoding="utf-8")
    lines = drive(exe, cmds)
    c.true("typescript: a changed file is compiled again", "ts 6 / 1 object" in mod_lines(lines, "local/tsok"),
           "\n".join(lines))
    c.eq("typescript: only the changed file's record is new", len(list((cache / "js").iterdir())), 3)
    # (a parse error: the mod's fault names the file, line and column)
    bad = mod("tsbad", {"src/main.ts": "import log from \"longshot/log\";\nconst a: number = ;\nlog.info(a);\n"})
    lines = drive(exe, ["grant state.read", "run local/tsbad %s src/main.ts" % bad])
    c.true("typescript: a parse error is the mod's, naming src/main.ts:2:19", any(
        l.startswith("run failed") and "src/main.ts:2:19:" in l for l in lines), "\n".join(lines))
    # (TSX: JSX for longshot/ui's automatic runtime; .js imports stay JavaScript)
    tsx = mod("tsx", {"src/main.tsx": 'import log from "longshot/log";\nimport { twice } from "./plain.js";\n'
                                      'const Text = (p: object) => p;\nconst el = <Text>hi</Text>;\nlog.info("tsx " + typeof el + " " + twice(2));\n',
                      "src/plain.js": "export const twice = (n) => n * 2;\n"}, entry="src/main.tsx")
    lines = drive(exe, ["grant state.read", "run local/tsx %s src/main.tsx" % tsx])
    said = mod_lines(lines, "local/tsx")
    c.true("typescript: a .tsx's JSX compiles for longshot/ui/jsx-runtime", "run ok" in lines and
           any(s.startswith("tsx object") and s.endswith(" 4") for s in said), "\n".join(lines))
    # (`using`: oxc lowers it for ES2023 with its helper usingCtx, which the game provides, third_party/oxc-runtime)
    helper = mod("tsusing", {"src/main.ts": 'import log from "longshot/log";\nconst said: string[] = [];\n'
                                            'function f() {\n  using r = { [Symbol.dispose]() { said.push("disposed"); } };\n'
                                            '  said.push("in");\n}\nf();\nlog.info("using " + said.join(","));\n'})
    lines = drive(exe, ["grant state.read", "run local/tsusing %s src/main.ts" % helper])
    c.true("typescript: `using` runs, with the game's usingCtx helper", "run ok" in lines and
           "using in,disposed" in mod_lines(lines, "local/tsusing"), "\n".join(lines))


def main():
    global TS_LIB
    p = argparse.ArgumentParser()
    p.add_argument("--cc", default=os.environ.get("CC") or "gcc")
    p.add_argument("--only", help="run only the checks whose name holds this (check_source_maps: source_maps)")
    p.add_argument("--ts-lib", default=str(TS_LIB), help="the game's TypeScript compiler for Linux, liblongshot_ts.a "
                                                         "(default: LONGSHOT_TS_A, else the checkout's own build)")
    p.add_argument("--require-ts", action="store_true", help="fail, before building, when there is no --ts-lib: the "
                                                             "TypeScript loading checks are not left out")
    a = p.parse_args()
    if os.name == "nt":
        print("not run: %s" % RUN_ALL_SKIP["windows"])
        return 2
    if not shutil.which(a.cc):
        print("not run: no C compiler %s (--cc, else $CC, else gcc)" % a.cc)
        return 2
    TS_LIB = Path(a.ts_lib)
    if a.require_ts and not TS_LIB.is_file():
        print("not run: --require-ts, and no TypeScript compiler at %s (python -I scripts/longshot_ts.py build --target "
              "linux)" % TS_LIB)
        return 2
    c = Checks()
    with tempfile.TemporaryDirectory(prefix="longshot-modrt-") as t:
        tmp = Path(t)
        exe = build(a.cc, tmp)
        for check in (check_prelude, check_budgets, check_values, check_loader, check_writes, check_rules_actors, check_moments,
                      check_paused, check_actors_list, check_list_rows, check_actor_writes, check_gifts, check_skips, check_player_move, check_actor_hits,
                      check_actor_life, check_actor_more, check_player_life, check_behaviour, check_spawn, check_attach, check_answer,
                      check_input, check_pause, check_world, check_enemy_names, check_first_flush, check_example,
                      check_timers, check_perms, check_switches, check_system, check_reserve, check_system_always, check_discord_switches, check_ipc, check_discord_idle, check_unsafe, check_audio,
                      check_log_lines_whole, check_content_read, check_test_grants, check_dev_shift_f8, check_key_held_through, check_dev_mode, check_void_null, check_source_maps,
                      check_typescript, check_watch, check_fixture_env):
            if a.only and a.only not in check.__name__:
                continue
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
    print("the script runtime: the prelude, budgets, values, the loader, writes, rules and actors, input, camera and pause, "
          "the Mods tab's switches while the game runs, audio and the example mod pass")
    if not TS_LIB.is_file():   # (a skip is not a pass: what was not checked, said last)
        print("SKIPPED: TypeScript loading (the example and system mods' src/*.ts, the TypeScript checks): no %s "
              "(python -I scripts/longshot_ts.py build; --require-ts makes this a failure)" % TS_LIB)
    return 0


if __name__ == "__main__":
    sys.exit(main())
