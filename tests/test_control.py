"""The control bridge (host/control.c) against a fake game, over its real transport: tests/control_test.c is built with
host/control.c (HOS_CONTROL_NO_GAME: no game behind it) and drives it as a client. Valid commands, malformed JSON, unknown
commands, oversized lines, clients that disconnect mid-command or never read, too many clients, the socket's mode, a file
in the way (Linux) or the pipe's name and DACL (Windows), quit, relaunch (refused by a game that cannot, and the
socket let go of before the game's relaunch runs), the overlay panel (its text rules; its limits, expiry and owner over the
socket), the shipped client (scripts/longshot_ctl.py) sending overlay text, with a character past U+FFFF, to the real bridge,
and guest memory at each HOS_CONTROL_MEM level. Linux drives the Unix socket, Windows the named pipe.

python -I -B tests/test_control.py [--cc gcc] [--source-root OTHER_CHECKOUT]
"""
import argparse
import os
import subprocess
import sys
import tempfile
import time
from pathlib import Path

RUN_ALL_ARGS = ["--cc", "gcc"]

ROOT = Path(__file__).resolve().parents[1]


def shipped_client_case(exe, tmp, client):
    """The shipped client against the real bridge (control_test <folder> overlayserve, a renderer that writes down the text its
    hook is given): overlay text reaches the hook as the text that was typed, with a character past U+FFFF as one UTF-8
    character (the client sent it as a surrogate pair's two escapes once, and the bridge refuses those), and an argument that
    is not text is refused by the bridge with an error, not by the client with a traceback"""
    folder = tempfile.mkdtemp(dir=tmp)
    server = subprocess.Popen([exe, folder, "overlayserve"], stdout=subprocess.PIPE, text=True)
    try:
        ready = server.stdout.readline().split()
        if len(ready) != 2 or ready[0] != "ready":
            print("FAIL: control_test overlayserve did not say it was ready: %r" % ready, file=sys.stderr)
            return 1
        log = Path(folder) / "overlay.log"

        def calls():
            return log.read_text(encoding="ascii").splitlines() if log.exists() else []

        def overlay(*lines):   # (as a player runs it: UTF-8 arguments; the panel goes with the client's connection, 0.3 s)
            args = [sys.executable, "-I", "-B", "-X", "utf8", str(client), "--sock", ready[1], "overlay", "--seconds", "0.3"]
            try:
                return subprocess.run(args + [t if isinstance(t, bytes) else t.encode("utf-8") for t in lines],
                                      capture_output=True, text=True, timeout=30)
            except subprocess.TimeoutExpired:   # (the bridge did not answer: its line was not one it could read)
                return subprocess.CompletedProcess(args, -1, "", "the client got no answer in 30 s")

        for lines in (("hello \U0001F600",), ("caf\u00e9 \u2192 \U0001F600", "\U0001D11E and \U0001F1E6")):
            before = len(calls())
            r = overlay(*lines)
            want = ["overlay " + "\n".join(lines).encode("utf-8").hex(), "overlay "]   # (the text, then the panel cleared with its client)
            for _ in range(500):
                if calls()[before:] == want:
                    break
                time.sleep(0.01)
            if r.returncode or calls()[before:] != want:
                print("FAIL: the client's overlay %r: exit %d, stdout %r, stderr %r; the renderer's hook was given %r, wanted %r"
                      % (lines, r.returncode, r.stdout, r.stderr, calls()[before:], want), file=sys.stderr)
                return 1
        print("PASS: the shipped client's overlay text, with characters past U+FFFF, reaches the renderer's hook as the text typed")

        if os.name != "nt":   # (a byte that is not UTF-8 in an argument: Windows' arguments are UTF-16, and have none)
            before = len(calls())
            r = overlay(b"bad \xff here")
            time.sleep(0.3)
            if r.returncode != 1 or "bad_request" not in r.stderr or "Traceback" in r.stderr or len(calls()) != before:
                print("FAIL: the client's overlay of a byte that is not UTF-8: exit %d, stderr %r, %d calls to the hook (wanted exit 1, "
                      "the bridge's bad_request, no traceback, none)" % (r.returncode, r.stderr, len(calls()) - before),
                      file=sys.stderr)
                return 1
            print("PASS: the shipped client's overlay of a byte that is not UTF-8 is refused by the bridge, not by the client")
        return 0
    finally:
        server.kill()
        server.wait()
        server.stdout.close()


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--cc", default="gcc")
    p.add_argument("--source-root", type=Path, default=ROOT,
                   help="compile the bridge and its header, and run the shipped client, from this checkout")
    a = p.parse_args()
    windows = os.name == "nt"
    # (Linux: a short folder, a Unix socket's path is at most 107 bytes: the temporary folder ($TMPDIR) when it is short
    # enough, else /tmp. Windows: the pipes are named after the process)
    short = windows or len(tempfile.gettempdir()) <= 48 or not os.path.isdir("/tmp")
    with tempfile.TemporaryDirectory(prefix="ctl-", dir=None if short else "/tmp") as tmp:
        exe = os.path.join(tmp, "control_test.exe" if windows else "control_test")
        libs = ["-ladvapi32"] if windows else ["-lpthread", "-lm"]
        warnings = ["-Wno-format-truncation"] if "clang" not in Path(a.cc).name else []
        subprocess.run([a.cc, "-std=c11", "-O1", "-g", "-Wall", "-Wextra", "-Werror", "-Wno-missing-field-initializers",
                        "-D_GNU_SOURCE", "-D_CRT_SECURE_NO_WARNINGS", "-DHOS_CONTROL_NO_GAME", "-I", str(a.source_root / "host"),
                        str(ROOT / "tests" / "control_test.c"), str(a.source_root / "host" / "control.c"), "-o", exe]
                       + warnings + libs, check=True)
        # (the general cases, quit, relaunch, the level and overlay-text units, and the memory cases at each HOS_CONTROL_MEM level)
        runs = [([], None), (["quit"], None), (["relaunch"], None), (["level"], None), (["overlay"], None),
                (["mem"], None), (["mem"], "ro"), (["mem"], "rw"), (["mem"], "bogus")]
        if windows:
            runs.append((["peersid"], None))   # (HOS_CONTROL_PEER_SID's check)
        for case, mem in runs:
            folder = tempfile.mkdtemp(dir=tmp)
            env = dict(os.environ)
            env.pop("HOS_CONTROL_MEM", None)
            env.pop("HOS_CONTROL_PEER_SID", None)
            if mem is not None:
                env["HOS_CONTROL_MEM"] = mem
            r = subprocess.run([exe, folder] + case, capture_output=True, text=True, timeout=180, env=env)
            print(r.stdout, end="")
            print(r.stderr, end="", file=sys.stderr)
            if r.returncode:
                label = " ".join(case) or "(the cases)"
                print("FAIL: control_test %s%s exited %d" % (label, " HOS_CONTROL_MEM=%s" % mem if mem else "", r.returncode),
                      file=sys.stderr)
                return 1
        return shipped_client_case(exe, tmp, a.source_root / "scripts" / "longshot_ctl.py")


if __name__ == "__main__":
    sys.exit(main())
