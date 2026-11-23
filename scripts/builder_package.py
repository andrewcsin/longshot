"""The Windows Longshot Builder's release zip (docs/dev/reference/releases.md), made in CI (.forgejo/workflows/release.yml, ci.yml). No game
data is involved. Python's standard library only.

    python -I scripts/builder_package.py llvm-mingw <folder> [--name] [--host windows|linux]
        llvm-mingw (its SHA-256 checked) unpacked into <folder>; prints its folder. --name: only its folder's name (a cache
        key). --host (default: this system): windows is tools.lock's, the one players get; linux is the same release's Linux
        build (LINUX_LLVM_MINGW below), which the release's Windows files are made with on the Linux runner
    python -I scripts/builder_package.py package <out folder> --publish <dotnet publish folder> --setup <setup exe>
            --longshot-build <longshot-build.exe> [--third-party-objects <folder>] [--renhdrum <dll>]
        the builder's folder, LongshotBuilder\\ in the zip: the published builder, the setup (a game folder's longshot.exe:
        longshot-build copies it there), LICENSE, and under tools\\ the tree longshot-build builds the game from
        (rust/README.md, layout::tree_root): bin\\longshot-build.exe (scripts/longshot_build.py build --target windows,
        checked as a player's PC needs it), the tracked host, gpu and third_party, the play profiles (assets/profiles/),
        the logo (assets/longshot.png), the button prompts' own pictures (assets/prompt_faces/), the exe's icon
        (builder/setup/longshot.ico) and the pipeline state lists (assets/pipeline_states/, which must hold some). No
        Python and none of tools.lock's tools: the setup or the launcher adds those on the player's PC.
        --third-party-objects: the third-party code's objects (longshot-build compile --third-party-objects, with
        llvm-mingw and tools.lock's cpm), as tools\\third_party_objects, which a player's build takes instead of compiling
        them. --renhdrum: renhdrum.dll (scripts/renhdrum.py build), as tools\\third_party\\renhdrum\\renhdrum.dll, which a
        player's build places beside the game for the controllers RenHDrum plays (host/vibration.h)
    python -I scripts/builder_package.py zip <package folder> <version> --setup <setup exe> --out <zip>
        LongshotBuilder-<version>-windows-x64.zip: LongshotBuilder.exe (the setup), LongshotBuilder\\ (the package),
        tools.lock, VERSION and recomplauncher.json (RecompLauncher reads it at the top, as it is). Deterministic: the
        same files give the same bytes
"""
import argparse
import glob
import os
import shutil
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))   # (python -I leaves the script's folder off the path)
import helpers  # noqa: E402
import tools  # noqa: E402
from helpers import ROOT  # noqa: E402


# llvm-mingw's Linux build, the same release as tools.lock's (tests/test_windows_on_linux.py keeps the two the same): CI has no
# Windows runner (docs/dev/reference/ci.md), so the setup, the Windows Vulkan back end and dav1d are compiled on Linux with it.
# (version, folder in the archive, SHA-256, size, URL), as a tools.lock line has them
LINUX_LLVM_MINGW = ("20261104", "llvm-mingw-20261104-ucrt-ubuntu-22.04-x86_64",
                    "919380403de87dca3c581c2053230cd298af5e891286628ba0613b7fed370926", 84104244,
                    "https://github.com/mstorsjo/llvm-mingw/releases/download/20261104/"
                    "llvm-mingw-20261104-ucrt-ubuntu-22.04-x86_64.tar.xz")


def llvm_mingw(a):
    if a.host == "windows":
        t = tools.named(tools.load(), "llvm-mingw")
    else:
        version, prefix, sha256, size, url = LINUX_LLVM_MINGW
        t = tools.Tool("llvm-mingw", version, "linux-x64", sha256, size, "-", prefix, [url])
    if a.name:
        print(t.prefix)
        return 0
    folder = os.path.join(a.folder, t.prefix)
    clang = os.path.join(folder, "bin", "clang.exe" if a.host == "windows" else "clang")
    if not os.path.isfile(clang):
        helpers.extract(tools.fetch(t, os.path.join(a.folder, ".cache")), a.folder)   # (its size and SHA-256 checked)
    print(folder)
    return 0


def tracked(*paths):
    return helpers.git_files(*paths, root=ROOT)


def copy(src, dst):
    os.makedirs(os.path.dirname(dst), exist_ok=True)
    shutil.copyfile(src, dst)


# (the tree longshot-build reads, under tools\: the game's sources and what the finish's assets are made from)
TREE = ("gpu", "host", "third_party", "assets/profiles", "assets/longshot.png", "assets/prompt_faces",
        "builder/setup/longshot.ico")


def package(a):
    out = os.path.abspath(a.out)
    if os.path.exists(out):
        shutil.rmtree(out)
    shutil.copytree(a.publish, out)
    copy(a.setup, os.path.join(out, "LongshotBuilder-Setup.exe"))   # (a game folder's longshot.exe: longshot-build copies it there)
    copy(os.path.join(ROOT, "LICENSE"), os.path.join(out, "LICENSE"))
    dest = os.path.join(out, "tools")
    for f in tracked(*TREE):
        copy(os.path.join(ROOT, f), os.path.join(dest, *f.split("/")))
    if state_list(dest) != 0:
        return 1
    exe = getattr(a, "longshot_build", None)
    if exe:   # (scripts/longshot_build.py build --target windows: in bin\, the tree above it, as layout::tree_root looks)
        import longshot_build
        with open(exe, "rb") as f:
            bad = longshot_build.problems(f.read(), "windows")
        if bad:
            print("error: %s: %s" % (exe, "; ".join(bad)), file=sys.stderr)
            return 1
        copy(exe, os.path.join(dest, "bin", "longshot-build.exe"))
    objects = getattr(a, "third_party_objects", None)
    if objects:   # (longshot-build's set, build-compile's prebuilt.rs: found by their keys alone, so a set that does not fit is not used)
        if not os.path.isfile(os.path.join(objects, "set.json")):
            print("error: %s has no set.json (longshot-build compile --third-party-objects)" % objects, file=sys.stderr)
            return 1
        shutil.copytree(objects, os.path.join(dest, "third_party_objects"))
    dll = getattr(a, "renhdrum", None)
    if dll:   # (scripts/renhdrum.py build: where longshot-build looks for it, as in a checkout)
        import renhdrum
        with open(dll, "rb") as f:
            bad = renhdrum.problems(f.read(), "windows")   # (a Linux library under the name: a "Bad Image" box on Windows)
        if bad:
            print("error: %s: %s" % (dll, "; ".join(bad)), file=sys.stderr)
            return 1
        copy(dll, os.path.join(dest, "third_party", "renhdrum", "renhdrum.dll"))
    print("package folder: %s" % out)
    return 0


def state_list(tools):
    """The pipeline state lists a release ships (assets/pipeline_states/: the tour's list, the contributed ones and their
    notes), into tools/ at the same path: longshot-build merges them beside the game (build-assets). Required: without them
    a new install's first field load is drawn white for seconds while its pipelines compile. 1, with the reason, when
    there are none"""
    src = os.path.join(ROOT, "assets", "pipeline_states")
    lists = sorted(glob.glob(os.path.join(src, "**", "*.bin.xz"), recursive=True))
    if not lists:
        print("error: %s holds no pipeline state list (*.bin.xz): a release ships them" % src, file=sys.stderr)
        return 1
    dst = os.path.join(tools, "assets", "pipeline_states")
    shutil.rmtree(dst, ignore_errors=True)
    shutil.copytree(src, dst)
    print("the pipeline state lists: %d" % len(lists))
    return 0


def make_zip(package_dir, version, setup, out):
    entries = {"LongshotBuilder.exe": setup, "tools.lock": os.path.join(ROOT, "tools.lock"),
               "recomplauncher.json": os.path.join(ROOT, "recomplauncher.json"), "VERSION": (version + "\n").encode(),
               # (the release again where the builder and the game read it: Runner.cs's Version, build-compile's
               # version.rs release(), and through them the game folder's longshot_version.txt and longshot_log.txt's first line)
               "LongshotBuilder/tools/version.txt": (version + "\n").encode()}
    entries.update(("LongshotBuilder/" + rel, full) for rel, full in helpers.walk_files(package_dir))
    helpers.write_zip(out, entries)
    print("%s: %d files, %d MB" % (out, len(entries), os.path.getsize(out) >> 20))
    return 0


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = p.add_subparsers(dest="cmd", required=True)
    s = sub.add_parser("llvm-mingw")
    s.add_argument("folder", nargs="?", default="")
    s.add_argument("--name", action="store_true")
    s.add_argument("--host", choices=("windows", "linux"), default="windows" if os.name == "nt" else "linux")
    s = sub.add_parser("package")
    s.add_argument("out")
    s.add_argument("--publish", required=True)
    s.add_argument("--setup", required=True)
    s.add_argument("--longshot-build", required=True)
    s.add_argument("--third-party-objects")
    s.add_argument("--renhdrum")
    s = sub.add_parser("zip")
    s.add_argument("package")
    s.add_argument("version")
    s.add_argument("--setup", required=True)
    s.add_argument("--out", required=True)
    a = p.parse_args()
    if a.cmd == "zip":
        return make_zip(a.package, a.version, a.setup, a.out)
    return {"llvm-mingw": llvm_mingw, "package": package}[a.cmd](a)


if __name__ == "__main__":
    sys.exit(main())
