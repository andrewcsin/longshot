"""The mod tools' own tests (assets/modding/packages/mod-tools/test/*.test.mjs: the fake game, longshot-mod's commands,
the TypeScript declarations, the game's test runner as the fake game runs it), run with Node's test runner. Here so
that tests/run_all.py runs them with the other checks: nothing else did, and they broke unseen once already (the
system mods' move to game/mods/, the mod API's to game/modapi/). Game-free: the tests make their mods and their game.

    python -I -B tests/test_mod_tools.py [--node <node>]

--experimental-vm-modules: the fake game runs a mod's ES modules as node:vm SourceTextModules (lib/vm.js). Fails when
any test fails, or none ran. Node is the one on PATH (mise.toml's, or --node); with none it prints "SKIP: node not
installed" and passes, under run_all.py --strict too (it is not a run_all.py tool, which --strict would fail on). A Node
older than 22 (the package's engines) is a failure, not a skip.

CI: no CI image has Node yet. Once CI's migration is done, its game-free checks' image should install the Node release
pinned below (NODE_VERSION, by NODE_SHA256: node-<version>-linux-x64.tar.xz from nodejs.org, the release
.forgejo/workflows/release.yml installs for its actions), so that this check runs there.
"""
import argparse
import glob
import os
import re
import shutil
import subprocess
import sys

# (the Node release CI is to install for this check: see the docstring)
NODE_VERSION = "v24.22.3"
NODE_SHA256 = "4f2b175a6d53a5c617a80dba2676238a0688cef28c6da4eba35c7d844e66fcfb"

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
TESTS = os.path.join(ROOT, "assets", "modding", "packages", "mod-tools", "test")


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("--node", help="the node to run (default: PATH's)")
    a = ap.parse_args()
    node = a.node or shutil.which("node")
    if not node:
        print("SKIP: node not installed")
        return
    v = subprocess.run([node, "--version"], capture_output=True, text=True).stdout.strip()
    m = re.fullmatch(r"v(\d+)\..*", v)
    if not m or int(m.group(1)) < 22:
        raise SystemExit("FAIL: node %s: the mod tools need Node 22 or later (mise.toml's)" % (v or "(no version)"))
    files = sorted(glob.glob(os.path.join(TESTS, "*.test.mjs")))
    if not files:
        raise SystemExit("FAIL: no test files in " + TESTS)
    cmd = [node, "--experimental-vm-modules", "--test", "--test-reporter=tap"] + files
    print("test_mod_tools: node %s --experimental-vm-modules --test %d files" % (v, len(files)), flush=True)
    r = subprocess.run(cmd, cwd=ROOT, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True,
                       encoding="utf-8", errors="replace")
    sys.stdout.write(r.stdout)
    # (the TAP summary's counts: a run whose exit code says passed but that ran nothing, or failed some, is a failure)
    counts = {k: int(v) for k, v in re.findall(r"^# (pass|fail|cancelled) (\d+)$", r.stdout, re.M)}
    if r.returncode != 0 or counts.get("fail", 1) or counts.get("cancelled", 0) or not counts.get("pass"):
        raise SystemExit("FAIL: the mod tools' tests (node exited %d; %s)" % (
            r.returncode, ", ".join("%s %d" % kv for kv in sorted(counts.items())) or "no summary"))
    print("test_mod_tools: %d passed" % counts["pass"])


if __name__ == "__main__":
    main()
