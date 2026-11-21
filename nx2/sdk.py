"""The game folder's sdk/: what a mod author and their coding agent need, beside the game, with no Longshot checkout
(docs/modding/tools.md, docs/modding/agents.md). Standard library only. make_game.py ship_sdk installs it at every build.

    sdk/docs/modding/       docs/modding/, every page
    sdk/docs/user/          the docs/user/ pages docs/modding links to, and the images those pages show
    sdk/examples/<name>/    modapi/examples/ (no node_modules, packages or hidden files but .gitignore)
    sdk/types/              the API's declarations (modapi/packages/api/longshot.d.ts) and the fake game's
                            (types/mod-tools/: mod-tools' index.d.ts and game-test.d.ts), which `longshot mod new`
                            copies into a mod's .longshot/types/
    sdk/tools/              mod-tools' bin/, lib/ and package.json: what `longshot mod` runs in the game (lib/game-cli.js)
    sdk/templates/new-mod/  modapi/templates/new-mod/, the mod `longshot mod new` writes
    sdk/sdk.json            {"sdk": 1, "version", "modsApi", "files"}

A Markdown file's relative links are written again for its new place: one to a file the SDK ships points there, any
other to the page on the forge (FORGE), so every relative link in sdk/ resolves inside sdk/
(tests/test_sdk_ship.py).

    sdk_files(root)            [(source rel, sdk rel)], sorted by the sdk path ('/' separators)
    install(root, out, version, mods_api)   <out>/sdk/ made exactly so (stale files go): the number of files
"""
import json
import os
import posixpath
import re
import shutil

FORGE = "https://git.magicbean.dev/MagicBeanDev/Longshot/src/branch/main/"
SDK = "sdk"
EXAMPLES_LEFT_OUT = {"node_modules", "package-lock.json"}
TOOLS_FILES = ("package.json",)
# (the folders the SDK ships, source prefix -> sdk prefix: a link to a folder in them points at its copy)
FOLDERS = [("modapi/examples/", "examples/"), ("docs/modding/", "docs/modding/"), ("docs/user/", "docs/user/"),
           ("modapi/templates/", "templates/"), ("modapi/packages/mod-tools/", "tools/")]


def _walk(root, rel, skip_dirs=(), keep_hidden=()):
    out = []
    base = os.path.join(root, *rel.split("/"))
    for top, dirs, files in os.walk(base):
        dirs[:] = sorted(d for d in dirs if not d.startswith(".") and d not in skip_dirs)
        for f in sorted(files):
            if (f.startswith(".") and f not in keep_hidden) or f in EXAMPLES_LEFT_OUT or f.endswith(".lsmod"):
                continue
            p = os.path.join(top, f)
            if os.path.islink(p):
                continue
            out.append(os.path.relpath(p, root).replace(os.sep, "/"))
    return out


_LINK = re.compile(r"(\]\()([^)\s]+)((?:\s+\"[^\"]*\")?\))|(^\[[^\]]+\]:\s*)(\S+)", re.M)


def _links(text):
    """the relative link targets of a Markdown text (without #fragments), in order"""
    out = []
    for m in _LINK.finditer(text):
        target = m.group(2) or m.group(5)
        if target and not re.match(r"[a-z][a-z0-9+.-]*:|#|/|<", target):
            out.append(target.split("#", 1)[0])
    return [t for t in out if t]


def sdk_files(root):
    pairs = []
    for f in _walk(root, "docs/modding"):
        pairs.append((f, f))
    # (docs/user pages the modding docs link to, and the images they show)
    user = set()
    for f in [p for p, _ in pairs if p.endswith(".md")]:
        with open(os.path.join(root, *f.split("/")), encoding="utf-8") as fh:
            for t in _links(fh.read()):
                r = posixpath.normpath(posixpath.join(posixpath.dirname(f), t))
                if r.startswith("docs/user/") and os.path.isfile(os.path.join(root, *r.split("/"))):
                    user.add(r)
    for page in sorted(user):
        pairs.append((page, page))
        if page.endswith(".md"):
            with open(os.path.join(root, *page.split("/")), encoding="utf-8") as fh:
                for t in _links(fh.read()):
                    r = posixpath.normpath(posixpath.join(posixpath.dirname(page), t))
                    if r.startswith("docs/user/images/") and os.path.isfile(os.path.join(root, *r.split("/"))):
                        pairs.append((r, r))
    for f in _walk(root, "modapi/examples", skip_dirs=EXAMPLES_LEFT_OUT, keep_hidden=(".gitignore",)):
        pairs.append((f, "examples/" + f[len("modapi/examples/"):]))
    pairs.append(("modapi/packages/api/longshot.d.ts", "types/longshot.d.ts"))
    for f in ("index.d.ts", "game-test.d.ts"):
        pairs.append(("modapi/packages/mod-tools/lib/" + f, "types/mod-tools/" + f))
    for part in ("bin", "lib"):
        for f in _walk(root, "modapi/packages/mod-tools/" + part):
            pairs.append((f, "tools/" + f[len("modapi/packages/mod-tools/"):]))
    for f in TOOLS_FILES:
        pairs.append(("modapi/packages/mod-tools/" + f, "tools/" + f))
    for f in _walk(root, "modapi/templates/new-mod", keep_hidden=()):
        pairs.append((f, "templates/" + f[len("modapi/templates/"):]))
    seen, out = set(), []
    for src, dst in pairs:
        if dst not in seen:
            seen.add(dst)
            out.append((src, dst))
    return sorted(out, key=lambda p: p[1].encode("utf-8"))


def rewrite_links(text, src, dst, shipped):
    """text (the Markdown of source src, installed at dst) with each relative link pointing at its new place: the SDK's
    copy when shipped (source rel -> sdk rel) has it, else the forge's page"""
    def folder(r):   # (a folder's link: an example's, the examples': where its shipped files went, by their prefix)
        for prefix, to in FOLDERS:
            if (r + "/").startswith(prefix) and any(k.startswith(r + "/") for k in shipped):
                return (to + (r + "/")[len(prefix):]).rstrip("/") or to.rstrip("/")
        return None

    def place(target):
        path, _, frag = target.partition("#")
        if not path:
            return target
        r = posixpath.normpath(posixpath.join(posixpath.dirname(src), path))
        trail = "/" if path.endswith("/") else ""
        new = shipped.get(r) or folder(r)
        if new is None or r.startswith("../"):
            out = FORGE + r + trail
        else:
            out = posixpath.relpath(new, posixpath.dirname(dst) or ".") + trail
        return out + ("#" + frag if frag else "")

    def sub(m):
        if m.group(1):
            t = m.group(2)
            if re.match(r"[a-z][a-z0-9+.-]*:|#|/|<", t):
                return m.group(0)
            return m.group(1) + place(t) + m.group(3)
        t = m.group(5)
        if re.match(r"[a-z][a-z0-9+.-]*:|#|/|<", t):
            return m.group(0)
        return m.group(4) + place(t)
    # (not inside code: fenced blocks and inline code are left as they are)
    parts = re.split(r"(```.*?```|`[^`\n]*`)", text, flags=re.S)
    return "".join(p if i % 2 else _LINK.sub(sub, p) for i, p in enumerate(parts))


def install(root, out, version="", mods_api=""):
    files = sdk_files(root)
    shipped = dict(files)
    dest = os.path.join(out, SDK)
    want = set()
    for src, dst in files:
        target = os.path.join(dest, *dst.split("/"))
        want.add(os.path.normcase(os.path.abspath(target)))
        os.makedirs(os.path.dirname(target), exist_ok=True)
        with open(os.path.join(root, *src.split("/")), "rb") as f:
            data = f.read()
        if dst.endswith(".md"):
            data = rewrite_links(data.decode("utf-8"), src, dst, shipped).encode("utf-8")
        try:
            with open(target, "rb") as f:
                same = f.read() == data
        except OSError:
            same = False
        if not same:
            with open(target + ".new", "wb") as f:
                f.write(data)
            os.replace(target + ".new", target)
    meta = os.path.join(dest, "sdk.json")
    want.add(os.path.normcase(os.path.abspath(meta)))
    with open(meta, "w", encoding="utf-8", newline="\n") as f:
        json.dump({"sdk": 1, "version": version, "modsApi": mods_api, "files": len(files)}, f, indent=2)
        f.write("\n")
    for top, dirs, names in os.walk(dest, topdown=False):   # (what an earlier build shipped and this one does not)
        for n in names:
            p = os.path.join(top, n)
            if os.path.normcase(os.path.abspath(p)) not in want:
                os.remove(p)
        if top != dest and not os.listdir(top):
            os.rmdir(top)
    return len(files)


if __name__ == "__main__":
    import sys
    here = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
    print(install(here, sys.argv[1]))
