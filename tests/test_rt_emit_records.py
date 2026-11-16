"""The instance records of a particle system's draw, found from the vertex stage's own reads (gpu/vk/rt_emit_records.h, used by gpu/vk/vk_rt_emit.cpp): the pure part built as C++
and run on a vertex module made in the test (tests/test_rt_emit_records.cpp: the layout from the stage's reads alone, another stride, the refusals, the run with real blocks, the
place of an instance, the lines), and that the census keeps the promises of its documentation: the reader has no Vulkan in it, the census finds the blocks from the program and not
from their sizes, and the records, the layout and the particle rule are written down. No game, GPU or Vulkan.

python -I -B tests/test_rt_emit_records.py [--cxx g++]
"""
import argparse
import re
import subprocess
import tempfile
from pathlib import Path

RUN_ALL_ARGS = ["--cxx", "{cxx}"]

ROOT = Path(__file__).resolve().parents[1]
VK = ROOT / "gpu" / "vk"


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cxx", default="g++")
    args = parser.parse_args()

    with tempfile.TemporaryDirectory() as tmp:
        exe = Path(tmp) / "test_rt_emit_records.exe"
        r = subprocess.run([args.cxx, "-std=c++20", "-Wall", "-Wextra", "-Werror", "-O1", "-I", str(VK), str(ROOT / "tests" / "test_rt_emit_records.cpp"), "-o", str(exe)],
                           stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
        if r.returncode:
            raise SystemExit("test_rt_emit_records.cpp did not build:\n" + r.stdout)
        r = subprocess.run([str(exe)], stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
        if r.returncode or "ok" not in r.stdout.split():
            raise SystemExit("test_rt_emit_records.cpp failed:\n" + r.stderr + r.stdout)

    header = (VK / "rt_emit_records.h").read_text(encoding="utf-8")
    for inc in re.findall(r'#include [<"]([^>"]+)[>"]', header):
        if inc.startswith("vk") or "vulkan" in inc:
            raise SystemExit("rt_emit_records.h includes %s: the pure part must not see Vulkan" % inc)
    for need_text in ("bool particle() const { return ok && !draw.empty(); }", "int matrix_block() const", "inline bool place_of("):
        if need_text not in header:
            raise SystemExit("rt_emit_records.h lost " + need_text)

    part = (VK / "vk_rt_emit.cpp").read_text(encoding="utf-8")
    records = part[part.index("void records_note("):part.index("/// The draws under the picture points")]
    for need_text in ("v->run(env, instance, base, t)", "rt_emit_records::describe(m)", "rt_emit_records::place_of(m, env, rec, bytes, place, &how)", "m.record_stride", "rt_emit::format_record(frame, p.key, instance, index, words, bytes / 4, text)"):
        if need_text not in records:
            raise SystemExit("vk_rt_emit.cpp: records_note lost " + need_text)
    if "% rt_emit::kRecordStride" in part or "kRecordStride" in part:
        raise SystemExit("vk_rt_emit.cpp: the record block is told by a size again, not by what the stage reads")
    draw = part[part.index("void draw(const NvnState& s, const Program& p, const DrawArgs& d, const DrawTargets& at) {"):]
    for need_text in ("vertex->map().particle()", "S.report.particles += particle ? 1u : 0u", "l.particle = particle"):
        if need_text not in draw:
            raise SystemExit("vk_rt_emit.cpp: draw() lost " + need_text)

    docs = (ROOT / "docs" / "ray-tracing.md").read_text(encoding="utf-8")
    for word in ("vk: rt emit: records", "particle=1", "rt_emit_records.h"):
        if word not in docs:
            raise SystemExit("docs/ray-tracing.md does not describe " + word)
    print("PASS rt emit records: the layout from the vertex stage's own reads (table, records, a clock, the matrix), the run with real blocks, the lines, the census keeps to it, documented")


if __name__ == "__main__":
    main()
