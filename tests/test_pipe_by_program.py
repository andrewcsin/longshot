"""A pipeline belongs to the program object it was built from (gpu/vk/vk_draw.cpp graphics_pipeline). The key names a program by
its code and variant hash, and two program objects can share both: a pipeline the precompile or a program's create call built
from one was drawn with the other, its shaders under the other's layout and constants, and the GPU never finished the draw (the
device lost near water on NVIDIA cards). Checked by source, ported from Hookshot 65e2cb91 (NotRexed, from pixl27):

- PipeEntry keeps its program object; every place that makes one stores it (graphics_pipeline, the precompile);
- kept-ready pipelines carry the object they were made from (pipeline_keep_ready, both callers), and only it takes them;
- an entry made for another object is not returned: this one gets its own, under a key of its own, not noted;
- RX_VK_PIPE_BY_PROGRAM=0 turns it off, read with the switches' one rule (env_value_off).

On main the lookup is by key alone, so this check fails. It passes once the entry keeps the program object.

python -I -B tests/test_pipe_by_program.py
"""
from pathlib import Path
import sys

sys.path.insert(0, str(Path(__file__).resolve().parent))   # (tests/srccut.py: python -I leaves this folder off the path)
from srccut import block  # noqa: E402

ROOT = Path(__file__).resolve().parents[1]


def main():
    draw = (ROOT / "gpu/vk/vk_draw.cpp").read_text(encoding="utf-8")
    entry = block(draw, "struct PipeEntry {", where="gpu/vk/vk_draw.cpp")
    assert "std::atomic<const Program*> prog{nullptr};" in entry, "PipeEntry does not keep the program object it was built from"
    assert "std::unordered_map<uint64_t, std::pair<VkPipeline, const Program*>> kept_ready;" in draw, \
        "kept-ready pipelines are stored by key alone, with no program object"
    gp = block(draw, "PipeEntry* graphics_pipeline(", where="gpu/vk/vk_draw.cpp")
    for need in ('const char* e = getenv("RX_VK_PIPE_BY_PROGRAM"); return !(e && env_value_off(e));',
                 "const uint64_t own = mix(key, (uint64_t)(uintptr_t)&p);",
                 "if (made_for && made_for != &p) {", "key = own, own_key = true;",
                 "e->prog.store(&p, std::memory_order_release);",
                 "k->second.second == &p", "mine.find(mkey)"):
        assert need in gp, "graphics_pipeline shares a pipeline across program objects; missing: " + need
    assert gp.index("if (made_for && made_for != &p) {") < gp.index("pipelines.emplace(key"), \
        "a pipeline made for another program object is stored before the mismatch is noticed"
    assert "e->prog.store(p, std::memory_order_release);   // (whose pipeline it is: graphics_pipeline)" in draw, \
        "the precompile stores a pipeline without the program object it was built from"
    assert "kept_ready.try_emplace(key, pl, made_from)" in draw and "it->second = {pl, made_from};" in draw, \
        "pipeline_keep_ready does not remember which program object a pipeline was made from"
    assert "pipeline_keep_ready(r.key, pl, &p)" in draw, \
        "the create-time load hands a kept pipeline to any program object of the same key"
    progs = (ROOT / "gpu/vk/vk_programs.cpp").read_text(encoding="utf-8")
    assert "pipeline_keep_ready(n.key, pl, p.get())" in progs, \
        "a program's create call stores a kept pipeline with no program object"
    print("PASS: a pipeline is drawn only with the program object it was built from")


if __name__ == "__main__":
    main()
