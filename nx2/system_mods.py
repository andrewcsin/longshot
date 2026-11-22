"""System mods: the script mods that ship with Longshot (assets/modding/docs/system-mods.md). Standard library only.

A system mod is a folder of assets/modding/system/<name>/ with mod.json, its id "system/<name>". The build installs each into the
game folder's system_mods/<name>/ (make_game.py ship_system_mods, through install() here); the game loads them from there
only, before the player's mods, and trusts one only when its installed files hash to what the build compiled into the
game: modapi/generate.py writes host/modapi/system_mods.h from tree_hash() of each folder here, and host/modapi/system.c
hashes the installed folder the same way at every start. A file added, changed or left out, a folder copied in by hand,
a link: the hash differs, and the mod is refused, loudly.

    shipped_files(folder)   the files a system mod ships: rel paths ('/'), sorted bytewise
    tree_hash(folder)       sha256 over "<rel>\\n<sha256 of the file>\\n" for each shipped file in that order (hex)
    system_mods(root)       the system mods of a checkout: [(name, folder)], sorted by name
    install(root, out)      every system mod of the checkout into <out>/system_mods/, exactly: stale files and folders go
"""
import hashlib
import os
import re
import shutil

SOURCE = os.path.join("assets", "modding", "system")
INSTALLED = "system_mods"
# (what a system mod's folder holds that is not shipped: its tests, its tools' files, the types longshot-mod writes for
# its type check, and anything hidden. Its src/ is shipped and hashed: the game compiles a TypeScript mod's sources
# itself, host/modapi/ts.c)
LEFT_OUT_TOP = {"test", "node_modules", "package.json", "package-lock.json", "tsconfig.json", "longshot-env.d.ts"}
NAME = re.compile(r"[a-z0-9][a-z0-9._-]{0,63}\Z")   # (the name part of an id, as host/mod_manifest.c id_part takes it)
FILE_MAX = 4 << 20   # (a shipped file's bytes at most: host/modapi/system.c's SYSTEM_FILE_MAX)


def shipped_files(folder):
    out = []
    for top, dirs, files in os.walk(folder):
        rel_top = os.path.relpath(top, folder).replace(os.sep, "/")
        rel_top = "" if rel_top == "." else rel_top + "/"
        dirs[:] = sorted(d for d in dirs if not d.startswith(".") and not (not rel_top and d in LEFT_OUT_TOP))
        for f in files:
            if f.startswith(".") or (not rel_top and f in LEFT_OUT_TOP):
                continue
            path = os.path.join(top, f)
            if os.path.islink(path):
                raise ValueError("%s: a link; a system mod ships files only" % path)
            out.append(rel_top + f)
    return sorted(out, key=lambda s: s.encode("utf-8"))


def file_sha256(path):
    h = hashlib.sha256()
    with open(path, "rb") as f:
        data = f.read(FILE_MAX + 1)
    if len(data) > FILE_MAX:
        raise ValueError("%s: larger than the %d bytes a system mod's file may be" % (path, FILE_MAX))
    h.update(data)
    return h.hexdigest()


def tree_hash(folder):
    h = hashlib.sha256()
    for rel in shipped_files(folder):
        h.update(("%s\n%s\n" % (rel, file_sha256(os.path.join(folder, *rel.split("/"))))).encode("utf-8"))
    return h.hexdigest()


def system_mods(root):
    base = os.path.join(root, SOURCE)
    if not os.path.isdir(base):
        return []
    out = []
    for name in sorted(os.listdir(base)):
        folder = os.path.join(base, name)
        if os.path.isdir(folder) and os.path.isfile(os.path.join(folder, "mod.json")):
            if not NAME.match(name):
                raise ValueError("%s: a system mod's folder is its id's name (a-z, 0-9, . _ -)" % folder)
            out.append((name, folder))
    return out


def install(root, out):
    """The checkout's system mods into <out>/system_mods/<name>/, exactly as shipped_files lists them: a file that differs
    is replaced, one no system mod ships any more and a mod no longer shipped are removed. Returns how many mods"""
    dst_base = os.path.join(out, INSTALLED)
    mods = system_mods(root)
    if not mods:
        if os.path.isdir(dst_base):
            shutil.rmtree(dst_base)
        return 0
    os.makedirs(dst_base, exist_ok=True)
    names = {n for n, _ in mods}
    for entry in os.listdir(dst_base):
        p = os.path.join(dst_base, entry)
        if entry not in names:
            shutil.rmtree(p) if os.path.isdir(p) and not os.path.islink(p) else os.remove(p)
    for name, folder in mods:
        dst = os.path.join(dst_base, name)
        want = shipped_files(folder)
        if os.path.islink(dst) or (os.path.exists(dst) and not os.path.isdir(dst)):
            os.remove(dst)
        os.makedirs(dst, exist_ok=True)
        for top, dirs, files in os.walk(dst, topdown=False):
            for f in files:
                rel = os.path.relpath(os.path.join(top, f), dst).replace(os.sep, "/")
                if rel not in want:
                    os.remove(os.path.join(top, f))
            for d in dirs:
                p = os.path.join(top, d)
                if os.path.islink(p):
                    os.remove(p)
                elif not os.listdir(p):
                    os.rmdir(p)
        for rel in want:
            src, to = os.path.join(folder, *rel.split("/")), os.path.join(dst, *rel.split("/"))
            os.makedirs(os.path.dirname(to), exist_ok=True)
            try:
                with open(src, "rb") as a, open(to, "rb") as b:
                    if a.read() == b.read():
                        continue
            except OSError:
                pass
            if os.path.lexists(to):
                os.remove(to)
            shutil.copyfile(src, to)   # (the bytes only: a read-only source does not make the game's copy read-only)
    return len(mods)
