"""The build tools a build needs (tools.lock's lines for this system), found or installed by the builder itself, on Windows
and Linux alike: nx2/make_game.py's first stage ("tools"), `dev.py`'s builds, and `python -I scripts/tools_store.py`.
Nothing else installs them: not the setup, not AppRun, not the Longshot Launcher (docs/dev/reference/releases.md,
"tools.lock"). Python's standard library only.

Each tool is taken from the first of:
  1. the caller: its variable (VARIABLES) already names a folder that holds it. A Longshot Launcher from before the
     builder owned its tools installs them by their dests and sets these; a developer's own (RX_CPM, LONGSHOT_MINGW...)
  2. the builder itself: at its dest in the installed builder, carried with its stamp in <tools>/.tools/<name> (an
     offline builder carries every tool so: builder_package.py zip --offline, scripts/linux/appimage.sh), or put there by
     a Longshot Launcher that installs tools by their dests (its toolchain.json names the archive)
  3. the store: <store>/<sha256>/, unpacked once and shared by every version on the PC. LONGSHOT_TOOLS_STORE names it (the
     Launcher's own, dev.py's); else the builder's home: $LONGSHOT_SETUP_BASE\\tools or %LOCALAPPDATA%\\LongshotBuilder\\tools
     on Windows, ${LONGSHOT_BUILDER_HOME:-$XDG_DATA_HOME/longshot/builder}/tools on Linux
  4. downloaded into the store from tools.lock's URLs, checked by its size and SHA-256 (scripts/tools.py fetch), under a
     lock so that two builds don't fetch it at once

    python -I scripts/tools_store.py env [--install]   the variables for the build (export NAME='value'), once installed
    python -I scripts/tools_store.py gc [--keep <tools.lock> ...] [--days N]
        the store's tools that no listed tools.lock names and that no build used for N days (30) removed
"""
import argparse
import contextlib
import json
import os
import shlex
import shutil
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))   # (python -I leaves the script's folder off the path)
import tools  # noqa: E402

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))   # (the builder's tools: LongshotBuilder/tools, usr/share/longshot)
SYSTEM = "windows-x64" if os.name == "nt" or os.environ.get("RX_TARGET", "").lower() == "windows" else "linux-x64"
# (where a builder's ROOT is inside its install, the folder tools.lock's dests are under: an installed builder carries its
# tools at their dests there)
INSTALLED_AT = {"windows-x64": "LongshotBuilder/tools", "linux-x64": "usr/share/longshot"}
# (each tool's variable, and the file in its folder it names when it is one file: the one table of them. nx2/build.py,
# nx2/make_game.py and third_party/a64-kit/tools/toolchain.py read these)
VARIABLES = {"windows-x64": {"llvm-mingw": ("LONGSHOT_MINGW", ""), "cpm": ("RX_CPM", ""), "sdl": ("LONGSHOT_SDL_DIR", "")},
             "linux-x64": {"llvm": ("LONGSHOT_LLVM", ""), "sysroot": ("LONGSHOT_SYSROOT", ""), "ffmpeg": ("LONGSHOT_FFMPEG", ""),
                           "sdl2": ("LONGSHOT_SDL2", "libSDL2-2.0.so.0"), "cpm": ("RX_CPM", "")}}
DONE = ".complete"   # (in a store folder: unpacked whole; its time is when a build last used it)


def lock(root=ROOT, system=SYSTEM):
    """This builder's lines for the system (its own tools.lock)"""
    path = os.path.join(root, "tools.lock")
    return tools.of_system(tools.load(path), system) if os.path.isfile(path) else []


def store(environ=os.environ, system=SYSTEM):
    if environ.get("LONGSHOT_TOOLS_STORE"):
        return environ["LONGSHOT_TOOLS_STORE"]
    if system == "windows-x64":
        base = environ.get("LONGSHOT_SETUP_BASE") or os.path.join(environ.get("LOCALAPPDATA") or os.path.expanduser("~"),
                                                                    "LongshotBuilder")
        return os.path.join(base, "tools")
    base = environ.get("LONGSHOT_BUILDER_HOME") or os.path.join(
        environ.get("XDG_DATA_HOME") or os.path.expanduser("~/.local/share"), "longshot", "builder")
    return os.path.join(base, "tools")


def installed_root(root=ROOT, system=SYSTEM):
    """The folder tools.lock's dests are under, when ROOT is an installed builder's; None in a checkout"""
    norm = os.path.normpath(root).replace("\\", "/")
    at = INSTALLED_AT[system]
    return norm[:-len(at)].rstrip("/") or "/" if norm.endswith("/" + at) else None


def _given(tool, environ, system):
    name, file = VARIABLES[system].get(tool.name, (None, ""))
    value = environ.get(name) if name else None
    if not value:
        return None
    folder = os.path.dirname(value) if file else value
    return folder if os.path.isdir(folder) and (not file or os.path.isfile(value)) else None


def _launcher_parts(inst):
    """{dest: sha256} of the parts a Longshot Launcher installed into this builder (its toolchain.json, camelCase), or {}"""
    try:
        with open(os.path.join(inst, "toolchain.json"), encoding="utf-8") as f:
            parts = json.load(f).get("parts") or []
    except (OSError, ValueError, AttributeError):
        return {}
    # (a part with a prefix is recorded as the folder it was unpacked into, dest's parent, and its folder's name, "to":
    # Core/ToolsLock.cs. Keyed here by tools.lock's dest, the two together)
    out = {}
    for p in parts:
        if isinstance(p, dict) and p.get("dest"):
            dest = p["dest"] + "/" + p["to"] if p.get("to") else p["dest"]
            out[dest[2:] if dest.startswith("./") else dest] = p.get("sha")
    return out


def _carried(tool, root, system):
    """The tool at its dest in the installed builder: carried by it (its stamp names this archive), or put there by a
    Longshot Launcher that installs tools by their dests (its toolchain.json names this archive for that dest)"""
    inst = installed_root(root, system)
    if not inst:
        return None
    folder = os.path.join(inst, *tool.dest.split("/"))
    if not os.path.isdir(folder):
        return None
    return folder if tool.sha256 in (tools.stamp_of(root, tool.name), _launcher_parts(inst).get(tool.dest)) else None


def _stored(tool, home):
    folder = os.path.join(home, tool.sha256)
    return folder if os.path.isfile(os.path.join(folder, DONE)) else None


def find(tool, root=ROOT, environ=os.environ, system=SYSTEM):
    """(folder, where: caller, builder or store), or (None, None)"""
    for where, folder in (("caller", _given(tool, environ, system)), ("builder", _carried(tool, root, system)),
                          ("store", _stored(tool, store(environ, system)))):
        if folder:
            return folder, where
    return None, None


@contextlib.contextmanager
def _locked(home):
    os.makedirs(home, exist_ok=True)
    with open(os.path.join(home, ".lock"), "a+b") as held:
        if os.name == "nt":
            import msvcrt
            held.seek(0)
            while True:
                try:
                    msvcrt.locking(held.fileno(), msvcrt.LK_LOCK, 1)
                    break
                except OSError:   # (LK_LOCK gives up after 10 s: another build is still fetching)
                    continue
        else:
            import fcntl
            fcntl.flock(held, fcntl.LOCK_EX)
        try:
            yield
        finally:
            if os.name == "nt":
                held.seek(0)
                msvcrt.locking(held.fileno(), msvcrt.LK_UNLCK, 1)


def install(missing, environ=os.environ, system=SYSTEM, say=None, getter=None):
    """Each missing tool into the store (downloaded, checked, unpacked through <sha256>.part). say(text, fraction of the
    bytes to download) reports progress"""
    say = say or (lambda text, fraction: None)
    home = store(environ, system)
    with _locked(home):   # (a second build waits, then finds them there)
        todo = [t for t in missing if not _stored(t, home)]
        total = max(1, sum(t.size for t in todo))
        done = 0
        downloads = os.path.join(home, ".downloads")
        for i, t in enumerate(todo):
            say("Downloading the build tools (%d of %d, %s, %d MB)" % (i + 1, len(todo), t.name, t.size >> 20), done / total)
            archive = tools.fetch(t, downloads, getter, lambda have, d=done, t=t: say(None, (d + min(have, t.size)) / total))
            say("Unpacking %s" % t.name, (done + t.size) / total)
            folder = os.path.join(home, t.sha256)
            shutil.rmtree(folder, ignore_errors=True)
            tools.unpack(archive, t.prefix, folder)
            with open(os.path.join(folder, DONE), "w", encoding="utf-8", newline="\n") as f:
                f.write("%s %s %s\n" % (t.name, t.version, t.system))
            os.remove(archive)
            done += t.size
        if todo:
            say("The build tools are ready", 1.0)


def ensure(do_install=True, root=ROOT, environ=os.environ, system=SYSTEM, say=None, getter=None):
    """({tool name: folder}, error text or None): every line of this builder's tools.lock found, the missing ones installed"""
    wanted = lock(root, system)
    found = {t.name: find(t, root, environ, system)[0] for t in wanted}
    missing = [t for t in wanted if not found[t.name]]
    if missing and do_install:
        try:
            install(missing, environ, system, say, getter)
        except (SystemExit, OSError) as e:
            return found, ("The build tools could not be installed (%s). Check the connection and try again."
                           % (str(e).replace("tools.py: ", "") or type(e).__name__))
        found.update((t.name, _stored(t, store(environ, system))) for t in missing)
    now = time.time()
    for t in wanted:   # (in use: gc keeps what a build used lately)
        if found[t.name] and found[t.name] == _stored(t, store(environ, system)):
            with contextlib.suppress(OSError):
                os.utime(os.path.join(found[t.name], DONE), (now, now))
    still = [n for n, f in found.items() if not f]
    return found, ("Missing build tools: %s" % ", ".join(still)) if still else None


def environment(found, system=SYSTEM, environ=None):
    """{variable: path} for the tools found ({tool name: folder}). With LONGSHOT_MSVC=1 in environ (Windows' Visual Studio
    route, nx2/make_game.py bundled_mingw) llvm-mingw's LONGSHOT_MINGW is left out, or it would choose MinGW all the same"""
    env = {}
    msvc = system == "windows-x64" and (environ or {}).get("LONGSHOT_MSVC") == "1"
    for name, folder in found.items():
        var, file = VARIABLES[system].get(name, (None, ""))
        if msvc and var == "LONGSHOT_MINGW":
            continue
        if var and folder:
            env[var] = os.path.join(folder, file) if file else folder
    return env


def apply(environ=os.environ, root=ROOT, system=SYSTEM, say=None, getter=None):
    """ensure, then the variables set in environ for this process and what it starts. Returns the error text or None"""
    found, error = ensure(True, root, environ, system, say, getter)
    environ.update(environment({n: f for n, f in found.items() if f}, system, environ))
    return error


def gc(keep, days=30, environ=os.environ, system=SYSTEM):
    """The store's folders no lock in keep names and no build used for days: removed. Returns their names"""
    home = store(environ, system)
    named = {t.sha256 for path in keep if os.path.isfile(path) for t in tools.load(path)}
    gone = []
    if not os.path.isdir(home):
        return gone
    with _locked(home):
        for d in sorted(os.listdir(home)):
            folder = os.path.join(home, d)
            if d.startswith(".") or not os.path.isdir(folder) or d in named:
                continue
            done = os.path.join(folder, DONE)
            old = not os.path.isfile(done) or time.time() - os.path.getmtime(done) > days * 86400
            if old or d.endswith(".part"):
                shutil.rmtree(folder, ignore_errors=True)
                gone.append(d)
    return gone


def text_say():
    """Progress as lines on stderr (stdout is the environment the caller reads): a line per step, its percentage redrawn"""
    last = {"text": "", "open": False}

    def say(text, fraction):
        percent = "" if fraction is None else " %3d%%" % int(fraction * 100)
        if text:
            sys.stderr.write(("\n" if last["open"] else "") + text + percent)
            last["text"], last["open"] = text, True
        else:
            sys.stderr.write("\r" + last["text"] + percent)
        if fraction is None or fraction >= 1.0:
            sys.stderr.write("\n")
            last["open"] = False
        sys.stderr.flush()
    return say


def main(argv=None):
    p = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    sub = p.add_subparsers(dest="cmd", required=True)
    s = sub.add_parser("env")
    s.add_argument("--install", action="store_true", help="download what is missing")
    s = sub.add_parser("gc")
    s.add_argument("--keep", nargs="*", default=[])
    s.add_argument("--days", type=float, default=30)
    a = p.parse_args(argv)
    if a.cmd == "gc":
        for d in gc(a.keep or [os.path.join(ROOT, "tools.lock")], a.days):
            print("removed %s" % d)
        return 0
    found, error = ensure(a.install, say=text_say())
    for name, value in sorted(environment({n: f for n, f in found.items() if f}).items()):
        print("export %s=%s" % (name, shlex.quote(value)))
    if error:
        print(error, file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
