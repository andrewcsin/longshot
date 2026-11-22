"""The longshot-mod commands lint, add, publish and dev (assets/modding/packages/mod-tools, assets/modding/docs/tools.md) on mods made in a
temporary folder: no game, no dump, no network. Runs assets/modding/packages/mod-tools/test/*.test.mjs with Node's test runner (Node
22 or later on the PATH; without it, says so and passes). The tests that run TypeScript compile it with oxc-transform
(assets/modding/packages/mod-tools/lib/compile.js: mod-tools' dependency, else LONGSHOT_OXC_TRANSFORM), and the ones that check
types use tsc from LONGSHOT_TSC or the PATH; each skips, saying so, without its tool. Also: the command's usage names every
command it runs and no `build` (the game compiles a mod's TypeScript itself), and pack
leaves out what add writes (types/, longshot-lock.json), as tests/test_mod_examples.py's copy of the list says.

    python -I tests/test_mod_tools.py
"""
import re
import shutil
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
TOOLS = ROOT / "assets" / "modding" / "packages" / "mod-tools"


def check_text():
    failures = []
    cli = (TOOLS / "bin" / "longshot-mod.js").read_text(encoding="utf-8")
    usage = cli[cli.index("const USAGE"):cli.index("`;", cli.index("const USAGE"))]
    for command in ("test", "check", "pack", "types", "dev", "lint", "add", "publish", "sites port"):
        if not re.search(r"\n  %s\b" % re.escape(command), usage):
            failures.append("longshot-mod's usage does not describe %s" % command)
        first = command.split()[0]
        if 'command === "%s"' % first not in cli:
            failures.append("longshot-mod does not run %s" % first)
    if re.search(r"\n  build\b", usage):
        failures.append("longshot-mod's usage still describes build: there is no build step (the game compiles src/)")
    if "not yet" in cli:
        failures.append("longshot-mod still says a command is not there yet")
    pack = (TOOLS / "lib" / "pack.js").read_text(encoding="utf-8")
    for name in ("types", "longshot-lock.json"):
        if '"%s"' % name not in pack[pack.index("const LEFT_OUT"):pack.index("]);", pack.index("const LEFT_OUT"))]:
            failures.append("pack.js's LEFT_OUT does not leave out %s, which longshot-mod add writes" % name)
    return failures


def check_node():
    node = shutil.which("node")
    if not node:
        print("SKIP: no node on the PATH: the commands' tests did not run")
        return []
    r = subprocess.run([node, "--version"], capture_output=True, text=True)
    try:
        major = int(r.stdout.strip().lstrip("v").split(".")[0])
    except ValueError:
        major = 0
    if major < 22:
        print("SKIP: node %s is older than 22: the commands' tests did not run" % r.stdout.strip())
        return []
    files = sorted(str(p) for p in (TOOLS / "test").glob("*.test.mjs"))
    if not files:
        return ["no assets/modding/packages/mod-tools/test/*.test.mjs"]
    r = subprocess.run([node, "--experimental-vm-modules", "--disable-warning=ExperimentalWarning", "--test", *files],
                       capture_output=True, text=True, encoding="utf-8", timeout=600, cwd=str(ROOT))
    if r.returncode != 0:
        return ["the commands' tests failed:\n" + r.stdout + r.stderr]
    tail = [line for line in r.stdout.splitlines() if re.match(r"^. (tests|pass|fail) ", line)]
    print("\n".join(tail))
    return []


def main():
    failures = check_text() + check_node()
    if failures:
        print("FAIL:\n" + "\n".join(failures))
        sys.exit(1)
    print("PASS: longshot-mod's lint, add, publish and dev")


if __name__ == "__main__":
    main()
