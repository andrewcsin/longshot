"""The mesh fallback's draws through ProvokingFirst's rotation list, with MeshCountDraws' count draws and growing records area
(reports/2026-11-14-mesh-provoking.md). No game or GPU required.

On a device without provokingVertexLast (MoltenVK) a mesh fallback program that draws triangles and depends on the provoking vertex is
drawn indexed through a static list that puts each triangle's last corner first (ProvokingFirst). MeshCountDraws gives the fallback
count draws (maxDrawCount commands in the recording's arena, record i's covering the corners its workgroups took) and a records area
that grows past the first 64 MB. Now fallback_record decides the rotation after fallback_buffers_of: the list covers what the draw's
area holds (provoking::fallback_corners), growing past the first area's corners only within the renderer's allowance; only where it
covers fewer, the header's area word is what the list covers (provoking::fallback_area), so the epilogue cuts the rest and the census
counts it (an area whose last words hold less than a record is left whole: nothing is cut, run #32's 53,047 false cuts); a rotated
count draw's commands are VkDrawIndexedIndirectCommands, 20 bytes apart with a first instance of 0, drawn in draw()'s own loop at
fallback_draw_offset.

Runs tests/mesh_provoking_test.cpp with vk_draw.cpp's own code cut into it (FallbackRotation, fallback_record_count, fallback_record,
provoking_rotation, provoking_fallback, provoking_fallback_drawn, draw()'s fallback draw) against a model of the GPU: rotated against
unrotated, single and count draws of N > 1 records, grown areas, areas that are not a multiple of a record's words, the allowance
holding the list back. Then the same fixture with each of a set of mutations of that code (among them provoking-first's draw from
offset 0, the interim guard, a list sized to the first area, the whole area in the header, the area trimmed to the list's words
when nothing is cut): each must fail. Then the source: where the decision is made and drawn.

python -I -B tests/test_mesh_provoking.py --headers <Vulkan-Headers/include> [--cxx c++] [--tree <checkout>] [--no-mutants]
"""
import argparse
import subprocess
import tempfile
from pathlib import Path

RUN_ALL_ARGS = ["--cxx", "{cxx}", "--headers", "{vulkan_headers}"]

ROOT = Path(__file__).resolve().parents[1]

RECORD_COUNT = ("bool fallback_record_count(VkCommandBuffer cmd, Program& p, const DrawArgs& d, FallbackBuffers& f, "
                "const FallbackRotation& rot) {")
RECORD = "bool fallback_record(VkCommandBuffer cmd, Program& p, const DrawArgs& d) {"
DECIDE = "FallbackRotation provoking_fallback(const Program& p, const DrawArgs& d, const FallbackBuffers& f) {"
DRAWN = "void provoking_fallback_drawn(const Program& p, const DrawArgs& d, const FallbackRotation& r) {"
DRAW = "void draw(VkCommandBuffer cmd, NvnState& s, const DrawArgs& d) {"
FORWARD = "FallbackRotation provoking_fallback(const Program&, const DrawArgs&, const FallbackBuffers&);"

# (name, the cut it changes, the text, what it becomes): each must make the fixture fail
MUTANTS = [
    ("the draw reads its commands from offset 0 (provoking-first's single record)", "draw",
     "fallback_draw_offset + (VkDeviceSize)i * sizeof(VkDrawIndexedIndirectCommand),", "0,"),
    ("a rotated count draw's commands 16 bytes apart", "count",
     "provoking::fallback_command_bytes(rot.list != VK_NULL_HANDLE)", "provoking::fallback_command_bytes(false)"),
    ("no first instance of 0 filled", "count", "if (rot.list) vkCmdFillBuffer(", "if (false) vkCmdFillBuffer("),
    ("a count draw's header carries the whole area", "count", "(uint32_t)rot.area", "(uint32_t)f.area_words"),
    ("a single draw's header carries the whole area", "record", "(uint32_t)rot.area", "(uint32_t)f->area_words"),
    ("the list sized to the first area (provoking-first's)", "provoking",
     "provoking_rotation(provoking::fallback_corners(f.area_words, words),",
     "provoking_rotation(provoking::fallback_corners(Shader::Backend::SPIRV::MESH_FALLBACK_RECORD_WORDS, words),"),
    ("count draws drawn as before (Integration 37's interim guard)", "provoking",
     "    const uint32_t words = std::max<uint32_t>(p.fallback_record_words, 1);\n",
     "    if (d.count_addr) {\n        r.kept = \"the guard\";\n        return r;\n    }\n"
     "    const uint32_t words = std::max<uint32_t>(p.fallback_record_words, 1);\n"),
    ("the list grown past the first area's corners without the allowance", "provoking", "    if (n > first) {", "    if (false) {"),
    ("rotated on a device with provokingVertexLast", "provoking", "    if (!provoking_first()) return FallbackRotation(f.area_words);\n",
     ""),
    ("a count command's first index not copied", "count", "sizeof(VkDrawIndirectCommand)};   // (rotated", "8};   // (rotated"),
    ("the area trimmed to the list's words though the list covers every corner it holds (3f872b0c's: run #32's false cuts)",
     "provoking", "r.area = provoking::fallback_area(f.area_words, l.n, words);", "r.area = std::min<uint64_t>(f.area_words, l.n * words);"),
]


def function(source, start, what):
    """From start to the closing brace at the start of a line"""
    at = source.find(start)
    if at < 0:
        raise SystemExit("%s is missing" % what)
    body = source[at:]
    return body[:body.index("\n}\n") + 3]


def cuts(tree):
    src = (tree / "gpu" / "vk" / "vk_draw.cpp").read_text(encoding="utf-8")
    start = src.find("struct FallbackRotation {")
    end = src.find(FORWARD)
    if start < 0 or end < start:
        raise SystemExit("vk_draw.cpp: no FallbackRotation and provoking_fallback's declaration before fallback_record")
    body = function(src, DRAW, "draw (vk_draw.cpp)")
    at = body.find("if (p.fallback) {   // (longshot: the generated vertex stage reads the records; one vertex a corner)")
    first = body.find("occ.issue();\n", at) + len("occ.issue();\n")
    last = body.find("            st_mesh++, mesh_tally.drawn[1]++;", first)
    if at < 0 or first < at or last < first:
        raise SystemExit("draw(): the mesh fallback's draw is not where it was")
    return {
        "rotation": src[start:end + len(FORWARD)] + "\n",
        "count": function(src, RECORD_COUNT, "fallback_record_count (vk_draw.cpp, with ProvokingFirst's decision)"),
        "record": function(src, RECORD, "fallback_record (vk_draw.cpp)"),
        "provoking": function(src, "struct ProvokingRotation {", "provoking_rotation (vk_draw.cpp)") +
        function(src, DECIDE, "provoking_fallback (vk_draw.cpp, fallback_record's decision)") +
        function(src, DRAWN, "provoking_fallback_drawn (vk_draw.cpp)"),
        "draw": body[first:last],
    }


def fixture(parts):
    text = (ROOT / "tests" / "mesh_provoking_test.cpp").read_text(encoding="utf-8")
    for key, marker in (("rotation", "/* CUT_ROTATION */"), ("count", "/* CUT_RECORD_COUNT */"), ("record", "/* CUT_RECORD */"),
                        ("provoking", "/* CUT_PROVOKING */"), ("draw", "/* CUT_DRAW */")):
        if text.count(marker) != 1:
            raise SystemExit("mesh_provoking_test.cpp: no %s" % marker)
        text = text.replace(marker, parts[key])
    return text


def build_run(cxx, headers, tree, parts, out, label, opt):
    cpp = out / (label + ".cpp")
    exe = out / label
    cpp.write_text(fixture(parts), encoding="utf-8")
    cmd = [cxx, "-std=c++20", opt, "-Wall", "-Wextra", "-Werror", "-I", str(tree / "gpu" / "vk"), "-I", str(headers), str(cpp), "-o", str(exe)]
    built = subprocess.run(cmd, capture_output=True, text=True)
    if built.returncode != 0:
        return False, "did not build: " + (built.stderr.strip().splitlines() or ["?"])[0]
    try:
        r = subprocess.run([str(exe)], capture_output=True, text=True, timeout=120)
    except subprocess.TimeoutExpired:
        return False, "timed out after 120 s"
    lines = r.stdout.strip().splitlines()
    if r.returncode == 0 and "ALL PASS" in r.stdout:
        return True, lines[-2] if len(lines) > 1 else r.stdout.strip()
    fails = [line for line in lines if line.startswith("FAIL")]
    return False, fails[0] if fails else (lines[-1] if lines else "exit %d" % r.returncode)


def check_source(tree):
    src = (tree / "gpu" / "vk" / "vk_draw.cpp").read_text(encoding="utf-8")
    record = function(src, RECORD, "fallback_record (vk_draw.cpp)")
    # (MeshBatch: a joining member's set given, mesh_batch_slot, else the thread's pair)
    order = ["if (!f && !fallback_buffers_of(p, f)) return mesh_lost(kLostBuffers), false;", "if (!fallback_pipelines_ready(p))",
             "fallback_rotation = provoking_fallback(p, d, *f);", "if (d.count_addr) return fallback_record_count(cmd, p, d, *f, rot);"]
    places = [record.find(o) for o in order]
    if min(places) < 0 or places != sorted(places):
        raise SystemExit("fallback_record: the rotation is not decided after the buffers and pipelines, before a count draw is recorded")
    if "fallback_draw_area" in src:
        raise SystemExit("vk_draw.cpp: Integration 37's interim fallback_draw_area is still there")
    decide = function(src, DECIDE, "provoking_fallback (vk_draw.cpp)")
    if decide.split("{", 1)[1].lstrip().split("\n", 1)[0] != "if (!provoking_first()) return FallbackRotation(f.area_words);":
        raise SystemExit("provoking_fallback: its first statement is not the provokingVertexLast gate")
    if src.count("(uint32_t)census, (uint32_t)(census >> 32), (uint32_t)rot.area,") != 2:
        raise SystemExit("vk_draw.cpp: a fallback header that does not carry the decided area")
    body = function(src, DRAW, "draw (vk_draw.cpp)")
    if body.count("provoking_fallback_drawn(p, d, rot);") != 1 or body.count("bind_index(cmd, rot.list, 0, VK_INDEX_TYPE_UINT32);") != 1:
        raise SystemExit("draw(): the mesh fallback's rotated draw is not counted and bound once")
    if "provoking_fallback(" in body:
        raise SystemExit("draw(): the rotation decided at the draw, after fallback_record wrote the header and the commands")
    helpers = (tree / "gpu" / "vk" / "provoking.h").read_text(encoding="utf-8")
    for want in ("constexpr uint64_t fallback_corners(uint64_t area_words, uint32_t words)",
                 "constexpr uint64_t fallback_area(uint64_t area_words, uint64_t n, uint32_t words)",
                 "constexpr uint32_t fallback_command_bytes(bool rotated) { return rotated ? 20u : 16u; }"):
        if want not in helpers:
            raise SystemExit("provoking.h: missing %r" % want)


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--cxx", default="c++")
    ap.add_argument("--headers", required=True)
    ap.add_argument("--tree", default=str(ROOT), help="the checkout whose vk_draw.cpp is cut (default: this one)")
    ap.add_argument("--no-mutants", action="store_true")
    args = ap.parse_args()
    tree = Path(args.tree).resolve()
    parts = cuts(tree)
    with tempfile.TemporaryDirectory(prefix="mesh-provoking-") as tmp:
        out = Path(tmp)
        ok, line = build_run(args.cxx, args.headers, tree, parts, out, "mesh-provoking", "-O1")
        print(line)
        if not ok:
            raise SystemExit("mesh_provoking_test.cpp failed")
        print("ALL PASS")
        if not args.no_mutants:
            survived = []
            for i, (name, key, old, new) in enumerate(MUTANTS):
                if parts[key].count(old) != 1:
                    raise SystemExit("mutant %d (%s): its text is not once in the %s cut" % (i + 1, name, key))
                mutated = dict(parts)
                mutated[key] = parts[key].replace(old, new)
                ok, line = build_run(args.cxx, args.headers, tree, mutated, out, "mutant-%d" % (i + 1), "-O0")
                print("mutant %d (%s): %s, %s" % (i + 1, name, "SURVIVED" if ok else "killed", line))
                if ok:
                    survived.append(name)
            if survived:
                raise SystemExit("mutants survived: %s" % "; ".join(survived))
            print("%d mutants, 0 survived" % len(MUTANTS))
    check_source(tree)
    print("source checks pass")


if __name__ == "__main__":
    main()
