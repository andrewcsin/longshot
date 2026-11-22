"""(longshot) The game's TypeScript compiler for this build: the liblongshot_ts.a nx2/build.py links, which
scripts/longshot_ts.py ensure finds or makes (its plan: LONGSHOT_TS_A as given; else an archive whose stamp is these
sources' key, the tree's or the build's own; else one built now into <work>/longshot_ts from host/ts and the vendored
crates, with the pinned Rust fetched once and checked by its SHA-256; with no sources, the one the tools carry).

nx2/make_game.py asks once, before the lift, and hands nx2/build.py the answer as LONGSHOT_TS_A (none: the player's own
LONGSHOT_TS_A=none), so the archive is built once and a build that cannot have one stops before the long part, saying what
is missing. A build with none never goes on quietly: its game's TypeScript mods, the built-in Discord one too, would not
start (host/modapi/ts.c).
"""
import importlib.util
import os
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)


def module():
    """scripts/longshot_ts.py, loaded once"""
    if "longshot_ts" in sys.modules:
        return sys.modules["longshot_ts"]
    path = os.path.join(ROOT, "scripts", "longshot_ts.py")
    spec = importlib.util.spec_from_file_location("longshot_ts", path)
    m = importlib.util.module_from_spec(spec)
    sys.modules["longshot_ts"] = m
    path_before = list(sys.path)
    try:
        spec.loader.exec_module(m)
    except BaseException:
        del sys.modules["longshot_ts"]
        raise
    finally:   # (it puts scripts/ first on the path for its own imports: nx2's modules stay the ones found after)
        sys.path[:] = path_before
    return m


def cache(work):
    return os.path.join(work, "longshot_ts")


def for_build(target, work, dry_run=False, environ=None, fetch_only=False):
    """The archive's path, or None for LONGSHOT_TS_A=none (warned); SystemExit(str) when the build must stop.
    fetch_only: the pinned Rust only, when the archive is to be built (None then)"""
    return module().ensure(target, cache(work), environ, dry_run=dry_run, fetch_only=fetch_only)
