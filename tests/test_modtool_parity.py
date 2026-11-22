"""`longshot mod`'s commands give the same answers in the game as in Node: for every mod of assets/modding/examples/, `lint`,
`pack` (the .lsmod's bytes), `types` (its output and the files it writes) and `check` run once by Node
(assets/modding/packages/mod-tools/bin/longshot-mod.js, in this checkout: the JavaScript in Node) and once by the game's own
QuickJS host (host/modtool/ in tests/modtool_main.c, built by tests/modtool_build.py: no game is run), each on a copy of
the examples of its own, and what each prints, its exit code and what it writes must be the same. Also `types --game`
over a made-up RomFS (assets/modding/packages/mod-tools/test/romfs-fixture.mjs: nothing of the game), which reads zstd packs
through the shim's zlib.zstdDecompressSync (host/modtool/natives.c) in the game.

The one difference meant: the line that names the compiler (`using oxc-transform 0.157.0 from ... (<its folder>)` in
Node, `using oxc 0.157.0 from the game's own compiler (<the exe>)` in the game) and tsc's (Node runs typescript's bin/tsc,
the game its native tsc beside it): those lines are compared without their compiler and its path. The folders of the two
copies are read as one.

Needs Node, oxc-transform (assets/modding/packages/mod-tools' node_modules, or LONGSHOT_OXC_TRANSFORM) and the game's
TypeScript library (host/ts/lib/<os>/; scripts/longshot_ts.py build): exit 77 when one is missing. tsc (LONGSHOT_TSC, or
one on the PATH) is used when there is one, so check's and types' type checks are compared too; without it both say so.
`types --game` needs the zstd command (it writes the made-up packs).

    python -I -B tests/test_modtool_parity.py [--cc gcc] [--only NAME]
"""
import argparse
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parent))
from modtool_build import build   # noqa: E402

ROOT = Path(__file__).resolve().parents[1]
TOOLS = ROOT / "assets" / "modding" / "packages" / "mod-tools"
EXAMPLES = ROOT / "assets" / "modding" / "examples"
RUN_ALL_ARGS = ["--cc", "gcc"]


def node_exe():
    found = shutil.which("node")
    if found:
        return found
    mise = Path.home() / ".local/share/mise/installs/node"
    found = sorted(mise.glob("*/bin/node"), reverse=True) if mise.is_dir() else []
    return str(found[0]) if found else None


def oxc_there():
    if (TOOLS / "node_modules" / "oxc-transform" / "package.json").is_file():
        return True
    env = os.environ.get("LONGSHOT_OXC_TRANSFORM")
    return bool(env) and any((Path(env) / d / "package.json").is_file() for d in ("node_modules/oxc-transform", "."))


def mods_of(folder):
    """The folders with a mod.json under folder (an example, or the parts of one: lib-and-dependent's), sorted"""
    return sorted(p.parent for p in folder.rglob("mod.json")
                  if not any(x == "node_modules" or x.startswith(".") for x in p.relative_to(folder).parts))


def copy_examples(to):
    """assets/modding/examples/ copied to <to>, with assets/modding/packages and assets/modding/system beside it (links), which
    some examples' tests import by relative path"""
    shutil.copytree(EXAMPLES, to, ignore=shutil.ignore_patterns("node_modules", "*.lsmod", "longshot-env.d.ts"))
    for name in ("packages", "system"):
        try:
            os.symlink(ROOT / "assets" / "modding" / name, to.parent / name, target_is_directory=True)
        except OSError:
            pass   # (no links here: those few examples' type checks fail alike in both)
    # (each mod's @longshot/api and @longshot/mod-tools, which its tsconfig.json and tests name, as npm install puts them)
    for m in mods_of(to):
        for name in ("api", "mod-tools"):
            link = m / "node_modules" / "@longshot" / name
            link.parent.mkdir(parents=True, exist_ok=True)
            try:
                os.symlink(ROOT / "assets" / "modding" / "packages" / name, link, target_is_directory=True)
            except OSError:
                shutil.copytree(ROOT / "assets" / "modding" / "packages" / name, link, ignore=shutil.ignore_patterns("node_modules"))


USING = re.compile(r"^using (oxc-transform|oxc) (\S+) from .*$|^using typescript (\S+) from (\S+).*$")


def normal(text, roots):
    """What a run printed, its copy's folders and the compiler's line made one"""
    for r, name in roots:
        text = text.replace(str(r), name)
    out = []
    for line in text.splitlines():
        m = USING.match(line)
        if m and m.group(1):
            line = "using oxc %s (the compiler's line)" % m.group(2)
        elif m:
            line = "using typescript %s from %s (tsc's line)" % (m.group(3), m.group(4))
        out.append(line.replace("oxc-transform " + "0.157.0", "oxc 0.157.0"))
    return "\n".join(out)


BROKEN_MANIFEST = ('{"id": "local/%s", "version": "0.1.0", "api": "0.1", "runtime": "js", "entry": "src/main.ts", '
                   '"permissions": ["state.read"], "requires": []}\n')
# (made-up mods whose check fails in its link or its compile; their files beside mod.json)
BROKEN = {
    "no-such-export": {"src/main.ts": 'import { nothing } from "./util.js";\nnothing();\n',
                       "src/util.ts": "export const something = 1;\n"},
    "no-such-file": {"src/main.ts": 'import { a } from "./gone.js";\na();\n'},
    "no-such-module": {"src/main.ts": 'import { a } from "longshot/nothing";\na();\n'},
    "no-such-api-name": {"src/main.ts": 'import { notAFunction } from "longshot/game";\nnotAFunction();\n'},
    "bare-import": {"src/main.ts": 'import x from "lodash";\nx();\n'},
    "does-not-compile": {"src/main.ts": "const x: number = ;\n"},
    "json-without-type": {"src/main.ts": 'import t from "./t.json";\nconsole.log(t);\n', "t.json": "{}"},
}


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--cc", default="gcc")
    p.add_argument("--only", help="only the examples whose folder name has this in it")
    a = p.parse_args()
    node = node_exe()
    if not node:
        print("skip: no node: the commands are compared with Node's")
        return 77
    if not oxc_there():
        print("skip: no oxc-transform (npm install in assets/modding/packages/mod-tools, or LONGSHOT_OXC_TRANSFORM)")
        return 77
    failures = []

    def check(name, ok, detail=""):
        if not ok:
            print("FAIL " + name + (": " + str(detail)[-4000:] if detail else ""))
            failures.append(name)
        return ok

    with tempfile.TemporaryDirectory(prefix="parity-") as t:
        tmp = Path(t)
        exe, with_ts = build(a.cc, tmp / "build")
        if not with_ts:
            print("skip: the game's TypeScript library is not built (scripts/longshot_ts.py build): the game's check "
                  "would have no compiler")
            return 77
        # (the game's SDK: mod-tools' bin/, lib/ and package.json, as nx2/sdk.py ships them in sdk/tools/)
        sdk = tmp / "sdk"
        for part in ("bin", "lib"):
            shutil.copytree(TOOLS / part, sdk / "tools" / part)
        shutil.copy(TOOLS / "package.json", sdk / "tools" / "package.json")
        sides = {"node": tmp / "node", "game": tmp / "game"}
        for side, d in sides.items():
            copy_examples(d / "assets" / "modding" / "examples")
            (d / "out").mkdir()
        env = {k: v for k, v in os.environ.items() if not k.startswith(("LONGSHOT_GAME", "LONGSHOT_MOD", "HOS_"))}
        env["LONGSHOT_LAUNCHER_HOME"] = str(tmp / "launcher")   # (no launcher's builds: no game is looked for)
        tsc = env.get("LONGSHOT_TSC") or shutil.which("tsc")
        print("tsc: %s" % (tsc or "none (the type checks are not compared)"))
        roots = [(sides["node"], "<copy>"), (sides["game"], "<copy>")]

        def run(side, cwd, args):
            if side == "node":
                cmd = [node, str(TOOLS / "bin" / "longshot-mod.js")] + args
                e = env
            else:
                cmd = [str(exe), "mod"] + args
                e = {**env, "LONGSHOT_SDK": str(sdk)}
            r = subprocess.run(cmd, cwd=cwd, capture_output=True, text=True, env=e, timeout=600)
            return r.returncode, normal(r.stdout, roots), normal(r.stderr, roots)

        def same(name, cwd_of, args_of, files_of=lambda d: []):
            got = {}
            for side, d in sides.items():
                code, out, err = run(side, cwd_of(d), args_of(d))
                files = {}
                for f in files_of(d):
                    files[str(f.relative_to(d))] = f.read_bytes() if f.is_file() else None
                got[side] = (code, out, err, files)
            n, g = got["node"], got["game"]
            ok = check(name + ": the exit code", n[0] == g[0], "node %d, game %d\n--- node\n%s\n%s\n--- game\n%s\n%s"
                       % (n[0], g[0], n[1], n[2], g[1], g[2]))
            ok = check(name + ": what it prints", (n[1], n[2]) == (g[1], g[2]),
                       "\n--- node\n%s\n%s\n--- game\n%s\n%s" % (n[1], n[2], g[1], g[2])) and ok
            for f in sorted(set(n[3]) | set(g[3])):
                ok = check("%s: %s" % (name, f), n[3].get(f) == g[3].get(f),
                           "node %s bytes, game %s bytes" % (len(n[3].get(f) or b""), len(g[3].get(f) or b""))) and ok
            return ok, n

        results = []
        for mod in mods_of(EXAMPLES):
            rel = mod.relative_to(EXAMPLES)
            if a.only and a.only not in str(rel):
                continue
            name = str(rel).replace(os.sep, "/")
            at = lambda d, rel=rel: d / "assets" / "modding" / "examples" / rel   # noqa: E731
            row = []
            ok, n = same(name + " lint", at, lambda d: ["lint"])
            row.append("lint %s%s" % ("same" if ok else "DIFFERS", "" if n[0] == 0 else " (exit %d)" % n[0]))
            out = lambda d, name=name: d / "out" / (name.replace("/", "_") + ".lsmod")   # noqa: E731
            ok, n = same(name + " pack", at, lambda d: ["pack", "--out", str(out(d))], lambda d: [out(d)])
            row.append("pack %s" % ("same bytes" if ok else "DIFFERS") + ("" if n[0] == 0 else " (exit %d)" % n[0]))
            ok, n = same(name + " types", at, lambda d: ["types"],
                         lambda d: [at(d) / "longshot-env.d.ts", at(d) / "mod.d.ts"])
            row.append("types %s" % ("same" if ok else "DIFFERS") + ("" if n[0] == 0 else " (exit %d)" % n[0]))
            ok, n = same(name + " check", at, lambda d: ["check"])
            row.append("check %s" % ("same" if ok else "DIFFERS") + ("" if n[0] == 0 else " (exit %d)" % n[0]))
            results.append("%-36s %s" % (name, ", ".join(row)))

        # mods that do not link or compile: the check's words for each must be the same
        for name, files in BROKEN.items():
            if a.only and a.only not in name:
                continue
            for side, d in sides.items():
                for rel, text in {"mod.json": BROKEN_MANIFEST % name, **files}.items():
                    f = d / "broken" / name / rel
                    f.parent.mkdir(parents=True, exist_ok=True)
                    f.write_text(text)
            at = lambda d, name=name: d / "broken" / name   # noqa: E731
            ok, n = same("broken " + name + " check", at, lambda d: ["check"])
            check("broken %s: check fails" % name, n[0] == 1, n[1] + n[2])
            said = [line for line in n[1].splitlines() if line.startswith("not ok")]
            results.append("%-36s check %s: %s" % ("(broken) " + name, "same" if ok else "DIFFERS", said[0] if said else "?"))

        # types --game: a made-up RomFS's packs, read by each
        if shutil.which("zstd") and not a.only:
            r = subprocess.run([node, str(TOOLS / "test" / "romfs-fixture.mjs"), str(tmp)], capture_output=True,
                               text=True, timeout=120)
            romfs = r.stdout.strip()
            if check("the made-up RomFS is written", r.returncode == 0 and romfs, r.stderr):
                at = lambda d: d / "assets" / "modding" / "examples" / "custom-enemy"   # noqa: E731
                files = ("longshot-components.d.ts", "longshot-components.json", "longshot-ainb-schema.txt")
                ok, n = same("custom-enemy types --game", at, lambda d: ["types", "--game", romfs],
                             lambda d: [at(d) / f for f in files])
                check("types --game wrote its files", all((at(sides["game"]) / f).is_file() for f in files[:2]),
                      n[1] + n[2])
                results.append("%-36s types --game (a made-up RomFS, zstd packs) %s" % ("custom-enemy",
                                                                                         "same" if ok else "DIFFERS"))
        else:
            print("skip: types --game (no zstd command to write the made-up packs, or --only)")
        for line in results:
            print(line)
    if failures:
        print("FAIL: %d differences between Node and the game's longshot mod" % len(failures))
        return 1
    print("PASS: lint, pack, types and check give the same in the game's QuickJS host as in Node, for %d mods"
          % (len(results) - (1 if results and "types --game" in results[-1] else 0)))
    return 0


if __name__ == "__main__":
    sys.exit(main())
