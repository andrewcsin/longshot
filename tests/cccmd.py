"""The C compiler a game-free check builds its fixture with, as a command (a list of arguments): --cc, else $CC, else on
Windows the configured llvm-mingw's clang (LONGSHOT_MINGW: tests/run_all.py sets it to the clone's folder), else clang,
gcc or cc on PATH. A value that names an existing file is one program, spaces in its path included; any other value is
split as a shell would split it (CC='ccache gcc'), its first word looked up on PATH.

    from cccmd import c_compiler   (tests/ on sys.path: python -I leaves it off)
    cc = c_compiler(args.cc, "test_name")   # ["clang"] or ["ccache", "gcc"] ...
"""
import os
import shlex
import shutil


def c_compiler(given, who):
    """The compiler command for --cc `given` (None: not passed); `who` names the check in the message when there is none"""
    for value in (given, os.environ.get("CC")):
        if not value or not value.strip():
            continue
        if os.path.isfile(value):
            return [value]
        words = shlex.split(value)
        return [shutil.which(words[0]) or words[0]] + words[1:]
    mingw = os.environ.get("LONGSHOT_MINGW", "") if os.name == "nt" else ""
    if mingw and os.path.isfile(os.path.join(mingw, "bin", "clang.exe")):
        return [os.path.join(mingw, "bin", "clang.exe")]
    for name in ("clang", "gcc", "cc"):
        if shutil.which(name):
            return [shutil.which(name)]
    raise SystemExit("%s: no C compiler (pass --cc or set CC)" % who)
