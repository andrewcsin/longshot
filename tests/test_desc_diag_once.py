"""A descriptor build asks its diagnostics' switches once, not at every texture and image binding (gpu/vk/vk_draw.cpp).

Every texture binding asked five things that are the same for the whole build and off in play: whether a frame dump
is on (dump_on, twice), whether the program's bindings are logged (log_img_wanted: a hex print of the key and a
string compare), watched (watch_prog) or traced (trace_tex_wanted, which runs even with RX_VK_TRACE_TEX unset). The
build now asks them once before its first stage, and the texture and image loops read those answers. Checked by
reading the source (nothing to run):

  - build_descriptors computes dumping, img_logged, tracing and watching once, before its stage loop;
  - the texture and image loops call none of dump_on, log_img_wanted, watch_prog, and trace_tex_wanted only when
    tracing is on;
  - trace_tex_on reads RX_VK_TRACE_TEX once (a static).

python -I -B tests/test_desc_diag_once.py
"""
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from srccut import block, between

ROOT = Path(__file__).resolve().parents[1]


def need(ok, why):
    if not ok:
        raise SystemExit("FAIL: " + why)


def main():
    draw = (ROOT / "gpu" / "vk" / "vk_draw.cpp").read_text(encoding="utf-8")
    build = block(draw, "void build_descriptors(")
    once = "const bool dumping = dump_on(), img_logged = log_img_wanted(p.key), tracing = trace_tex_on();"
    need(once in build and "const bool watching = watch_prog() && p.key == watch_prog();" in build,
         "build_descriptors does not ask its diagnostics once")
    need(build.index(once) < build.index("for (const Stage& st : p.stages) {\n        const Shader::Info& info = st.info;"),
         "the diagnostics are asked inside the stage loop")
    loops = (between(build, "for (const auto& d : info.texture_descriptors) {", "for (const auto& d : info.image_descriptors) {") +
             block(build, "for (const auto& d : info.image_descriptors) {"))
    for call in ("dump_on()", "log_img_wanted(", "watch_prog()"):
        need(call not in loops, "a texture or image binding still asks " + call)
    for answer in ("if (dumping) dump_input('t',", "if (img_logged) {", "if (watching)", "(dumping || probe_on())",
                   "if (dumping) dump_input(d.is_written ? 'W' : 'R',"):
        need(answer in loops, "a binding does not read the build's answer: " + answer)
    need("if (tracing && view && tex && trace_tex_wanted(tex)) trace_tex_hit = tex;" in loops,
         "trace_tex_wanted runs with RX_VK_TRACE_TEX unset")
    on = block(draw, "bool trace_tex_on() {")
    need('static const bool on = getenv("RX_VK_TRACE_TEX") != nullptr;' in on, "trace_tex_on does not read its switch once")
    print("PASS: a descriptor build asks its diagnostics once")


if __name__ == "__main__":
    main()
