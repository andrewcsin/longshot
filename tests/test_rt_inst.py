"""The ray tracing scene's persistent instance store (RX_VK_RT_PERSIST; gpu/vk/rt_inst_policy.h): its logic built as C++ and run (tests/test_rt_inst.cpp: slots, the rows written, reuse after
a release, near duplicates, hiding by the camera's draws, the bottom level that changes, the rows that grow), and that vk_rt_scene.cpp, the tables and the docs have the hooks and the switch.
No game, GPU or Vulkan.

python -I -B tests/test_rt_inst.py [--cxx g++]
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
        exe = Path(tmp) / "test_rt_inst.exe"
        r = subprocess.run([args.cxx, "-std=c++20", "-Wall", "-Wextra", "-Werror", "-O1", str(ROOT / "tests" / "test_rt_inst.cpp"), "-o", str(exe)],
                           stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
        need(not r.returncode, "test_rt_inst.cpp did not build:\n" + r.stdout)
        r = subprocess.run([str(exe)], stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
        need(not r.returncode and "ok" in r.stdout.split(), "test_rt_inst.cpp failed:\n" + r.stderr + r.stdout)

    scene = (VK / "vk_rt_scene.cpp").read_text(encoding="utf-8")
    for want in ('#include "vk_rt_inst.h"', '#include "vk_rt_scene_inst.inc"', "inst::frame_begin(frame", "inst::upload(cmd, S.instances", "inst_check(S, frame, own_now, near_dedupe)",
                 "T.hide_for(h, nr, near_dedupe)", "T.alloc(h, inst::near_of", "T.alloc(it->first", "inst::store().bottom_changed(&b, true)", "inst::gap()", "inst::store().pinned(",
                 "inst::frame_end(dyn)", "T.settle()", "RX_VK_RT_KEEP_BOUND", "RX_VK_RT_KEEP_AGE", "kDormant", "inst::report()", "put_slot = n.inst - 1"):
        need(want in scene, "vk_rt_scene.cpp has " + want)
    need("RX_VK_RT_HIT is on" not in scene and "RX_VK_RT_SCENE_BIG, _LEAVE or _WHO is on, or the control file has a leave rule" in scene and "RX_VK_RT_DEBUG is on" in scene, "what keeps the store off is named: the debug views and the lists by number, no longer the hit records")
    need("!hrec::keep_row(s, frame)) T.make_urgent(s);" in scene and "hrec::place(row," in scene and "inst_base + static_cast<uint32_t>(instances.size() - 1), md.key" in scene, "the records are kept on their turn and placed by the instance's row")
    hrec = (VK / "vk_rt_hitrec.cpp").read_text(encoding="utf-8")
    need("inst::kept_rows()" in hrec and "inst::table_runs(&all)" in hrec and "gpu_pools_generation()" in hrec and "recipe::use_raw(m.entry, m.gen, frame)" in hrec and "bindless::touch(slots[i], frame, m.slots[i]" in hrec and "lit->second.frame = frame" in hrec,
         "hrec keeps the store's rows, writes the ones that changed and looks after what a record names")
    need("inst::store().material_changed(geo)" in hrec, "a lit draw that changes what a geometry's records are made of tells the store")
    inst_cpp = (VK / "vk_rt_inst.cpp").read_text(encoding="utf-8")
    need("RX_VK_RT_PERSIST" in inst_cpp and '"check"' in inst_cpp, "the switch is 0, 1 or check")
    need("if (!e || !*e) return Mode::kOn;" in inst_cpp and "the instance store is off (RX_VK_RT_PERSIST=0)" in inst_cpp, "on by default, and the log says which path runs")
    need("static_work" in scene and "T.statics_work(frame, persist_check, static_work)" in scene and "release_logged(inst::kStatic" in scene and "release_logged(inst::kRemembered" in (VK / "vk_rt_inst.cpp").read_text(encoding="utf-8") + scene, "the casters by lists, the let-gos said")
    hit = (VK / "vk_rt_hit.cpp").read_text(encoding="utf-8")
    need("inst::stable()" in hit and "inst::table_runs(&all)" in hit, "rt::hit keeps the store's rows and writes the ones that changed")
    ax = (VK / "vk_rt_alphax.cpp").read_text(encoding="utf-8")
    need("inst::stable()" in ax and "inst::table_runs(&all)" in ax and "void clear(uint32_t instance)" in ax, "the exact test's records do the same")
    docs = (ROOT / "docs" / "ray-tracing.md").read_text(encoding="utf-8")
    need("`RX_VK_RT_PERSIST=0\\|1\\|check`" in docs and "vk: rt inst:" in docs, "docs/ray-tracing.md says the switch and the line")
    print("ok: test_rt_inst")


if __name__ == "__main__":
    main()
