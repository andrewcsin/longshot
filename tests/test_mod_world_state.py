"""longshot/world's states, state and setState, without a game.

tests/modapi_world_state_test.c runs host/modapi/worldstate.c over scripted game flags: the names, a state read from its
flags (null with no save, null for a flag the game lacks), set on and off through the game's queued setter in play only,
an unknown name. Then the host's table (host/modapi/worldstate.c) and the fake game's (lib/services.js WORLD_STATES) are
the same names with the same flags and values, and tests/mod_settings_fake.mjs's case runs the fake game's.

python -I -B tests/test_mod_world_state.py [--cc gcc]
"""
import argparse
import json
import os
import re
import subprocess
import sys
import tempfile
from pathlib import Path

RUN_ALL_ARGS = ["--cc", "gcc"]

ROOT = Path(__file__).resolve().parents[1]
failures = []


def check(ok, why):
    if not ok:
        failures.append(why)
        print("FAIL: " + why)


def tables():
    c = (ROOT / "host/modapi/worldstate.c").read_text(encoding="utf-8")
    c = c[c.index("static const WorldState states[] = {"):c.index("/* (end of the table) */")]
    host = [(m.group(1), [(f, int(v)) for f, v in re.findall(r'\{"([^"]+)", ([01])\}', m.group(2))])
            for m in re.finditer(r'\{"(\w+)", \{(.*?)\}\},\n', c)]
    js = (ROOT / "assets/modding/packages/mod-tools/lib/services.js").read_text(encoding="utf-8")
    js = js[js.index("export const WORLD_STATES = ["):js.index("// (the table: end)")]
    fake = [(m.group(1), [(f, int(v)) for f, v in re.findall(r'\["([^"]+)", ([01])\]', m.group(2))])
            for m in re.finditer(r'\["(\w+)", \[(.*?)\]\],\n', js)]
    return host, fake


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--cc", default="gcc")
    a = p.parse_args()
    host, fake = tables()
    check(len(host) >= 10 and host == fake, "the host's and the fake game's world states differ:\n%s\n%s" % (host, fake))
    with tempfile.TemporaryDirectory(prefix="mod-world-state-") as tmp:
        exe = Path(tmp) / ("modapi_world_state_test.exe" if os.name == "nt" else "modapi_world_state_test")
        flags = ["-std=gnu11", "-O1", "-g", "-D_GNU_SOURCE", "-DQUICKJS_NG_BUILD", "-I", str(ROOT / "host/posix"),
                 "-I", str(ROOT / "host"), "-I", str(ROOT / "host/modapi"), "-I", str(ROOT / "third_party/quickjs-ng")]
        subprocess.run([a.cc] + flags + ["-Wall", "-Wextra", "-Werror", str(ROOT / "tests" / "modapi_world_state_test.c"),
                                         str(ROOT / "host" / "modapi" / "worldstate.c"), "-o", str(exe)], check=True)
        r = subprocess.run([str(exe)], capture_output=True, text=True, timeout=60)
        check(r.returncode == 0, "modapi_world_state_test: %s%s" % (r.stdout, r.stderr))
    if failures:
        sys.exit(1)
    print("PASS: world.states, state and setState over the game's flags (%d states)" % len(host))


if __name__ == "__main__":
    main()
