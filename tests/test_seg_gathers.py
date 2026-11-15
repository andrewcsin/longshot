"""SegBind's gathers (gpu/vk/vk_draw.cpp; reports/2026-11-14-seg-consumer-plan.md 4.3 item 2): no game, no GPU.

tests/seg_gathers_test.cpp is compiled with the source's own cuts (the recording resources and the arena with draw_begin_recording's
reset and give-back, the build's gather list, the size helpers, the bound-state caches and bind_index; from draw() the mesh-args
rewrite, the pre-pass gathers, the vertex streams and the indirect/indexed binds; from dispatch() the grid gather and the grid's
binding) over a command recorder and an injected segmented domain (SegProbe's geometry: [D, D + 256 KiB) cut at 64, 128 and 192
KiB, its pool going on to 1 MiB; span_segments::pieces gives the pieces).

  - cases: the order end_pass, barrier, copies, barrier, the reader; a vertex stream across a cut (sized, and bound whole: to the
    pool's end clipped to the domain); direct indices (count x unit); an indexed indirect draw's index extent; indirect records
    across a cut (max x stride, indexed and plain); a native mesh draw's records; the mesh-args rewrite's words per piece; a uniform
    buffer the build queued; a dispatch's 12-byte grid; count words read in place and a straddling one left out; aligned arena
    offsets; the arena made, grown, reset at the slot's reuse, given back, and a full arena leaving the draw out loudly; gathered refs
    never in kept_vb, vertex_set or last_ib; no stale refusal or gather after a reusing draw.
  - dump (the common path, no domain): every command the cut code records equals B2's cut (--base), and no span call is made.
  - --json <file>: seg-gathers.json, every gather's guest range, arena offset and pieces, for the probe.
  - --source <tree> runs it against another tree (B2: it builds, through fallbacks, and fails on behaviour).

    python -I -B tests/test_seg_gathers.py --headers <Vulkan-Headers/include> [--cxx clang++] [--arch x86_64] [--source <tree>]
                                           [--base <B2 tree>] [--json <file>]
"""
import argparse
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile

RUN_ALL_ARGS = ["--cxx", "{cxx}", "--headers", "{vulkan_headers}"]
ROOT = Path(__file__).resolve().parents[1]


def block(text, marker, start_at=0):
    start = text.index(marker, start_at)
    end = text.index("{", start) + 1
    depth = 1
    while depth:
        depth += (text[end] == "{") - (text[end] == "}")
        end += 1
    return text[start:end]


def between(text, start, end, start_at=0):
    a = text.index(start, start_at)
    return text[a:text.index(end, a)]


PREPASS_MARK = "    // (longshot, SegBind: the pre-pass point"
FALLBACKS = {   # (what B2 lacks: the fixture still builds there, and its SegBind checks fail on behaviour)
    "struct SegGather {": """struct SegGather { SpanRef src; SegArenaRef dst; };
struct SegBuild { std::vector<SegGather> pending; bool gathered = false, pieces = false, lost = false; uint64_t stamp = 0;
                  void reset() { pending.clear(), gathered = pieces = lost = false, stamp = 0; } };
TLS_OBJECT(seg_build, SegBuild)
std::atomic<int64_t> st_seg_lost{0};
void seg_lost(const char*, uint64_t, uint64_t, uint64_t) { seg_build().lost = true, st_seg_lost++; }
""",
}
PREPASS_FALLBACK = """    SegArenaRef seg_vb[16], seg_ib, seg_args;   // (B2: no pre-pass gathers)
    uint64_t seg_vb_bytes[16]{};
    bool seg_vertex = false;
    (void)seg_vb, (void)seg_ib, (void)seg_args, (void)seg_vb_bytes, (void)seg_vertex;
"""


def fixture(tree):
    vk = tree / "gpu/vk"
    draw = (vk / "vk_draw.cpp").read_text(encoding="utf-8")
    internal = (vk / "vk_internal.h").read_text(encoding="utf-8")
    draw_h = (vk / "vk_draw.h").read_text(encoding="utf-8")
    draw_fn = draw.index("void draw(VkCommandBuffer cmd, NvnState& s, const DrawArgs& d) {")
    dispatch_fn = draw.index("void dispatch(VkCommandBuffer cmd, NvnState& s, uint32_t x, uint32_t y, uint32_t")
    dispatch_cut = between(draw, "    end_pass(cmd);\n    static const bool no_grid_patch", "    dclock.t_desc = ", dispatch_fn)
    dispatch_args = between(draw, "            BufferRef args = ", "            if (grid_patch_at != UINT64_MAX)",
                            draw.index(dispatch_cut, dispatch_fn) + len(dispatch_cut))
    prepass = between(draw, PREPASS_MARK, "    const FallbackRole fallback_role", draw_fn) if PREPASS_MARK in draw else PREPASS_FALLBACK
    seg_build = between(draw, "struct SegGather {", "VkDescriptorBufferInfo uniform_range(") if "struct SegGather {" in draw else ""
    parts = {
        "@BUFFERREF@": block(internal, "struct BufferRef {"),
        "@SPANPIECE@": block(internal, "struct SpanPiece {"),
        "@SPANREF@": block(internal, "struct SpanRef {"),
        "@SPANLAYOUT@": block(internal, "struct SpanLayout {"),
        "@SEGARENAREF@": block(internal, "struct SegArenaRef {"),
        "@DRAWARGS@": block(draw_h, "struct DrawArgs {"),
        "@RECORDING_RES@": block(draw, "struct RecordingRes {"),
        "@ARENA@": between(draw, "// ---- (longshot) SegArena (vk_internal.h: the contract)", "VkBuffer zero_buffer = VK_NULL_HANDLE;"),
        "@VERTEX_STATE@": between(draw, "struct LastVb {", "int64_t st_desc_reused;"),
        "@BEGIN@": block(draw, "void draw_begin_recording("),
        "@SIZES@": between(draw, "uint64_t indirect_bytes(", "/// A texture slot's image storage"),
        "@SEG_BUILD@": seg_build,
        "@VERTEX_REUSE@": between(draw, "bool vertex_bind_reuse(", "// ---- (longshot, issue 640)"),
        "@BIND_INDEX@": between(draw, "bool vertex_set_same(", "/// (longshot, a diagnostic for the temporal upscaler's motion"),
        "@MESH_REWRITE@": block(draw, "if (mesh_rewrite && d.mesh && d.indirect) {", draw_fn),
        "@PREPASS@": prepass,
        "@VERTEX@": between(draw, "    uint64_t vaddr[16]{};", "    if (g_fine) fine_ns[FT_VERTEX]", draw_fn),
        "@BINDS@": between(draw, "    if (d.indirect) {\n        // (longshot) the records the draw reads",
                           "    st_draws++, ps.draws++", draw_fn),   # (the draw's last line; ModeCensus's count may follow on it)
        "@DISPATCH@": dispatch_cut,
        "@DISPATCH_ARGS@": dispatch_args,
        "@FALLBACKS@": "".join(v for k, v in FALLBACKS.items() if k not in draw),
    }
    text = (ROOT / "tests/seg_gathers_test.cpp").read_text(encoding="utf-8")
    for key, value in parts.items():
        text = text.replace(key, value.replace("#if defined(__APPLE__)", "#if FIXTURE_APPLE"))
    have_arena = "std::vector<Arena> arenas;" in draw
    return "#define FIXTURE_APPLE 1\n#define HAVE_ARENA %d\n" % int(have_arena) + text


def build(tree, out, a):
    cpp = out.with_suffix(".cpp")
    cpp.write_text(fixture(tree), encoding="utf-8")
    cmd = [a.cxx, "-std=c++20", "-O1", "-Wall", "-Wextra", "-Werror", "-Wno-unused-function", "-Wno-unused-variable",
           "-Wno-unused-parameter", "-Wno-missing-field-initializers", "-Wno-unused-but-set-variable", "-Wno-unused-value",
           "-I", str(a.headers), "-I", str(tree / "gpu/vk"), str(cpp), "-o", str(out)]
    if a.arch:
        cmd[1:1] = ["-arch", a.arch]
    if (tree / "gpu/vk/flat_map.h").exists():   # (main's #231: RecordingRes' c1_at is a FlatMap)
        cmd[1:1] = ["-include", str(tree / "gpu/vk/flat_map.h")]
    subprocess.run(cmd, check=True, timeout=300)
    return out


def run(exe, a, mode):
    cmd = (["arch", "-" + a.arch] if a.arch else []) + [str(exe), mode]
    env = {k: v for k, v in os.environ.items() if not k.startswith("RX_VK_")}
    return subprocess.run(cmd, capture_output=True, text=True, env=env, timeout=60)


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--cxx", default="g++")
    ap.add_argument("--headers", type=Path, required=True)
    ap.add_argument("--arch", default=None)
    ap.add_argument("--source", type=Path, default=ROOT)
    ap.add_argument("--base", type=Path, default=None, help="B2's tree (git archive of 08cccafb) for the common path's comparison")
    ap.add_argument("--json", type=Path, default=None)
    a = ap.parse_args()
    failures = []
    with tempfile.TemporaryDirectory(prefix="seg-gathers-") as tmp:
        t = Path(tmp)
        exe = build(a.source.resolve(), t / "gathers", a)
        cases = run(exe, a, "cases")
        print("\n".join(line for line in cases.stdout.splitlines() if not line.startswith("JSON")))
        if cases.returncode != 0 or "failures=0" not in cases.stdout:
            failures.append("cases: " + (cases.stdout.splitlines()[-1] if cases.stdout else cases.stderr[-400:]))
        dump = run(exe, a, "dump").stdout
        if "DUMP span_calls pieces=0 layout=0 bind=0" not in dump:
            failures.append("common path: SegMem's span functions were asked with no domain")
        if a.base:
            base = run(build(a.base.resolve(), t / "base", a), a, "dump").stdout
            lines, base_lines = dump.splitlines(), base.splitlines()
            same = bool(base_lines) and lines == base_lines
            if not same:
                failures.append("common path: the recorded commands differ from B2's cut")
            print("common path: %d commands %s B2's cut" % (len(lines), "==" if same else "!="))
        rows = [json.loads(line[5:]) for line in cases.stdout.splitlines() if line.startswith("JSON ")]
        want = {"vertex_sized", "vertex_whole", "index_direct", "index_indirect_extent", "draw_indexed_args", "draw_args", "count_words",
                "mesh_args", "mesh_rewrite", "uniform_16k", "dispatch_args"}
        if {r["case"] for r in rows} != want:
            failures.append("seg-gathers.json: cases %s, wanted %s" % (sorted({r["case"] for r in rows}), sorted(want)))
        for r in rows:   # (every gather's pieces cover its bytes exactly, ascending, one per segment)
            if r["in_place"]:
                continue
            if sum(p["size"] for p in r["pieces"]) != r["bytes"] or r["arena"]["offset"] % r["align"] or \
                    [p["guest"] for p in r["pieces"]] != sorted(p["guest"] for p in r["pieces"]) or r["pieces"][0]["guest"] != r["guest"]:
                failures.append("seg-gathers.json: %s's pieces do not cover its bytes" % r["case"])
        if a.json:
            a.json.write_text(json.dumps({"geometry": {"domain": [0, 262144], "cuts": [65536, 131072, 196608], "pool_end": 1048576,
                                                       "min_uniform_alignment": 256, "arena_first": 4 << 20},
                                          "cases": rows}, indent=1) + "\n", encoding="utf-8")
    if failures:
        print("\n".join("FAIL: " + f for f in failures))
        sys.exit(1)
    print("PASS: vertex, index, indirect, mesh, uniform and grid gathers into the arena, in order; the common path as B2")


if __name__ == "__main__":
    main()
