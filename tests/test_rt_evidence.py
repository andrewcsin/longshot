"""The opening evidence's table (gpu/vk/rt_emit_evidence.h) fed the hall's stream of draws (tests/test_rt_evidence.cpp): one lookup a draw once seen, at most 48 new geometries a frame, every window-sized
geometry measured though the windows come last, 32 lanes at most, a refused geometry asked again after 900 frames; and that pane_draw asks the table (the hooks are where the design says).

python -I -B tests/test_rt_evidence.py [--cxx g++]
"""
import argparse
import subprocess
import tempfile
from pathlib import Path

RUN_ALL_ARGS = ["--cxx", "{cxx}"]
ROOT = Path(__file__).resolve().parents[1]
VK = ROOT / "gpu" / "vk"


def need(ok, why):
    if not ok:
        raise SystemExit("FAIL: " + why)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cxx", default="g++")
    args = parser.parse_args()
    with tempfile.TemporaryDirectory() as tmp:
        exe = Path(tmp) / "t.exe"
        r = subprocess.run([args.cxx, "-std=c++20", "-Wall", "-Wextra", "-Werror", "-O1", str(ROOT / "tests" / "test_rt_evidence.cpp"), "-o", str(exe)], stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
        need(not r.returncode, "test_rt_evidence.cpp did not build:\n" + r.stdout)
        r = subprocess.run([str(exe)], stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
        need(not r.returncode and "ok" in r.stdout.split(), "test_rt_evidence.cpp failed:\n%s%s" % (r.stderr, r.stdout))
        print(r.stdout.strip().splitlines()[0])
    em = (VK / "vk_rt_emitters.cpp").read_text(encoding="utf-8")
    need('#include "rt_emit_evidence.h"' in em and "rt_evidence::Table evidence;" in em and "O.evidence.ask(gh, static_cast<uint32_t>(d.count), now)" in em, "pane_draw asks the table with one lookup before anything is read of the draw")
    need("S.evidence.no_window(ghash)" in em and "S.evidence.lane(ghash, frame)" in em and "S.evidence.not_sky(ghash, frame)" in em and "S.islands.clear(), S.evidence.clear();" in em, "the table learns the island search, the lanes, the sky's verdict, and is cleared with the islands")
    need("S.glass_epoch != glass::epoch()" in em, "the island cache follows what is glass")
    need("rt_evidence::decide({pd.surface.area, pd.surface.tris, pd.pane_flat}, !by_evidence, measured_behind, sky_behind)" in em and "rt_evidence::sky_like(behind_now.rgb, S.picture_level)" in em and "rt_evidence::opening_island(" in em and "kGlassPaneAreaMax" not in em.split("void pane_draw(")[1].split("}  // namespace")[0], "pane_draw decides an island by the picture (rt_evidence::decide), not by the pane size caps")
    print("ok")


if __name__ == "__main__":
    main()
