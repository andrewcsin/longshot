"""The workspace file, longshot-workspace.json: a PC's development folders and settings in one file kept with them, every
path relative to the file, so a workspace moved to another folder or drive keeps working with no variable saved anywhere.
Standard library only.

The scripts look for it in this checkout's folder and each folder above it, so the main checkout and every worktree beside
it find the same one. LONGSHOT_WORKSPACE names the file (or its folder) instead: absolute, or relative to the checkout,
with %VAR%, $VAR and ~ expanded, so the file can be kept anywhere ("%APPDATA%\\Longshot", "../.."); 0 turns it off. Without
one, nothing changes. With one, each setting comes from the first of:

    the environment  >  the workspace file  >  ~/.config/longshot/*.json (Windows: %APPDATA%\\Longshot\\*.json)  >  the defaults

    {
      "paths": {                                        relative to the file's folder (absolute ones are taken as they are)
        "LONGSHOT_DEV_HOME": "longshot/dev",            dev_build.py's home: bases, the build tools
        "LONGSHOT_OBJ_STORE": "longshot/store/obj",     the object store, the translation store (dev_build.py, dev_packs.py)
        "LONGSHOT_LIFT_STORE": "longshot/store/lift",
        "LONGSHOT_QUEUE_STATE": "longshot/dev/queue"    the job queue's history and tickets (any LONGSHOT_QUEUE_ folder name)
      },
      "job_queue": {"LONGSHOT_QUEUE_BUILD_SLOTS": 3},   job_queue.json's settings
      "dev_build": {"romfs": "games/v3/romfs", "env": {}}   dev_build.json's ("romfs", "exefs", "python", "deps": relative)
    }

Every name under "paths" is also set, as an absolute path, in the environment of the builds dev_build.py runs (unless the
environment has it), so the tools under them see the same folders.

A file that is there but can't be read stops the script that reads it, naming the file: a script that skipped it would put
its tickets in another queue than everyone else's, and two timed runs would start at once.
"""
import json
import os
import re
import sys

NAME = "longshot-workspace.json"
ENV = "LONGSHOT_WORKSPACE"
ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))   # (this checkout)
PATH_KEYS = ("romfs", "exefs", "python", "deps")   # (dev_build.json's paths)
CEILING = None   # (a folder the search never goes above: the checks' own, so a workspace around them isn't found)

_cache = {}
_VAR = re.compile(r"%([A-Za-z_][A-Za-z0-9_]*)%|\$\{([A-Za-z_][A-Za-z0-9_]*)\}|\$([A-Za-z_][A-Za-z0-9_]*)")


def expand(text, environ=None):
    """%VAR%, ${VAR} and $VAR from environ (an unset one is left as it is), then ~"""
    environ = os.environ if environ is None else environ

    def var(m):
        name = m.group(1) or m.group(2) or m.group(3)
        return environ.get(name, m.group(0))
    return os.path.expanduser(_VAR.sub(var, text))


class Workspace:
    def __init__(self, path, data):
        self.file = path
        self.root = os.path.dirname(path)
        self.data = data

    def resolve(self, value):
        p = os.path.expanduser(str(value))
        return os.path.normpath(p if os.path.isabs(p) else os.path.join(self.root, p))

    def paths(self):
        """{name: absolute path} of "paths\""""
        return {k: self.resolve(v) for k, v in (self.data.get("paths") or {}).items() if str(v) != ""}

    def path(self, name):
        return self.paths().get(name)

    def section(self, name):
        s = self.data.get(name) or {}
        return dict(s)

    def dev_build(self):
        """The "dev_build" section with its paths made absolute"""
        s = self.section("dev_build")
        for k in PATH_KEYS:
            if s.get(k):
                s[k] = self.resolve(s[k])
        return s


def find(start=None, environ=None):
    """The workspace file's path, or None (start: where to look from, this checkout by default)"""
    environ = os.environ if environ is None else environ
    named = environ.get(ENV, "")
    if named == "0":
        return None
    if named:
        p = expand(named, environ)
        p = os.path.normpath(os.path.join(ROOT if start is None else start, p))   # (relative: to the checkout)
        p = os.path.join(p, NAME) if os.path.isdir(p) else p
        if not os.path.isfile(p):
            sys.exit("%s=%s: no workspace file there" % (ENV, named))
        return p
    d = os.path.abspath(ROOT if start is None else start)
    while True:
        p = os.path.join(d, NAME)
        if os.path.isfile(p):
            return p
        up = os.path.dirname(d)
        if up == d or (CEILING and os.path.normcase(d) == os.path.normcase(os.path.abspath(CEILING))):
            return None
        d = up


def load(start=None, environ=None):
    """The Workspace, or None when there is no file"""
    p = find(start, environ)
    if not p:
        return None
    try:
        key = (p, os.path.getmtime(p))
    except OSError:
        key = None
    if key and key in _cache:
        return _cache[key]
    try:
        with open(p, encoding="utf-8") as f:
            data = json.load(f)
    except (OSError, ValueError) as e:
        sys.exit("the workspace file %s can't be read (%s): fix it, or set %s=0 to go without it" % (p, e, ENV))
    if not isinstance(data, dict) or any(not isinstance(data.get(k, {}), dict) for k in ("paths", "job_queue", "dev_build")):
        sys.exit("the workspace file %s: \"paths\", \"job_queue\" and \"dev_build\" are objects ({...})" % p)
    ws = Workspace(p, data)
    if key:
        _cache[key] = ws
    return ws


def path(name, start=None, environ=None):
    """The environment's value of name, else the workspace file's path for it, else None"""
    environ = os.environ if environ is None else environ
    if environ.get(name):
        return environ[name]
    ws = load(start, environ)
    return ws.path(name) if ws else None
