"""A graphics stage's driver banks are kept by the generation of the bindings they are made from.

c2 of a graphics stage holds its texture, sampler and image handles and c0 its storage buffer table, so a uniform buffer's bind (nearly every
draw) does not make the bank stale: tex_gen[stage] and ssbo_gen[stage] are what bind_gen was when those last changed. Compute, task and
mesh stages (c0 holds a grid, push constants, the pointer table) stay on bind_gen.
python -I -B tests/test_bank_gen.py
"""
import re
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]


def block(text, marker):
    start = text.index(marker)
    end = text.index("{", start) + 1
    depth = 1
    while depth:
        depth += (text[end] == "{") - (text[end] == "}")
        end += 1
    return text[start:end]


def main():
    vk = ROOT / "gpu" / "vk"
    bank = (vk / "vk_bank.cpp").read_text(encoding="utf-8")
    replay = (vk / "vk_replay.cpp").read_text(encoding="utf-8")
    state = (vk / "vk_state_apply.cpp").read_text(encoding="utf-8")   # (the replay's state ops)
    draw = (vk / "vk_draw.cpp").read_text(encoding="utf-8")
    fill = block(bank, "void driver_bank_fill(")
    c2 = block(fill, "if (bank == 2) {")
    if set(re.findall(r"\bs\.(\w+)", c2)) - {"tex", "img", "samp"}:
        raise SystemExit("c2 is made from more than tex_gen covers: " + str(set(re.findall(r"\bs\.(\w+)", c2))))
    tail = fill[fill.index("static constexpr uint32_t kSsboTable"):]
    if set(re.findall(r"\bs\.(\w+)", tail)) - {"ssbo"} or "pointer_table(s, stage)" not in block(tail, "if ((stage == 6 || stage == 7)"):
        raise SystemExit("a graphics stage's c0 is made from more than ssbo_gen covers")
    if "stage == 5" not in fill[: fill.index("static constexpr uint32_t kSsboTable")]:
        raise SystemExit("compute's c0 is no longer apart from the graphics stages'")
    # (every place the handles or storage buffers change moves their generation with bind_gen)
    # (the bind records' bodies are shared with the engine API: apply_bind_handles, and bind_ranges for the buffer ranges)
    for marker, field in (("void apply_bind_handles(", "tex_gen"), ("void op_apply_set_pool(", "tex_gen")):
        if field not in block(state, marker):
            raise SystemExit(f"{marker} does not set {field}")
    if "apply_bind_handles(" not in block(state, "void op_apply_bind_handles("):
        raise SystemExit("NOP_BIND_TEX/_SAMP/_IMG do not bind through apply_bind_handles")
    if "ssbo_gen[stage] = s.bind_gen" not in block(state, "void bind_ranges(") or any(
            "bind_ranges(" not in block(state, m) for m in ("void op_apply_bind_bufs(", "void op_apply_bind_buf(")):
        raise SystemExit("a storage buffer bind does not set ssbo_gen (NOP_BIND_BUFS and NOP_BIND_SSBO)")
    fresh = block(replay, "void state_gens_fresh(NvnState& s, uint64_t* ubo_gen) {")
    if "s.tex_gen[k] = base, s.ssbo_gen[k] = base" not in fresh or "state_gens_fresh(*s, ug);" not in block(replay, "void use_queue_state("):
        raise SystemExit("another state's generations are not made afresh with bind_gen")
    for name in ("s.tex[", "s.samp[", "s.img[", "s.ssbo["):
        stores = [m for m in re.finditer(re.escape(name) + r"[^;\n]*\]\s*=[^=]", replay + state)]
        if stores:
            raise SystemExit(f"{name} is stored to outside the bind handlers' arrays")
    uniform = block(draw, "VkDescriptorBufferInfo uniform_range(")
    if "bank_stage > 4 ? s.bind_gen" not in uniform:
        raise SystemExit("compute, task and mesh banks are not kept by bind_gen")
    if "c.bind_gen = gen;" not in uniform or "c.bind_gen == gen" not in uniform:
        raise SystemExit("the bank cache is not kept and checked by the same generation")
    print("PASS: a graphics stage's banks are kept by the generation of the bindings they are made from")


if __name__ == "__main__":
    main()
