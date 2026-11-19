"""Checks the BYML writer (host/oot_byml_write.c) against the game's own files: each file is read, copied into a tree and written
again, and must come out as the same bytes. It reads the game's romfs folder (read only) and writes nothing of it anywhere: the harness
and the compiled program live in a temporary folder that is deleted at the end, and the only output is the counts and the names of
the files that differ (so keep that output local: it names the game's files).

    python -I scripts/byml_write_check.py <romfs folder> [--cc clang]

It skips (exit 0, one line) when the folder is not there. The files it takes: every file of System/GameGraphics/LocationalLightRigGroupSetting
and LocationalLightScenePlacement (the two the feed adds to), and, as a wider look, the rig settings, the placed settings, the lists and
the world parameters. Files with shared sub-containers (some GameBancParam, world parameter and amplifier files) are written without the sharing and
come out larger: they are listed, and they do not fail the check (the two files the feed adds to do).
"""
import argparse
import os
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
HOST = ROOT / "host"

GROUPS = [
    ("rig group files", "System/GameGraphics/LocationalLightRigGroupSetting"),
    ("scene placement files", "System/GameGraphics/LocationalLightScenePlacement"),
    ("rig spot settings", "System/GameGraphics/LocationalLightRigSpotSetting"),
    ("rig point settings", "System/GameGraphics/LocationalLightRigPointSetting"),
    ("rig amplifier settings", "System/GameGraphics/LocationalLightRigAmplifierSetting"),
    ("placed spot settings", "System/GameGraphics/LocationalLightSpotSetting"),
    ("placed point settings", "System/GameGraphics/LocationalLightPointSetting"),
    ("rig lists", "System/GameGraphics/LocationalLightRigSettingList"),
    ("world parameters", "WorldMgr/WorldParam"),
    ("scene settings (GameBancParam)", "Banc/GameBancParam"),
]

HARNESS = r'''
#include "oot_byml_write.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
int main(int argc, char **argv) {
    int same = 0, differ = 0, refused = 0;
    for (int i = 1; i < argc; i++) {
        FILE *f = fopen(argv[i], "rb");
        if (!f) { printf("? %s\n", argv[i]); continue; }
        fseek(f, 0, SEEK_END); size_t n = (size_t)ftell(f); fseek(f, 0, SEEK_SET);
        uint8_t *d = malloc(n); if (fread(d, 1, n, f) != n) return 2; fclose(f);
        Byml b; BymlW *w = bymlw_new(); size_t m = 0;
        BymlWNode *root = byml_open(&b, d, n) ? bymlw_import(w, &b, byml_root(&b)) : NULL;
        uint8_t *out = root ? bymlw_write(root, &m) : NULL;
        if (!out) { refused++; printf("refused %s\n", argv[i]); }
        else if (m == n && !memcmp(out, d, n)) same++;
        else { differ++; printf("differs %s (%zu bytes, written %zu)\n", argv[i], n, m); }
        free(out); bymlw_free(w); free(d);
    }
    printf("TOTAL same %d differ %d refused %d\n", same, differ, refused);
    return 0;
}
'''


def find_cc(want):
    if want:
        return want
    mingw = os.environ.get("LONGSHOT_MINGW")
    for cand in ([os.path.join(mingw, "bin", "clang")] if mingw else []) + ["clang", "gcc", "cc"]:
        if shutil.which(cand):
            return cand
    return None


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("romfs")
    p.add_argument("--cc", default=None)
    a = p.parse_args()
    romfs = Path(a.romfs)
    if not (romfs / "System" / "GameGraphics").is_dir():
        print("skipped: no game files at %s" % romfs)
        return 0
    cc = find_cc(a.cc)
    if not cc:
        print("skipped: no C compiler")
        return 0
    failed = False
    with tempfile.TemporaryDirectory(prefix="byml-write-check-") as d:
        tmp = Path(d)
        (tmp / "check.c").write_text(HARNESS, encoding="utf-8")
        exe = tmp / ("check.exe" if os.name == "nt" else "check")
        r = subprocess.run([cc, "-std=c11", "-O1", "-I", str(HOST), str(tmp / "check.c"), str(HOST / "oot_byml_write.c"), str(HOST / "oot_byml.c"),
                            "-o", str(exe)], capture_output=True, text=True)
        if r.returncode:
            print(r.stderr)
            return 1
        for title, rel in GROUPS:
            files = sorted(str(f) for f in (romfs / rel).glob("*.bgyml"))
            if not files:
                print("%-34s none" % title)
                continue
            out = subprocess.run([str(exe)] + files, capture_output=True, text=True).stdout.splitlines()
            total = out[-1].split()
            same, differ, refused = int(total[2]), int(total[4]), int(total[6])
            print("%-34s %3d files: %3d the same bytes, %3d differ, %3d refused" % (title, len(files), same, differ, refused))
            for line in out[:-1][:5]:
                print("    " + line)
            if rel.endswith(("RigGroupSetting", "ScenePlacement")) and (differ or refused):
                failed = True
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
