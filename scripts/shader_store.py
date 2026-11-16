"""The shader cache store (gpu/vk/shader_store.h, LONGSHOT_SHADER_CACHE): what it holds, and letting go of the stamps nothing uses.
The game lets go only of the stamp its own folder moved away from; the Longshot Launcher lets go of the rest for its builds, and
this does it for a development store (scripts/dev_packs.py's, by default).

    python -I scripts/shader_store.py ls [--store DIR] [--game FOLDER ...]
    python -I scripts/shader_store.py prune [--store DIR] [--keep N] [--game FOLDER ...] [--dry-run]

A stamp's folder holds one shader translation's caches (programs, notes, the driver's pipeline cache: several GB). The game lets go
of the one a game folder used before when it moves to another (an update in place), so what is left to prune is what no game
folder will start again: a deleted folder's, or one kept with LONGSHOT_SHADER_CACHE_KEEP. prune lets go of every stamp but those
in use: held by a running game (its .lock), used by a game folder that is still there (the stamp's users/, and that folder's
record, <folder>/cache/longshot_shader_store.txt, naming it), or named by a --game folder's record; and it keeps the newest
--keep of the rest (0 by default) by their last use. The store's shared folder (the lists good for any build) always stays.
Standard library only.
"""
import argparse
import os
import shutil
import sys
import time

RECORD = "longshot_shader_store.txt"
LAST_USED = "longshot_last_used"
SHARED = "shared"
USERS = "users"


def default_store():
    """scripts/dev_packs.py shader_store(): the same rule"""
    if os.name == "nt":
        return os.path.join(os.environ.get("LOCALAPPDATA") or os.path.expanduser("~"), "Longshot", "shaders")
    return os.path.join(os.environ.get("XDG_CACHE_HOME") or os.path.expanduser("~/.cache"), "longshot-shaders")


def is_stamp(name):
    return len(name) == 16 and all(c in "0123456789abcdef" for c in name)


def stamps(store):
    try:
        return sorted(n for n in os.listdir(store) if is_stamp(n) and os.path.isdir(os.path.join(store, n)))
    except OSError:
        return []


def in_use(folder):
    """A running game holds the folder's .lock (shader_store.h hold): open with no sharing on Windows, flock elsewhere"""
    lock = os.path.join(folder, ".lock")
    if not os.path.exists(lock):
        return False
    if os.name == "nt":
        try:
            with open(lock, "r+b"):
                return False
        except PermissionError:
            return True
        except OSError:
            return False
    import fcntl
    try:
        fd = os.open(lock, os.O_RDWR)
    except OSError:
        return False
    try:
        fcntl.flock(fd, fcntl.LOCK_EX | fcntl.LOCK_NB)
        fcntl.flock(fd, fcntl.LOCK_UN)
        return False
    except OSError:
        return True
    finally:
        os.close(fd)


def recorded(game):
    """The stamp a game folder's record names (it last used), or None"""
    try:
        with open(os.path.join(game, "cache", RECORD), encoding="utf-8") as f:
            for line in f:
                if line.startswith("stamp="):
                    return line[6:].strip()
    except OSError:
        pass
    return None


def used_by_folders(store, stamp):
    """The game folders a stamp's users/ names (gpu/vk/shader_store.h hand_over) that are still there and still on it (their record
    names it): a folder that moved to another stamp or was deleted leaves a marker that no longer counts"""
    users = os.path.join(store, stamp, USERS)
    out = []
    try:
        names = os.listdir(users)
    except OSError:
        return out
    for n in names:
        try:
            with open(os.path.join(users, n), "rb") as f:
                game = f.read().decode("utf-8", "replace")
        except OSError:
            continue
        if game and os.path.isdir(game) and recorded(game) == stamp:
            out.append(game)
    return out


def last_used(folder):
    try:
        return os.path.getmtime(os.path.join(folder, LAST_USED))
    except OSError:
        try:
            return os.path.getmtime(folder)
        except OSError:
            return 0.0


def size(folder):
    total = 0
    for d, _, files in os.walk(folder):
        for f in files:
            try:
                total += os.path.getsize(os.path.join(d, f))
            except OSError:
                pass
    return total


def plan(store, keep, games):
    """(stamp, why kept or None to let it go) for each stamp in the store, the newest first"""
    named = {s for s in (recorded(g) for g in games) if s}
    out, spare = [], keep
    for s in sorted(stamps(store), key=lambda s: -last_used(os.path.join(store, s))):
        folder = os.path.join(store, s)
        if in_use(folder):
            out.append((s, "in use by a running game"))
        elif s in named or used_by_folders(store, s):
            out.append((s, "a game folder's"))
        elif spare > 0:
            spare -= 1
            out.append((s, "kept (--keep)"))
        else:
            out.append((s, None))
    return out


def let_go(store, stamp):
    """The stamp's folder out of the store: renamed aside first (refused while a file in it is open, on Windows; elsewhere with
    its .lock taken over the rename, as shader_store.h let_go, so a game starting meanwhile does not run on a folder going
    aside), then deleted. False: left as it was"""
    folder = os.path.join(store, stamp)
    aside = os.path.join(store, ".%s.going-%d" % (stamp, os.getpid()))
    lock = os.path.join(folder, ".lock")
    fd = None
    if os.name != "nt" and os.path.exists(lock):
        import fcntl
        try:
            fd = os.open(lock, os.O_RDWR)
            fcntl.flock(fd, fcntl.LOCK_EX | fcntl.LOCK_NB)
        except OSError:
            if fd is not None:
                os.close(fd)
            return False
    try:
        os.rename(folder, aside)
    except OSError:
        return False
    finally:
        if fd is not None:
            os.close(fd)
    shutil.rmtree(aside, ignore_errors=True)
    return True


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = ap.add_subparsers(dest="cmd", required=True)
    for name in ("ls", "prune"):
        s = sub.add_parser(name)
        s.add_argument("--store", default=os.environ.get("LONGSHOT_SHADER_CACHE") or default_store())
        s.add_argument("--game", action="append", default=[], help="a game folder whose stamp stays")
        if name == "prune":
            s.add_argument("--keep", type=int, default=0, help="the stamps nothing uses kept, the newest first (0)")
            s.add_argument("--dry-run", action="store_true")
    a = ap.parse_args(argv)
    if not os.path.isdir(a.store):
        print("no shader store at %s" % a.store)
        return 0
    rows = plan(a.store, getattr(a, "keep", 0), a.game)
    if a.cmd == "ls":
        for s, why in rows:
            folder = os.path.join(a.store, s)
            age = (time.time() - last_used(folder)) / 86400
            print("%s  %7d MB  used %.1f days ago  %s" % (s, size(folder) >> 20, age, why or "nothing uses it"))
        print("%d stamps in %s" % (len(rows), a.store))
        return 0
    freed, gone = 0, 0
    for s, why in rows:
        if why:
            continue
        bytes_ = size(os.path.join(a.store, s))
        if a.dry_run:
            print("would let go of %s (%d MB)" % (s, bytes_ >> 20))
        elif let_go(a.store, s):
            freed, gone = freed + bytes_, gone + 1
            print("let go of %s (%d MB)" % (s, bytes_ >> 20))
        else:
            print("kept %s: a file in it is open" % s)
    if not a.dry_run:
        print("%d stamps let go, %d MB" % (gone, freed >> 20))
    return 0


if __name__ == "__main__":
    sys.exit(main())
