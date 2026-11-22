"""Game-free: the renderer asks the host (MkwVkHost, gpu/vk/vk_api.h) for a function only from the version that added it,
and copies only what the host's version has. Reads source text only.

- Each function's version is read from gpu/vk/vk_api.h: a comment that starts "(version N" or "Version N:" opens version
  N's functions, up to the next such comment; those before the first are version 14's (the oldest host taken).
- Every gate in gpu/vk/ of the form `host->version >= N && host->f` or `host->version < N || !host->f` names the version f
  arrived in or a later one: an older N lets a host of that older version, whose table ends before f, be read past its
  end. (A comment the check does not read as a version's start only makes a function look older: never a false pass.)
- mkwvk_init's copy of the host's table (gpu/vk/vk_main.cpp) has a step for every version from 41 on, `h->version < V ?
  offsetof(MkwVkHost, <V's first function>)`, so a host of V-1 is never copied past its own end. (2026-11-22: the gates
  said 37 for version 45's functions, and a host of 41 to 44 had the 45 block copied from past its struct's end.)

    python -I -B tests/test_host_version_gates.py
"""
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
VK = ROOT / "gpu" / "vk"
OPENS = re.compile(r"^\s*/\*\s*(?:\(version (\d+)|Version (\d+):)")
FIELD = re.compile(r"\(\*(\w+)\)\s*\(")
GATE_GE = re.compile(r"\b(?:host|h)->version >= (\d+) && (?:host|h)->(\w+)")
GATE_LT = re.compile(r"\b(?:host|h)->version < (\d+) \|\| !(?:host|h)->(\w+)")
STEP = re.compile(r"h->version < (\d+) \? offsetof\(MkwVkHost, (\w+)\)")


def versions():
    api = (VK / "vk_api.h").read_text(encoding="utf-8")
    body = api[api.index("typedef struct MkwVkHost {"):api.index("} MkwVkHost;")]
    out, first, at = {}, {}, 14
    for line in body.splitlines():
        m = OPENS.match(line)
        if m:
            at = int(m.group(1) or m.group(2))
        f = FIELD.search(line)
        if f and not line.lstrip().startswith(("/*", "*")):
            out[f.group(1)] = at
            first.setdefault(at, f.group(1))
    return out, first


def main():
    of, first = versions()
    newest = max(of.values())
    bad = []
    if of.get("mod_code") != 45 or of.get("mods_snapshot") != 46 or of.get("output_preview_request") != 41:
        bad.append("gpu/vk/vk_api.h: the versions were not read as they are (mod_code %s, mods_snapshot %s): the check wants "
                   "updating" % (of.get("mod_code"), of.get("mods_snapshot")))
    gates = 0
    for path in sorted(VK.rglob("*.cpp")) + sorted(VK.rglob("*.h")):
        text = path.read_text(encoding="utf-8", errors="replace")
        for rx in (GATE_GE, GATE_LT):
            for m in rx.finditer(text):
                n, f = int(m.group(1)), m.group(2)
                if f not in of:
                    continue
                gates += 1
                if n < of[f]:   # (a later version is a gate on a change of meaning: never past the table's end)
                    line = text.count("\n", 0, m.start()) + 1
                    bad.append("%s:%d: %s is version %d's, gated on the older %d" % (path.relative_to(ROOT).as_posix(), line, f,
                                                                           of[f], n))
    main_cpp = (VK / "vk_main.cpp").read_text(encoding="utf-8")
    steps = {int(v): f for v, f in STEP.findall(main_cpp)}
    for v in range(41, newest + 1):
        if v not in first:
            continue
        if steps.get(v) != first[v]:
            bad.append("gpu/vk/vk_main.cpp: no step h->version < %d ? offsetof(MkwVkHost, %s) in the host's copy (it has %s)"
                       % (v, first[v], steps.get(v)))
    if bad:
        print("FAIL:\n  " + "\n  ".join(bad))
        return 1
    print("PASS: %d gates name their function's version; the host's copy steps at every version from 41 to %d" % (gates, newest))
    return 0


if __name__ == "__main__":
    sys.exit(main())
