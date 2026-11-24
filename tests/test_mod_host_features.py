"""Every feature of the API's schema is answered in the game: has("<name>"), a manifest's "requires" and the generated
thunks' check (lsapi_enter: NotAvailableError) all ask lsapi_host_feature (host/modapi/bindings.c), which asks
modrt_service_has (host/modapi/services.c), then storage's (host/modapi/storage.c modstore_has) and the game's
(host/modapi/services_game.c modrt_game_has, host/modapi/services_input.c modrt_input_game_has). A feature none of
them names is false in the game, whatever the game-free runtime's stand-in says (tests/modrt_test.c answers every one):
longshot/ipc's has("ipc") was, and time.gameStarted(), longshot/memory, longshot/romfs and longshot/hooks threw
NotAvailableError in the game.

The five functions are cut out of their sources as they are (tests/srccut.py) and compiled with a game whose every
service was found (each game_*_features() all bits, game_has every routine), and the feature names cut out of the
generated host/modapi/longshot_api.h. Checked: every feature but those the game has no place for yet (ABSENT, each with
its reason) answers true; with no TLS library for the network engine (modnet_available 0) net.* answers false and
ipc.* still true (its local connections need none); with no engine at all (a confined game's broker gone:
modnet_ipc_available 0) ipc.* false too; nothing else changes.

    python -I tests/test_mod_host_features.py [--cc gcc]
"""
import argparse
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

RUN_ALL_ARGS = ["--cc", "gcc"]
ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tests"))
from srccut import block   # noqa: E402

# a feature the schema has and the game does not, yet: its reason (and where it is said to players)
ABSENT = {
    "game.textShown": "its place in the game is not found (host/modapi/services_game.c, docs/dev/reference/game-events.md)",
}
# (the network engine's, host/broker_net.h, asked through host/modapi/net.c: net.* needs its TLS library, ipc.* the engine)

GAME_HEADERS = ["actors.h", "attach.h", "camera.h", "flags.h", "game.h", "items.h", "pad.h", "pause.h", "player.h",
                "queries.h", "rewards.h", "rules.h", "spawn.h", "state.h", "watch.h", "world.h"]
ALL = ["state", "player", "items", "rules", "rewards", "actors", "pause", "attach", "spawn", "queries"]


def program():
    src = lambda rel: (ROOT / rel).read_text(encoding="utf-8")
    api = src("host/modapi/longshot_api.h")
    parts = ['#include "longshot_api.h"', "#include <stdio.h>", "#include <stdlib.h>"]
    parts += ['#include "game/%s"' % h for h in GAME_HEADERS]
    parts.append(block(api, "const char *const lsapi_feature_names[LSAPI_FEATURE_COUNT] = {") + ";")
    parts.append(block(api, "lsapi_feature lsapi_feature_find(lsapi_str name)\n{"))
    # (a game whose every service was found; the network engine as the run says)
    parts += ["unsigned game_%s_features(void) { return ~0u; }" % n for n in ALL]
    parts += ["int game_has(uint64_t fn) { (void)fn; return 1; }", "int game_world_ray_ready(void) { return 1; }",
              "int game_world_shape_ready(void) { return 1; }",
              "int hos_game_is_mkw(void) { return 0; }",
              "static int engine;",
              "int modnet_available(void) { return engine >= 2; }", "int modnet_ipc_available(void) { return engine >= 1; }",
              "bool modrt_game_has(lsapi_feature f);", "bool modrt_input_game_has(lsapi_feature f);",
              "int modstore_has(int feature);", "bool modrt_service_has(lsapi_feature f);",
              "bool lsapi_host_feature(lsapi_feature feature);"]
    parts.append(block(src("host/modapi/storage.c"), "int modstore_has(int feature) {"))
    parts.append(block(src("host/modapi/services_input.c"), "bool modrt_input_game_has(lsapi_feature f) {"))
    parts.append(block(src("host/modapi/services_game.c"), "bool modrt_game_has(lsapi_feature f) {"))
    parts.append(block(src("host/modapi/services.c"), "bool modrt_service_has(lsapi_feature f) {"))
    parts.append(block(src("host/modapi/bindings.c"), "bool lsapi_host_feature(lsapi_feature feature) {"))
    parts.append(r'''int main(int argc, char **argv) {
    engine = argc > 1 ? atoi(argv[1]) : 0;
    for (int f = 1; f < LSAPI_FEATURE_COUNT; f++) printf("%s %d\n", lsapi_feature_names[f], lsapi_host_feature((lsapi_feature)f));
    return 0;
}''')
    return "\n\n".join(parts) + "\n"


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("--cc", default="gcc")
    a = p.parse_args()
    if not shutil.which(a.cc):
        print("SKIP: no %s" % a.cc)
        return 0
    with tempfile.TemporaryDirectory(prefix="host-features-") as tmp:
        tmp = Path(tmp)
        (tmp / "features.c").write_text(program(), encoding="utf-8")
        exe = tmp / ("features.exe" if os.name == "nt" else "features")
        subprocess.run([a.cc, "-std=c11", "-O1", "-Wall", "-Wextra", "-Werror", "-Wno-unused-function",
                        "-I", str(ROOT / "host" / "modapi"), "-I", str(ROOT / "host"), str(tmp / "features.c"), "-o", str(exe)],
                       check=True)
        runs = {}
        for engine in (2, 1, 0):   # (2 the engine with its TLS library, 1 without, 0 none)
            out = subprocess.run([str(exe), str(engine)], capture_output=True, text=True, timeout=60, check=True).stdout
            runs[engine] = dict(line.rsplit(" ", 1) for line in out.splitlines())
    fails = []
    full = runs[2]
    names = sorted(full)
    for name in ABSENT:
        if name not in full:
            fails.append("ABSENT names %s, which the schema no longer has" % name)
    for name in names:
        want = "0" if name in ABSENT else "1"
        if full[name] != want:
            fails.append("%s: has() is %s in the game%s" % (name, "true" if want == "0" else "false",
                                                             " (%s)" % ABSENT[name] if name in ABSENT else
                                                             ": no host function answers it"))
        top = name.split(".", 1)[0]
        for engine, off, what in ((1, ("net",), "with no TLS library for the network engine"),
                                  (0, ("net", "ipc"), "with no network engine")):
            want = "0" if top in off else full[name]
            if runs[engine][name] != want:
                fails.append("%s: %s, has() is %s" % (name, what, "true" if runs[engine][name] == "1" else "false"))
    for f in fails:
        print("FAIL:", f)
    if fails:
        return 1
    print("ok: the %d features of the schema answer true in a game with every service, but %s; with no TLS library "
          "net.* false, with no network engine ipc.* too" % (len(names), ", ".join(sorted(ABSENT))))
    return 0


if __name__ == "__main__":
    sys.exit(main())
