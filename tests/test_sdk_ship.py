"""The game folder's sdk/ (nx2/sdk.py, nx2/make_game.py ship_sdk): what it ships, what it leaves out, and that every
relative link of its Markdown resolves inside sdk/ (a link to a page it does not ship points at the forge instead). And
that the build ships it: make_game.py calls ship_sdk and writes longshot_version.txt's sdk= line, and the builder package
(scripts/builder_package.py) and the AppImage (scripts/linux/appimage.sh) carry what it is made of.

    python -I -B tests/test_sdk_ship.py
"""
from pathlib import Path
import re
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "nx2"))
import sdk   # noqa: E402

MUST = ["docs/modding/README.md", "docs/modding/agents.md", "docs/modding/getting-started.md", "docs/modding/tools.md",
        "examples/heart-log/mod.json", "examples/heart-log/src/main.ts",
        "examples/heart-log/.gitignore", "types/longshot.d.ts", "types/mod-tools/index.d.ts",
        "types/mod-tools/game-test.d.ts", "tools/bin/longshot-mod.js", "tools/lib/game-cli.js", "tools/lib/host-game.js",
        "tools/lib/game-find.js", "tools/package.json", "templates/new-mod/mod.json", "templates/new-mod/AGENTS.md",
        "templates/new-mod/CLAUDE.md", "templates/new-mod/gitignore.tmpl", "templates/new-mod/src/main.ts", "sdk.json"]
LINK = re.compile(r"\]\(([^)\s]+)(?:\s+\"[^\"]*\")?\)|^\[[^\]]+\]:\s*(\S+)", re.M)


def main():
    failures = []

    def check(name, ok, detail=""):
        if not ok:
            failures.append("%s%s" % (name, ": " + str(detail)[:2000] if detail else ""))

    with tempfile.TemporaryDirectory(prefix="sdk-") as t:
        out = Path(t)
        (out / "sdk" / "stale.txt").parent.mkdir(parents=True)
        (out / "sdk" / "stale.txt").write_text("an earlier build's")
        n = sdk.install(str(ROOT), str(out), "v1.2.3", "0.1")
        base = out / "sdk"
        files = sorted(p.relative_to(base).as_posix() for p in base.rglob("*") if p.is_file())
        check("the files install says", n + 1 == len(files), "%d vs %d" % (n, len(files)))
        for f in MUST:
            check("ships " + f, f in files)
        check("an earlier build's file is gone", "stale.txt" not in files)
        bad = [f for f in files if "node_modules/" in f or f.endswith(".lsmod") or f.endswith("package-lock.json")
               or any(part.startswith(".") and part != ".gitignore" for part in f.split("/"))]
        check("no node_modules, packages, lock files or hidden files", not bad, bad)
        check("nothing of the developer docs", not any(f.startswith("docs/dev/") for f in files))
        # (made of assets/modding/ alone, which every builder carries: the players' pages, docs/user/, are on the forge)
        check("nothing of docs/user", not any(f.startswith("docs/user/") for f in files))
        check("only the modding docs under docs/", all(f.startswith("docs/modding/") for f in files if f.startswith("docs/")))
        check("made of assets/modding/ alone", all(src.startswith("assets/modding/") for src, _ in sdk.sdk_files(str(ROOT))))
        import json
        meta = json.loads((base / "sdk.json").read_text())
        check("sdk.json", meta == {"sdk": 1, "version": "v1.2.3", "modsApi": "0.1", "files": n}, meta)
        # (every relative link in sdk/: to a file or folder inside sdk/; code is not Markdown's)
        broken = []
        for f in files:
            if not f.endswith(".md"):
                continue
            text = (base / f).read_text(encoding="utf-8")
            text = re.sub(r"```.*?```|`[^`\n]*`", "", text, flags=re.S)
            for m in LINK.finditer(text):
                target = (m.group(1) or m.group(2)).split("#", 1)[0]
                if not target or re.match(r"[a-z][a-z0-9+.-]*:|/|<", target):
                    continue
                at = (base / f).parent / target
                inside = str(at.resolve()).startswith(str(base.resolve()))
                if not inside or not at.exists():
                    broken.append("%s -> %s" % (f, target))
        check("every relative link in sdk/ resolves inside sdk/", not broken, "\n".join(broken[:40]))
        page = (base / "docs" / "modding" / "getting-started.md").read_text(encoding="utf-8")
        check("a link to a page the SDK does not ship points at the forge", sdk.FORGE + "docs/" in page or
              sdk.FORGE in "".join((base / f).read_text(encoding="utf-8") for f in files if f.endswith(".md")))
    make = (ROOT / "nx2" / "make_game.py").read_text(encoding="utf-8")
    check("make_game.py ships the SDK at every build", "sdk_version = ship_sdk(out, tag)" in make)
    check("make_game.py writes longshot_version.txt's sdk= line", 'f.write("sdk=%s\\n" % sdk_version)' in make)
    pkg = (ROOT / "scripts" / "builder_package.py").read_text(encoding="utf-8")
    check("the builder package carries assets/modding", '"assets/modding"' in pkg)
    app = (ROOT / "scripts" / "linux" / "appimage.sh").read_text(encoding="utf-8")
    check("the AppImage carries assets/ (assets/modding's examples, packages and templates), without node_modules",
          re.search(r"\ncp -a nx2 host scripts LICENSE README.md assets tools.lock ", app)
          and 'rm -rf "$T"/assets/modding/*/*/node_modules' in app)
    for f in failures:
        print("FAIL:", f)
    if failures:
        return 1
    print("PASS: sdk/ ships the modding docs, the examples, the types, the tools and the template, and "
          "every relative link in it resolves inside it")
    return 0


if __name__ == "__main__":
    sys.exit(main())
