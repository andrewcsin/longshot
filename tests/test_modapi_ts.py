"""Game-free: the game's TypeScript compiler and the fake game's give the same bytes (Modding API spec 7.2).

The game compiles a mod's .ts, .tsx and .mts itself with longshot_ts (host/ts: oxc's transformer behind a C ABI, linked
into the game, host/modapi/ts.c); the fake game (assets/modding/packages/mod-tools/lib/compile.js) compiles them with
oxc-transform, the npm build of the same oxc release, with the same options. A mod's tests are only worth what they say
when the two run the same JavaScript, so this compiles every source of every example and system mod (assets/modding/examples,
assets/modding/system) with both:
  - the game's: host/ts/lsts_tool.c linked with the same liblongshot_ts.a (nx2/mod_ts.py builds it, as a player's build
    does for the cache's pre-fill);
  - the fake game's: lib/compile.js's compileSource, in Node;
and checks the JavaScript is byte for byte the same, the source maps' mappings and sources too, and that a few broken
modules fail on both sides with the same "file:line:col: message". Also: the two pin the same oxc release (host/ts's
Cargo.toml and VERSION, mod-tools' package.json and OXC_VERSION).

    python -I tests/test_modapi_ts.py

Needs host/ts/lib/<system>/liblongshot_ts.a (python -I scripts/longshot_ts.py build), a C compiler, Node, and
oxc-transform 0.157.0 (npm install in assets/modding/packages/mod-tools, or LONGSHOT_OXC_TRANSFORM: a folder holding
node_modules/oxc-transform). Exit 77 (skipped) when one is missing, saying which; the pins are checked anyway.
"""
import json
import os
import re
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / "nx2"))
import mod_ts  # noqa: E402

COMPILE_JS = ROOT / "assets/modding/packages/mod-tools/lib/compile.js"
# (modules no example has: each side must compile them to the same bytes)
EXTRA = {
    "src/using.ts": "export function f(x: Disposable) {\n  using r = x;\n  return r;\n}\n"
                    "export async function g(x: AsyncDisposable) {\n  await using r = x;\n  return 1;\n}\n",
    "src/enum.ts": "export const enum K { A = 1, B = A << 2 }\nexport enum E { X, Y = \"y\" }\n"
                   "export namespace N { export const v = K.B; }\nexport class C { constructor(private a: number) {} }\n",
}
# (broken modules: each side must refuse them, naming the same place)
BROKEN = {
    "src/parse.ts": "const a: number = ;\n",
    "src/types.ts": "let x: = 1;\n",
    "src/jsx.tsx": "export const e = <Text>unclosed;\n",
    "src/strict.ts": "export function f() { with (Math) { return 1; } }\n",
}
NODE = r"""
import fs from "node:fs";
const { loadCompiler, compileSource } = await import(process.argv[1]);
const jobs = JSON.parse(fs.readFileSync(0, "utf8"));
const compiler = await loadCompiler(jobs.modDir);
const out = [];
for (const { root, rel } of jobs.files) {
  const source = fs.readFileSync(root + "/" + rel, "utf8");
  try {
    const { code, map } = compileSource(compiler, source, rel);
    out.push({ rel, ok: true, code, mappings: map?.mappings ?? null, sources: map?.sources ?? null });
  } catch (e) {
    if (e?.name !== "CompileError") throw e;
    out.push({ rel, ok: false, error: e.message });
  }
}
process.stdout.write(JSON.stringify({ compiler: compiler.name, out }));
"""


def pins(failures):
    cargo = (ROOT / "host/ts/Cargo.toml").read_text(encoding="utf-8")
    rust = sorted(set(re.findall(r'^oxc_\w+ = \{ version = "=([0-9.]+)"', cargo, re.M)))
    lib = (ROOT / "host/ts/src/lib.rs").read_text(encoding="utf-8")
    m = re.search(r'pub const VERSION: &CStr = c"[^"]*\(oxc ([0-9.]+);', lib)
    pkg = json.loads((ROOT / "assets/modding/packages/mod-tools/package.json").read_text(encoding="utf-8"))
    npm = pkg.get("dependencies", {}).get("oxc-transform")
    js = re.search(r'^export const OXC_VERSION = "([0-9.]+)";', COMPILE_JS.read_text(encoding="utf-8"), re.M)
    want = rust[0] if len(rust) == 1 else None
    if want is None:
        failures.append("host/ts/Cargo.toml: the oxc crates are not pinned to one release: %s" % rust)
    for name, got in (("host/ts/src/lib.rs VERSION", m and m.group(1)), ("mod-tools' package.json oxc-transform", npm),
                      ("lib/compile.js OXC_VERSION", js and js.group(1))):
        if got != want:
            failures.append("%s is %s, host/ts/Cargo.toml's oxc %s: the game and the fake game would compile otherwise"
                            % (name, got, want))
    return want


def mods():
    """[(folder, [rel])] of every example and system mod with TypeScript sources"""
    out = []
    for base in (ROOT / "assets/modding/examples", ROOT / "assets/modding/system"):
        for mj in sorted(base.rglob("mod.json")):
            if "node_modules" in mj.parts:
                continue
            rels = mod_ts.sources(str(mj.parent))
            if rels:
                out.append((mj.parent, rels))
    return out


def game_side(tool, root, rels):
    r = subprocess.run([tool, "compile", str(root)] + rels, capture_output=True)
    if r.returncode not in (0, 1):
        raise SystemExit("lsts_tool: %s" % r.stderr.decode("utf-8", "replace"))
    return mod_ts.read_results(r.stdout, rels)


def oxc_package_dir():
    """Where the fake game finds oxc-transform for a mod of assets/modding/examples, or None"""
    for d in (ROOT / "assets/modding/packages/mod-tools/node_modules/oxc-transform",):
        if d.is_dir():
            return d
    env = os.environ.get("LONGSHOT_OXC_TRANSFORM")
    if env:
        for d in (Path(env) / "node_modules/oxc-transform", Path(env)):
            if (d / "package.json").is_file():
                return d
    return None


def main():
    failures = []
    oxc = pins(failures)
    missing = []
    node = shutil.which("node")
    if not node:
        missing.append("Node")
    if not oxc_package_dir():
        missing.append("oxc-transform %s (npm install in assets/modding/packages/mod-tools, or LONGSHOT_OXC_TRANSFORM)" % oxc)
    with tempfile.TemporaryDirectory(prefix="longshot-ts-") as t:
        tool = None if missing else mod_ts.make_tool(t)
        if not missing and not tool:
            missing.append("the game's compiler (host/ts/lib: python -I scripts/longshot_ts.py build) or a C compiler")
        if missing:
            for f in failures:
                print("FAIL:", f)
            print("SKIP: %s: the two compilers were not compared" % ", ".join(missing))
            return 1 if failures else 0   # (a skip, said: run_all counts any other code a failure)
        broken = Path(t) / "broken"
        for rel, text in BROKEN.items():
            (broken / rel).parent.mkdir(parents=True, exist_ok=True)
            (broken / rel).write_text(text, encoding="utf-8")
        extra = Path(t) / "extra"
        for rel, text in EXTRA.items():
            (extra / rel).parent.mkdir(parents=True, exist_ok=True)
            (extra / rel).write_text(text, encoding="utf-8")
        todo = mods() + [(extra, sorted(EXTRA)), (broken, sorted(BROKEN))]
        jobs = {"modDir": str(ROOT / "assets/modding/examples/first-mod"),
                "files": [{"root": str(root), "rel": rel} for root, rels in todo for rel in rels]}
        r = subprocess.run([node, "--input-type=module", "-e", NODE, COMPILE_JS.as_uri()], input=json.dumps(jobs),
                           capture_output=True, text=True, encoding="utf-8")
        if r.returncode:
            print("FAIL: the fake game's compiler did not run: %s" % r.stderr[-3000:])
            return 1
        fake = json.loads(r.stdout)
        theirs = iter(fake["out"])
        n = 0
        for root, rels in todo:
            game = game_side(tool, root, rels)
            for rel in rels:
                f = next(theirs)
                ok, text, smap = game[rel]
                where = "%s/%s" % (root.relative_to(ROOT) if root.is_relative_to(ROOT) else "(broken)", rel)
                n += 1
                if ok != f["ok"]:
                    failures.append("%s: the game %s it, the fake game %s it (%s)" % (
                        where, "compiles" if ok else "refuses", "compiles" if f["ok"] else "refuses",
                        text.decode("utf-8", "replace")[:300] if not ok else f.get("error", "")))
                elif not ok:
                    if text.decode("utf-8") != f["error"]:
                        failures.append("%s: refused, as %r by the game and %r by the fake game" % (
                            where, text.decode("utf-8"), f["error"]))
                else:
                    if text.decode("utf-8") != f["code"]:
                        failures.append("%s: the JavaScript differs between the game's compiler and oxc-transform" % where)
                    m = json.loads(smap.decode("utf-8"))
                    if m.get("mappings") != f["mappings"] or m.get("sources") != f["sources"]:
                        failures.append("%s: the source maps differ (mappings or sources)" % where)
        refused = [rel for rel in BROKEN if mod_ts.read_results and not game_side(tool, broken, [rel])[rel][0]]
        if len(refused) != len(BROKEN):
            failures.append("the game's compiler took a broken module: %s" % sorted(set(BROKEN) - set(refused)))
    for f in failures:
        print("FAIL:", f)
    if failures:
        return 1
    print("the game's compiler (longshot_ts, oxc %s) and the fake game's (%s): the same JavaScript and source maps for "
          "%d modules (%d of them of %d mods), the same refusals for %d broken ones" % (
              oxc, fake["compiler"], n - len(BROKEN), n - len(BROKEN) - len(EXTRA), len(todo) - 2, len(BROKEN)))
    return 0


if __name__ == "__main__":
    sys.exit(main())
