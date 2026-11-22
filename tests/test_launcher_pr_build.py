"""A pull request built by the released Longshot Launcher (its pull-request track, LongshotLauncher's Core/Toolchains.cs
InstallPullRequest): the newest nightly's tools, and in them each top folder or file the nightly has replaced by the pull
request's source; whatever else the source holds (docs/, tests/, modapi/, the website...) is left out, since "no build reads
them". So every file the build reads, and every file it ships into the game folder, must be in a top folder every nightly
carries, or a pull request's build silently lacks it (the hook sites, the system mods, the SDK) or stops (a header).

Game-free. It makes such a tools tree in a temporary folder (a nightly's top entries, those of them the source has replaced
by the source's files, as the launcher writes them) and checks, from the build's own code:

  - the paths the build's Python names (nx2/, the a64-kit, the builder's and the build's scripts: os.path.join and Path
    parts after the repository's root, and path strings) are in the carried folders, and so are the files the host's and
    the renderer's sources include by a relative path;
  - the build's modules, imported from the tree, find there what they read: the hook site table of every supported build
    (nx2/hooks.py), native mods' header (nx2/native_mods.py), and the system mods and the SDK, which make_game.py's
    ship_system_mods and ship_sdk install into a game folder: every system mod, with the files the game trusts (their
    hashes are host/modapi/system_mods.h's), and sdk/ with the modding docs, the examples, the types, mod-tools and the
    new mod's template;
  - the source has no link (the launcher refuses an archive holding one) and no top entry that is the nightly's own
    (cpm/, licenses/: the launcher would put the source's in their place), and the release's packaging (the AppImage,
    scripts/linux/appimage.sh, and the Windows builder, scripts/builder_package.py) still carries every folder a nightly
    has, so the next nightly carries them too.

    python -I -B tests/test_launcher_pr_build.py
"""
import ast
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[1]

# The top entries of a nightly's tools (its ToolsRoot): the Linux AppImage's usr/share/longshot/, as nightly-46 has them
# (~/.local/share/longshot/launcher/toolchains/nightly-*/usr/share/longshot), and the Windows builder zip's tools/
# (scripts/builder_package.py on main: tracked(...) and the pipeline state list). cpm/, licenses/ and VERSION are the
# nightly's own; a pull request's VERSION is written by the launcher
NIGHTLY = {"linux": {"assets", "builder", "cpm", "gpu", "host", "LICENSE", "licenses", "nx2", "README.md", "scripts",
                     "third_party", "tools.lock", "VERSION"},
           "windows": {"assets", "gpu", "host", "nx2", "scripts", "third_party"}}
NIGHTLY_OWN = {"cpm", "licenses", "VERSION"}
# (a pull request's build is made on either: what it reads must be in both)
CARRIED = set.intersection(*NIGHTLY.values()) - NIGHTLY_OWN
# The build's Python: what make_game.py runs and imports (nx2/, its checks nx2/test_*.py aside), the a64-kit's, the builder's,
# and the scripts the build or the builder runs
SKIP_DIRS = {"node_modules", "__pycache__"}
# (a path the build's code names outside the carried folders on purpose, with why)
ALLOWED = {("nx2/sdk.py", "docs/modding/"): "the SDK's own layout, <game>/sdk/docs/modding/: no path of the repository's",
           ("nx2/make_game.py", "requirements.txt"): "a source checkout's pins, checked only when the file is there",
           ("nx2/make_game.py", "builder/linux/longshot-folder"): "Linux only, and the Linux nightly carries builder/",
           ("scripts/tools.py", "tools.lock"): "the launcher compares it with the nightly's and refuses another"}
BUILD_ID = re.compile(r"[0-9a-f]{40}\Z")

failures = []


def check(name, ok, detail=""):
    if not ok:
        failures.append("%s%s" % (name, ": " + str(detail)[:3000] if detail else ""))


def source_files():
    """The pull request's source as its archive has it: git's tracked files (else jj's); with neither, the files on
    disk, but node_modules, caches and hidden folders"""
    try:
        out = subprocess.run(["git", "ls-files", "-z", "-s"], cwd=ROOT, capture_output=True, check=True, timeout=120).stdout
        files, links = [], []
        for row in out.decode("utf-8").split("\0"):
            if not row:
                continue
            meta, path = row.split("\t", 1)
            (links if meta.startswith("120000") else files).append(path)
        if files:
            return files, links
    except (OSError, subprocess.SubprocessError, UnicodeDecodeError, ValueError):
        pass
    try:   # (a jj workspace with no git folder: jj's tracked files, its links seen on disk)
        out = subprocess.run(["jj", "file", "list", "-r", "@"], cwd=ROOT, capture_output=True, check=True, timeout=120).stdout
        files = [f for f in out.decode("utf-8").splitlines() if f]
        if files:
            return [f for f in files if not os.path.islink(ROOT / f)], [f for f in files if os.path.islink(ROOT / f)]
    except (OSError, subprocess.SubprocessError, UnicodeDecodeError):
        pass
    files, links = [], []
    for top, dirs, names in os.walk(ROOT):
        dirs[:] = sorted(d for d in dirs if d not in SKIP_DIRS and not d.startswith("."))
        for n in names:
            p = os.path.join(top, n)
            rel = os.path.relpath(p, ROOT).replace(os.sep, "/")
            (links if os.path.islink(p) else files).append(rel)
    return files, links


def launcher_tree(dest, files):
    """dest made as InstallPullRequest makes a pull request's tools from a Linux nightly's: the nightly's top entries, each
    the source has replaced by the source's files under it (those only), the rest of the source left out"""
    for e in NIGHTLY["linux"]:
        p = dest / e
        if e in ("LICENSE", "README.md", "tools.lock", "VERSION"):
            p.write_text("the nightly's\n")
        else:
            p.mkdir()
            (p / "the-nightlys").write_text("the nightly's\n")
    replaced = {e for e in NIGHTLY["linux"] if any(f == e or f.startswith(e + "/") for f in files)} | {"VERSION"}
    for e in replaced:
        p = dest / e
        shutil.rmtree(p) if p.is_dir() else p.unlink()
    n = 0
    for f in files:
        if f.split("/")[0] not in replaced:
            continue
        src = ROOT / f
        if not src.is_file():
            continue
        to = dest / f
        to.parent.mkdir(parents=True, exist_ok=True)
        shutil.copyfile(src, to)
        n += 1
    (dest / "VERSION").write_text("pr-1-0123456789ab\n")
    return replaced, n


def build_readers():
    readers = [f for f in (ROOT / "nx2").glob("*.py") if not f.name.startswith("test_")]
    readers += sorted((ROOT / "third_party" / "a64-kit").rglob("*.py"))
    readers += sorted((ROOT / "builder" / "linux").glob("*.py"))
    readers += [ROOT / "scripts" / f for f in ("fetch.py", "tools.py", "helpers.py", "longshot_ts.py", "renhdrum.py")]
    return [f for f in readers if f.is_file() and not (set(f.relative_to(ROOT).parts) & SKIP_DIRS)]


ROOT_NAMES = {"ROOT", "REPO", "REPO_ROOT", "TOOLS_ROOT"}


def _const(n):
    return n.value.replace("\\", "/") if isinstance(n, ast.Constant) and isinstance(n.value, str) else None


def named_paths(tree):
    """The repository paths a module's code names: os.path.join(ROOT, "a", "b") and ROOT / "a" / "b" (a's the top), joins
    of plain strings, and strings like "a/b..." (not its docstrings, which only tell)"""
    docs = set()
    for n in ast.walk(tree):
        if isinstance(n, (ast.Module, ast.FunctionDef, ast.AsyncFunctionDef, ast.ClassDef)) and n.body \
                and isinstance(n.body[0], ast.Expr) and _const(n.body[0].value) is not None:
            docs.add(id(n.body[0].value))
    out = []
    for n in ast.walk(tree):
        if isinstance(n, ast.Call) and getattr(n.func, "attr", None) == "join" and n.args:
            first = n.args[0]
            parts = [_const(a) for a in n.args]
            if (isinstance(first, ast.Name) and first.id in ROOT_NAMES) or \
                    (isinstance(first, ast.Attribute) and first.attr in ROOT_NAMES):
                rest = parts[1:]
            elif parts[0] is not None:
                rest = parts
            else:
                continue
            take = []
            for p in rest:
                if p is None:
                    break
                take.append(p.strip("/"))
            if take:
                out.append((n.lineno, "/".join(take)))
        elif isinstance(n, ast.BinOp) and isinstance(n.op, ast.Div):
            chain, x = [], n
            while isinstance(x, ast.BinOp) and isinstance(x.op, ast.Div):
                chain.append(_const(x.right))
                x = x.left
            if isinstance(x, ast.Name) and x.id in ROOT_NAMES and chain and all(c is not None for c in chain):
                out.append((n.lineno, "/".join(reversed(chain))))
        elif isinstance(n, ast.Constant) and id(n) not in docs:
            s = _const(n)
            if s and "/" in s and " " not in s and "%" not in s and "{" not in s:
                out.append((n.lineno, s.lstrip("./") if s.startswith("./") else s))
    return out


def static_checks(files):
    tops = {f.split("/")[0] for f in files if "/" in f}   # (the source's folders: not a build's output beside them)
    left_out = tops - CARRIED - NIGHTLY_OWN
    named = []
    for f in build_readers():
        rel = f.relative_to(ROOT).as_posix()
        for line, path in named_paths(ast.parse(f.read_bytes(), str(f))):
            top = path.split("/")[0]
            if top in left_out and (rel, path) not in ALLOWED:
                named.append("%s:%d names %s (%s/ is not in a nightly's tools)" % (rel, line, path, top))
    check("the build's code reads only the folders a nightly carries", not named, "\n".join(named))
    check("the reader found the build's known paths (its search works)",
          len(named_paths(ast.parse((ROOT / "nx2" / "hooks.py").read_bytes()))) > 2)
    # (the C and C++ the build compiles: a relative include that leaves the carried folders)
    inc = re.compile(r'^\s*#\s*include\s*"([^"]+)"', re.M)
    bad = []
    for top in ("host", "gpu"):
        for folder, dirs, names in os.walk(ROOT / top):
            dirs[:] = [d for d in dirs if d not in SKIP_DIRS and not d.startswith(".")]
            for n in names:
                if not n.endswith((".c", ".cc", ".cpp", ".h", ".hpp", ".inc", ".inl")):
                    continue
                p = Path(folder) / n
                for m in inc.finditer(p.read_text(encoding="utf-8", errors="replace")):
                    target = os.path.normpath(os.path.join(folder, m.group(1)))
                    if not os.path.exists(target):
                        continue   # (found through an -I folder, or a system header)
                    r = os.path.relpath(target, ROOT).replace(os.sep, "/")
                    if r.startswith("../") or r.split("/")[0] not in CARRIED:
                        bad.append("%s includes %s" % (p.relative_to(ROOT).as_posix(), r))
    check("the host's and the renderer's sources include only files a nightly carries", not bad, "\n".join(bad))


PROBE = r'''
import json, os, sys
tree, game = sys.argv[1], sys.argv[2]
sys.path.insert(0, os.path.join(tree, "nx2"))
import hooks, native_mods, system_mods, sdk, make_game
inside = lambda p: os.path.commonpath([os.path.abspath(p), tree]) == tree
out = {"roots": {"hooks.GAME": hooks.GAME, "hooks.SITES_DEF": hooks.SITES_DEF, "native_mods.HEADER_DIR": native_mods.HEADER_DIR,
                 "make_game.ROOT": make_game.ROOT, "sdk": sdk.__file__},
       "inside": {}, "tables": {}}
for k, v in out["roots"].items():
    out["inside"][k] = inside(v) and os.path.exists(v)
for b in sorted(os.listdir(hooks.GAME)) if os.path.isdir(hooks.GAME) else []:
    sites = hooks.load(b)
    out["tables"][b] = len(sites or [])
out["header"] = os.path.isfile(os.path.join(native_mods.HEADER_DIR, "longshot_native.h"))
out["sdk_sources"] = [s for s, _ in sdk.sdk_files(tree) if not os.path.isfile(os.path.join(tree, *s.split("/")))]
make_game.ship_system_mods(game)
out["sdk_version"] = make_game.ship_sdk(game, "pr-1-0123456789ab")
out["trust"] = make_game.system_mods_trust(tree)
out["installed"] = {n: system_mods.tree_hash(os.path.join(game, system_mods.INSTALLED, n))
                    for n in sorted(os.listdir(os.path.join(game, system_mods.INSTALLED)))} \
    if os.path.isdir(os.path.join(game, system_mods.INSTALLED)) else {}
print(json.dumps(out))
'''


def dynamic_checks(files):
    import json
    with tempfile.TemporaryDirectory(prefix="launcher-pr-") as t:
        tree, game = Path(t) / "tools", Path(t) / "game"
        tree.mkdir()
        game.mkdir()
        replaced, n = launcher_tree(tree, files)
        check("the source replaces the folders the build needs", {"nx2", "host", "assets"} <= replaced, sorted(replaced))
        check("the tree has the source's files", n > 100, n)
        env = {k: v for k, v in os.environ.items() if not k.startswith(("LONGSHOT_", "RX_", "HOS_", "OOT_"))}
        r = subprocess.run([sys.executable, "-I", "-B", "-c", PROBE, str(tree), str(game)], capture_output=True, text=True,
                           cwd=t, env=env, timeout=600)
        if r.returncode != 0:
            check("the build's modules import and ship from the tree", False, r.stdout[-2000:] + r.stderr[-3000:])
            return
        got = json.loads(r.stdout.strip().splitlines()[-1])
        for k, ok in got["inside"].items():
            check("%s is in the tree (%s)" % (k, got["roots"][k]), ok)
        want = sorted(d.name for d in (ROOT / "host" / "game" / "sites").iterdir() if BUILD_ID.match(d.name)) \
            if (ROOT / "host" / "game" / "sites").is_dir() else []
        check("the repository has a hook site table", want, want)
        for b in want:
            check("hooks: the tree has build %s's site table, with its sites" % b[:8], got["tables"].get(b, 0) > 0, got["tables"])
        check("the tree has native mods' header (native_mods.HEADER_DIR/longshot_native.h)", got["header"])
        check("every file the SDK is made of is in the tree", not got["sdk_sources"], got["sdk_sources"][:20])
        check("ship_sdk made the game folder's sdk/", got["sdk_version"] == "pr-1-0123456789ab", got["sdk_version"])
        for f in ("sdk.json", "docs/modding/README.md", "docs/modding/agents.md", "docs/modding/getting-started.md",
                  "examples/heart-log/mod.json", "types/longshot.d.ts", "tools/bin/longshot-mod.js",
                  "tools/lib/game-cli.js", "templates/new-mod/mod.json"):
            check("the game folder's sdk/ has " + f, (game / "sdk" / f).is_file())
        repo_mods = sorted(p.parent.name for p in (ROOT / "assets" / "modding" / "system").glob("*/mod.json"))
        check("the repository has system mods", repo_mods)
        check("the game folder has every system mod", sorted(got["installed"]) == repo_mods, (sorted(got["installed"]), repo_mods))
        trust = {name: sha for name, sha, _ in (got["trust"] or [])}
        check("the build's trust table names every system mod", sorted(trust) == repo_mods, sorted(trust))
        for name in repo_mods:
            check("system_mods/%s holds the files the game trusts (host/modapi/system_mods.h)" % name,
                  got["installed"].get(name) == trust.get(name), (got["installed"].get(name), trust.get(name)))


def packaging_checks(files, links):
    check("the source has no link (the launcher refuses an archive holding one)", not links, links[:20])
    own = sorted({f.split("/")[0] for f in files} & (NIGHTLY_OWN - {"VERSION"}))
    check("the source has no top entry that is the nightly's own", not own, own)
    app = (ROOT / "scripts" / "linux" / "appimage.sh").read_text(encoding="utf-8")
    shipped = set()
    for m in re.finditer(r'^\s*cp -a ([^"\n]+?) "\$T/"\s*$', app, re.M):
        shipped |= {p.split("/")[0] for p in m.group(1).split()}
    shipped |= set(re.findall(r'"\$T/([A-Za-z0-9_.-]+)', app))
    missing = sorted(NIGHTLY["linux"] - NIGHTLY_OWN - shipped)
    check("the AppImage still carries every top folder a nightly has", not missing, missing)
    pkg = (ROOT / "scripts" / "builder_package.py").read_text(encoding="utf-8")
    m = re.search(r"for f in tracked\(([^)]*)\)", pkg)
    tracked = {p.split("/")[0] for p in re.findall(r'"([^"]+)"', m.group(1))} if m else set()
    missing = sorted(NIGHTLY["windows"] - tracked)
    check("the Windows builder still carries every top folder a nightly has", m and not missing, missing)


def main():
    files, links = source_files()
    static_checks(files)
    packaging_checks(files, links)
    dynamic_checks(files)
    for f in failures:
        print("FAIL:", f)
    if failures:
        return 1
    print("PASS: a pull request built over a nightly's tools (only its top folders replaced) finds every file the build reads "
          "and ships its hook sites, system mods and SDK (carried: %s)" % ", ".join(sorted(CARRIED)))
    return 0


if __name__ == "__main__":
    sys.exit(main())
