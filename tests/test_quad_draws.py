"""Quad draws (gpu/vk/vk_draw.cpp; IndirectQuads). No game or GPU required.

Quads have no Vulkan topology: draw() makes a direct quad draw's triangles in the stream. The census (log-only) counts the direct
quad draws, those whose fragment program reads what the split into two triangles decides (a flat-interpolated input, the primitive
id), and the indirect quad draws left out, with a count and indexed. Checks the renderer's source: each indirect quad draw counted
before it is left out, each direct one after it is recorded, the report with the frame statistics, silent until a quad is drawn.

python -I -B tests/test_quad_draws.py
"""
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
VK = ROOT / "gpu" / "vk"


def function(source, start):
    """A function's body from its first line to its closing brace at the start of a line"""
    at = source.find(start)
    if at < 0:
        raise SystemExit("%s is missing" % start.rstrip(" {("))
    body = source[at:]
    return body[:body.index("\n}\n")]


def before(text, first, then, what):
    a, b = text.find(first), text.find(then)
    if a < 0 or b < 0 or a > b:
        raise SystemExit("%s: %r is not before %r" % (what, first, then))


def census_checks(draw_src):
    draw = function(draw_src, "void draw(VkCommandBuffer cmd, NvnState& s, const DrawArgs& d) {")
    branch = draw[draw.index("if (d.prim == NVN_DRAW_PRIMITIVE_QUADS) {   // (quads as two triangles each"):]
    branch = branch[:branch.index("\n    }\n")]
    before(branch, "quad_left_out(d);", "SKIP_HERE();", "draw: an indirect quad draw counted before it is left out")
    if "quad_direct(p);" not in branch or branch.index("quad_direct(p);") < branch.index("st_draws++"):
        raise SystemExit("draw: a direct quad draw is not counted after it is recorded")
    reads = function(draw_src, "uint32_t quad_split_reads(const Program& p) {")
    for part in ("VK_SHADER_STAGE_FRAGMENT_BIT", "Shader::Interpolation::Flat", "st.info.loads.Generic(i)",
                 "Shader::IR::Attribute::PrimitiveId"):
        if part not in reads:
            raise SystemExit("quad_split_reads: %s is gone" % part)
    report = function(draw_src, "void draw_quad_report(const char* when, double frames) {")
    if "if (!direct && !indirect) return;" not in report:
        raise SystemExit("draw_quad_report: it prints before any quad draw")
    replay = (VK / "vk_replay.cpp").read_text(encoding="utf-8")
    if "draw_quad_report(when, 120.0);" not in function(replay, "void log_frame_stats() {"):
        raise SystemExit("vk_replay.cpp: the quad draws are not reported with the frame statistics")
    if "void draw_quad_report(const char* when, double frames);" not in (VK / "vk_draw.h").read_text(encoding="utf-8"):
        raise SystemExit("vk_draw.h: draw_quad_report is not declared")


def main():
    draw_src = (VK / "vk_draw.cpp").read_text(encoding="utf-8")
    census_checks(draw_src)
    print("quad draws: census checks passed")


if __name__ == "__main__":
    main()
