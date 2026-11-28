# SPDX-License-Identifier: GPL-3.0-or-later
"""A mesh program whose native pipeline the driver refuses takes its compute fallback variant (gpu/vk/vk_draw.cpp draw(),
gpu/vk/vk_shader.cpp mesh_program_locked, Program::native_refused in gpu/vk/vk_shader.h).

Where the compute fallback runs beside native mesh shaders (dev.task_mesh_fallback: AMD's Navi 2x on Windows, Borealis on
Apple's GPUs), a draw whose native mesh pipeline the driver refused was left out, every frame: on an Apple M5, Borealis's
compiler refuses one of the game's mesh-only programs (VK_ERROR_UNKNOWN), one draw a frame. The draw that finds no pipeline
marks its program refused, once, and says so in the log; the program's next lookup takes (or makes) its fallback
variant, which the fallback dispatch draws. With no fallback beside native mesh shaders nothing changes: the draw is left
out as before. The source checks read the three files; no game or GPU is needed.

    python -I -B tests/test_mesh_native_refused.py
"""
from pathlib import Path
import re
import sys

ROOT = Path(__file__).resolve().parents[1]


def fail(why):
    raise SystemExit("FAIL: " + why)


def block(text, marker):
    start = text.index(marker)
    end = text.index("{", start) + 1
    depth = 1
    while depth:
        depth += (text[end] == "{") - (text[end] == "}")
        end += 1
    return text[start:end]


def main():
    shader_h = (ROOT / "gpu/vk/vk_shader.h").read_text(encoding="utf-8")
    shader = (ROOT / "gpu/vk/vk_shader.cpp").read_text(encoding="utf-8")
    draw = (ROOT / "gpu/vk/vk_draw.cpp").read_text(encoding="utf-8")
    program = block(shader_h, "struct Program {")
    if "std::atomic<bool> native_refused{false};" not in program:
        fail("Program has no native_refused flag")
    # (the draw: no pipeline for a native mesh program, with the fallback beside native mesh shaders: marked, once, then
    # left out as before; the mark is never set for a fallback program or without dev.task_mesh_fallback)
    at = draw.index("const VkPipeline pl = pe->pipeline;")
    skip = draw[at:draw.index("dlss_trace_draw(s, p, d, at);", at)]
    if not re.search(r"if \(!pl\) \{", skip):
        fail("draw(): the missing pipeline is not handled before its skip")
    if "p.mesh && dev.task_mesh_fallback && !p.native_refused.exchange(true" not in skip:
        fail("draw(): a refused native mesh pipeline does not mark its program (once, with the fallback beside it)")
    if "SKIP_HERE();" not in skip or skip.index("native_refused") > skip.index("SKIP_HERE();"):
        fail("draw(): the draw that found no pipeline is not still left out after marking")
    if "refused its native pipeline" not in skip:
        fail("draw(): the log does not say which program's native pipeline was refused")
    # (the lookup: a refused native variant of the key makes the draw's choice the fallback, before the variants are
    # searched, so the fallback variant is found or made)
    locked = block(shader, "const Program* mesh_program_locked(const NvnState& s, ")
    if "bool fallback = dev.uses_mesh_fallback(task != nullptr);" not in locked:
        fail("mesh_program_locked: the fallback choice is not a variable the refusal can change")
    refusal = re.search(r"if \(!fallback && dev\.task_mesh_fallback\)[^;]*?for \(const auto& v : variants\)\s*"
                        r"if \(v->mesh && v->native_refused\.load\(std::memory_order_relaxed\)\) fallback = true;", locked)
    if not refusal:
        fail("mesh_program_locked: a refused native variant does not turn the choice to the fallback")
    if locked.index("program_cache_load(key, variants);") > refusal.start():
        fail("mesh_program_locked: the refusal is read before the key's variants are loaded")
    if refusal.end() > locked.index("for (auto& p : variants) {"):
        fail("mesh_program_locked: the variants are searched before the refusal is applied")
    print("PASS: a native mesh pipeline the driver refuses marks its program once (logged), its draw left out as before; "
          "the program's next lookup takes its compute fallback variant, only where the fallback runs beside native mesh "
          "shaders")


if __name__ == "__main__":
    sys.exit(main())
