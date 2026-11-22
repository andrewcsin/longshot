"""The game's cache of compiled TypeScript modules filled at the build (Modding API spec 7.2): each .ts, .tsx and .mts of
the mods in the game folder's mods/ compiled now, so the game's first start with them compiles nothing. The game compiles
a module itself when its record is not there (host/modapi/ts.c): this step only saves that time, and a build without it,
or one that cannot make the tool, is a game that compiles at its first start. System mods are left out: the game never
runs one from the cache, it compiles them from their hashed files at each start (host/modapi/ts.c). Standard library only.

The compiler is the game's own: host/ts/lsts_tool.c, linked with the liblongshot_ts.a of this PC's system
(LONGSHOT_TS_A, as nx2/make_game.py found or built it; else host/ts/lib/<linux|windows>/) into
<work>/lsts_tool, which compiles the files as the game does. A record is <game>/modcache/js/<key>, the key and the record
as ts.c makes them (cache_key, record below). A mod's package (.lsmod) is left to the game, which unpacks it at its start.

    python -I nx2/mod_ts.py <game folder> [--work <folder>]
"""
import argparse
import hashlib
import os
import shutil
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
TS = os.path.join(ROOT, "host", "ts")
SKIP_DIRS = {"node_modules", "test", "tests"}
# (scripts/longshot_ts.py NATIVE_LIBS: what the library needs of the system at a link)
NATIVE = {"linux": ["-lgcc_s", "-lutil", "-lrt", "-lpthread", "-lm", "-ldl", "-lc"],
          "windows": ["-lkernel32", "-lntdll", "-luserenv", "-lws2_32", "-ldbghelp", "-lunwind"]}


def is_ts(name):
    return name.endswith((".ts", ".tsx", ".mts")) and not name.endswith((".d.ts", ".d.mts"))


def cache_key(version, rel, source):
    """host/modapi/ts.c key_of: sha256 of "longshot-ts\\0" <version> "\\0" <rel> "\\0" <1 for TSX, else 0> "\\0" <source>"""
    tsx = b"1" if rel.endswith(".tsx") else b"0"
    return hashlib.sha256(b"longshot-ts\0" + version.encode() + b"\0" + rel.encode() + b"\0" + tsx + b"\0" + source).hexdigest()


def record(key, code, smap):
    """host/modapi/ts.c's record: "LSTS2 <key> <code bytes> <map bytes> <sha256 of code and map>\n", code, map"""
    return b"LSTS2 %s %d %d %s\n" % (key.encode(), len(code), len(smap),
                                     hashlib.sha256(code + smap).hexdigest().encode()) + code + smap


def mod_folders(game):
    """The installed mods' folders (with a mod.json): mods/, two folders deep (<owner>/<name>/). Not system_mods/: the game
    compiles a system mod from its hashed files at each start"""
    out = []
    for base, depth in ((os.path.join(game, "mods"), 3),):
        def walk(d, left):
            if os.path.isfile(os.path.join(d, "mod.json")):
                out.append(d)
                return
            if not left:
                return
            try:
                names = sorted(os.listdir(d))
            except OSError:
                return
            for n in names:
                p = os.path.join(d, n)
                if not n.startswith(".") and os.path.isdir(p) and not os.path.islink(p):
                    walk(p, left - 1)
        if os.path.isdir(base):
            walk(base, depth)
    return out


def sources(folder):
    """[rel] of the mod's TypeScript modules, as the game names them ("src/main.ts")"""
    out = []
    for d, dirs, files in os.walk(folder):
        rel_d = os.path.relpath(d, folder).replace(os.sep, "/")
        dirs[:] = sorted(x for x in dirs if not x.startswith(".") and not (rel_d == "." and x in SKIP_DIRS))
        for f in sorted(files):
            if is_ts(f) and not f.startswith("."):
                out.append(f if rel_d == "." else rel_d + "/" + f)
    return out


def host_system():
    return "windows" if os.name == "nt" else "linux"


def make_tool(work):
    """<work>/lsts_tool built from host/ts/lsts_tool.c and this system's library (again when either changed): its path, or
    None with the reason printed"""
    system = host_system()
    lib = os.path.join(TS, "lib", system, "liblongshot_ts.a")
    # (LONGSHOT_TS_A: the archive nx2/make_game.py found or built for this build's game, when the game is this system's)
    given = os.environ.get("LONGSHOT_TS_A", "")
    target = "windows" if os.name == "nt" or os.environ.get("RX_TARGET", "").lower() == "windows" else "linux"
    if given and given.lower() != "none" and target == system:
        lib = given
    if not os.path.isfile(lib):
        print("TypeScript modules: no %s (scripts/longshot_ts.py build): the game compiles them at its first start"
              % os.path.relpath(lib, ROOT), flush=True)
        return None
    src = os.path.join(TS, "lsts_tool.c")
    exe = os.path.join(work, "lsts_tool" + (".exe" if system == "windows" else ""))
    stamp = exe + ".key"
    h = hashlib.sha256()
    for p in (lib, src, os.path.join(TS, "longshot_ts.h")):
        with open(p, "rb") as f:
            h.update(f.read())
    key = h.hexdigest()
    try:
        with open(stamp) as f:
            if f.read() == key and os.path.isfile(exe):
                return exe
    except OSError:
        pass
    if system == "windows":
        mingw = os.environ.get("LONGSHOT_MINGW", "")
        cc = os.path.join(mingw, "bin", "clang.exe") if mingw else ""
        flags = ["--target=x86_64-w64-mingw32", "-fuse-ld=lld", "-static"]
    else:
        cc = shutil.which("cc") or shutil.which("clang") or shutil.which("gcc") or ""
        flags = ["-Wl,--gc-sections"]
    if not cc or not os.path.isfile(cc):
        print("TypeScript modules: no C compiler to make the cache's tool with (%s): the game compiles them at its first "
              "start" % (cc or "cc"), flush=True)
        return None
    os.makedirs(work, exist_ok=True)
    r = subprocess.run([cc, "-O2", "-o", exe, src, lib] + flags + NATIVE[system], capture_output=True, text=True)
    if r.returncode:
        print("TypeScript modules: the cache's tool did not link (the game compiles them at its first start):\n%s"
              % (r.stdout + r.stderr)[-2000:], flush=True)
        return None
    with open(stamp, "w") as f:
        f.write(key)
    return exe


def read_results(data, rels):
    """{rel: (ok, code or message, map)} of lsts_tool compile's output"""
    out, at = {}, 0
    for _ in rels:
        nl = data.index(b"\n", at)
        head = data[at:nl].decode("utf-8")
        at = nl + 1
        status, rest = head.split(" ", 1)
        rel, sizes = rest.rsplit("\t", 1)
        a, b = (int(x) for x in sizes.split())
        out[rel] = (status == "ok", data[at:at + a], data[at + a:at + a + b])
        at += a + b
    return out


def prefill(game, work):
    """Every installed mod's TypeScript compiled into <game>/modcache/js/ (what is there already left as it is): (made,
    there already, failed)"""
    folders = mod_folders(game)
    todo = [(f, sources(f)) for f in folders]
    todo = [(f, rels) for f, rels in todo if rels]
    if not todo:
        return 0, 0, 0
    tool = make_tool(work)
    if not tool:
        return 0, 0, 0
    version = subprocess.run([tool, "version"], capture_output=True, text=True, check=True).stdout.strip()
    cache = os.path.join(game, "modcache", "js")
    os.makedirs(cache, exist_ok=True)
    made = there = failed = 0
    for folder, rels in todo:
        want = {}
        for rel in rels:
            with open(os.path.join(folder, *rel.split("/")), "rb") as f:
                want[rel] = os.path.join(cache, cache_key(version, rel, f.read()))
        rels = [r for r in rels if not os.path.isfile(want[r])]
        there += len(want) - len(rels)
        if not rels:
            continue
        r = subprocess.run([tool, "compile", folder] + rels, capture_output=True)
        if r.returncode not in (0, 1):
            print("TypeScript modules: %s: %s" % (folder, r.stderr.decode("utf-8", "replace").strip()), flush=True)
            failed += len(rels)
            continue
        for rel, (ok, text, smap) in read_results(r.stdout, rels).items():
            if not ok:   # (the game says it again, as the mod's fault, when it loads it)
                print("TypeScript modules: %s" % text.decode("utf-8", "replace"), flush=True)
                failed += 1
                continue
            tmp = want[rel] + ".%d.new" % os.getpid()
            with open(tmp, "wb") as f:
                f.write(record(os.path.basename(want[rel]), text, smap))
            os.replace(tmp, want[rel])
            made += 1
    return made, there, failed


def main(argv=None):
    p = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    p.add_argument("game")
    p.add_argument("--work", default=os.path.join(ROOT, "build", "mod_ts"))
    a = p.parse_args(argv)
    made, there, failed = prefill(os.path.abspath(a.game), os.path.abspath(a.work))
    print("TypeScript modules: %d compiled into modcache/js/, %d there already, %d that do not compile" % (made, there, failed))
    return 0


if __name__ == "__main__":
    sys.exit(main())
