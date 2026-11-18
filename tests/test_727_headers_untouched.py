"""Every compiled-shader header that #727 committed is #727's bytes (the owner's rule: none of #727's *_spv.h is regenerated).

The base is the #727 commit this tree is built on, named once here. For each gpu/vk/shaders/*_spv.h and gpu/vk/host_shaders/*_spv.h that exists at BASE the file in the tree must be byte-identical to the
base's blob; a header that is not at BASE is ours (made by our own build scripts), which is fine by its name. Our variants of #727's shaders (the exact test, the blocker rule) are builds of their own
(rt_alpha_exact_build.sh: rt_ao_trace_rq_alpha_exact_comp, rt_ao_trace_rq_alpha_drop_comp, ...), selected by one marked hook line, never a change to #727's header. Skipped where git or the base commit is
not there. When the tree is synced with a newer #727, change BASE in the same commit.

python -I -B tests/test_727_headers_untouched.py
"""
import subprocess
import sys
from pathlib import Path

BASE = "19f973b0"   # (the #727 head of 2026-11-16 this tree is built on; the sync branch of 2026-11-18 moves it to 6468baf5)
ROOT = Path(__file__).resolve().parents[1]
FOLDERS = ("gpu/vk/shaders", "gpu/vk/host_shaders")
OURS = ("rt_ao_trace_rq_alpha_drop_comp_spv.h",)   # (headers that must exist, ours by name)


def git(*args, binary=False):
    r = subprocess.run(["git", "-C", str(ROOT)] + list(args), capture_output=True)
    return r.returncode, r.stdout if binary else r.stdout.decode("utf-8", "replace")


def main():
    try:
        code, _ = git("cat-file", "-e", BASE + "^{commit}")
    except OSError:
        print("skip: no git")
        return 0
    if code != 0:
        print("skip: the base commit %s is not in this checkout" % BASE)
        return 0
    bad, checked = [], 0
    for folder in FOLDERS:
        code, names = git("ls-tree", "-r", "--name-only", BASE, "--", folder)
        for name in names.split():
            if not name.endswith("_spv.h"):
                continue
            checked += 1
            path = ROOT / name
            _, blob = git("show", "%s:%s" % (BASE, name), binary=True)
            if not path.is_file():
                bad.append("%s is gone (it is #727's at %s)" % (name, BASE))
            elif path.read_bytes() != blob:
                bad.append("%s differs from #727's bytes at %s: a header of #727's is never regenerated; make our variant a build of its own" % (name, BASE))
    if checked < 100:
        bad.append("only %d headers of #727's found at %s" % (checked, BASE))
    for name in OURS:
        if not (ROOT / "gpu/vk/shaders" / name).is_file():
            bad.append("our header %s is missing" % name)
    if bad:
        for b in bad:
            print("FAIL: " + b)
        return 1
    print("ok: %d of #727's headers are its bytes at %s" % (checked, BASE))
    return 0


if __name__ == "__main__":
    sys.exit(main())
