"""host/nn_audio.c's OpenAudioRenderer and its renderer thread: a CreateThread that returns NULL must not leave an
auto-cleared audio event registered with no thread to signal it. The HLE is cut out of the source and built with a stub
CreateThread that fails; the check asserts the failure Result, a cleared event and handle, renderer_thread NULL for a later
retry, and one attempt. No audio device, no game.

Needs a C compiler only. The source is read for the checked creation.

python -I -B tests/test_audio_renderer_start.py [--cc gcc]
"""
import argparse
import subprocess
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from srccut import block   # noqa: E402

RUN_ALL_ARGS = ["--cc", "gcc"]

ROOT = Path(__file__).resolve().parents[1]
SOURCE = "host/nn_audio.c"
HLE = "HLE(_ZN2nn5audio17OpenAudioRenderer"
DECLS = ("static uint64_t renderer_event;", "static volatile int renderer_running;", "static HANDLE renderer_thread;")


def cut_source():
    text = (ROOT / SOURCE).read_text(encoding="utf-8")
    decls = "\n".join(line for line in text.splitlines() if line.strip() in DECLS)
    missing = [d for d in DECLS if d not in decls]
    if missing:
        raise SystemExit("FAIL: %s no longer declares %s" % (SOURCE, ", ".join(missing)))
    fn = block(text, HLE, where=SOURCE)
    if "renderer_thread = CreateThread" not in fn or "if (!renderer_thread)" not in fn:
        raise SystemExit("FAIL: %s: the renderer thread's creation is not checked" % SOURCE)
    return decls + "\n" + fn + "\n"


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--cc", default="gcc")
    a = p.parse_args()
    with tempfile.TemporaryDirectory(prefix="audio-renderer-") as tmp:
        tmp = Path(tmp)
        (tmp / "cut.c").write_text(cut_source(), encoding="utf-8")
        exe = tmp / "audio_renderer_test"
        build = subprocess.run([a.cc, "-std=c11", "-O1", "-g", "-Wall", "-Wextra", "-Werror", "-I", str(tmp),
                                str(ROOT / "tests" / "audio_renderer_start_test.c"), "-o", str(exe)],
                               text=True, capture_output=True)
        if build.returncode:
            print(build.stdout, end="", file=sys.stderr)
            print(build.stderr, end="", file=sys.stderr)
            return 1
        run = subprocess.run([str(exe)], text=True, capture_output=True, timeout=30)
        print(run.stdout, end="")
        print(run.stderr, end="", file=sys.stderr)
        return run.returncode


if __name__ == "__main__":
    sys.exit(main())
