"""The GPU's memory allowed on unified memory (gpu/vk/unified_budget.h, macOS): compile and run its rule with made-up heaps
and RAM sizes and run 22's numbers (tests/unified_budget_test.cpp), and check that the renderer goes by it there and only there:
vram_usage answers it, the textures' frame asks it again every present, and the spare capture buffers and idle staging are not
kept when it is short, every one of those inside an Apple block, so the other platforms build what they built before.
No game or GPU is needed.

python -I -B tests/test_unified_budget.py [--cxx c++]
"""
import argparse
import re
import subprocess
import tempfile
from pathlib import Path

RUN_ALL_ARGS = ["--cxx", "{cxx}"]

ROOT = Path(__file__).resolve().parents[1]
APPLE = "defined(__APPLE__)"


def need(where, text, needles):
    for needle in needles:
        if needle not in text:
            raise SystemExit(where + " no longer has: " + needle)


def block(text, marker):
    start = text.index(marker)
    end = text.index("{", start) + 1
    depth = 1
    while depth:
        depth += (text[end] == "{") - (text[end] == "}")
        end += 1
    return text[start:end]


def outside_apple(text):
    """The lines of text outside every #if defined(__APPLE__) (and its #else part's opposite: an #else of an Apple #if is
    outside), as (line number, line)"""
    stack = []   # (is_apple, in_else) per open #if
    out = []
    for n, line in enumerate(text.splitlines(), 1):
        d = line.strip()
        if re.match(r"#\s*if", d):
            stack.append([APPLE in d and not d.startswith("#if !") and "!defined(__APPLE__)" not in d, False])
            continue
        if re.match(r"#\s*el(se|if)", d):
            if stack:
                stack[-1][1] = True
            continue
        if re.match(r"#\s*endif", d):
            if stack:
                stack.pop()
            continue
        if not any(apple and not in_else for apple, in_else in stack):
            out.append((n, line))
    return out


def check_apple_only(name, text, words):
    for n, line in outside_apple(text):
        for w in words:
            if w in line:
                raise SystemExit("%s:%d uses %s outside an #if defined(__APPLE__) block: %s" % (name, n, w, line.strip()))


def check_source():
    vma = (ROOT / "gpu/vk/vk_vma.cpp").read_text(encoding="utf-8")
    mem = (ROOT / "gpu/vk/vk_memory.cpp").read_text(encoding="utf-8")
    tex = (ROOT / "gpu/vk/vk_texture.cpp").read_text(encoding="utf-8")
    internal = (ROOT / "gpu/vk/vk_internal.h").read_text(encoding="utf-8")
    # (vram_usage answers the unified allowance, before the test cap, from the device-local heaps' use and the driver's budget)
    usage = block(vma, "bool vram_usage(uint64_t* used, uint64_t* budget, uint64_t* block_free) {")
    need("vk_vma.cpp: vram_usage()", usage, ["blocks += b[h].statistics.blockBytes;", "t = unified_allowance(u, t, blocks);"])
    if usage.index("t = unified_allowance(u, t, blocks);") > usage.index("if (test_allowed && t > test_allowed) t = test_allowed;"):
        raise SystemExit("vk_vma.cpp: the unified allowance comes after RX_VK_TEST_ALLOWED_MB's cap and would undo it")
    need("vk_vma.cpp: the unified allowance", vma,
         ['#include "system_memory.h"', '#include "unified_budget.h"',
          "unified_budget::unified(dev.memory) && !(e && env_value_off(e))", 'getenv("RX_VK_UNIFIED_BUDGET")',
          "unified_budget::Gate unified_read_gate;",
          "if (unified_read_gate.take(now, unified_budget::kReadMs)) unified_sys = system_memory_read();",
          "const unified_budget::Budget a = unified_budget::compute(in);",
          "unified_budget::line_due(!unified_lined, a.allowed, used, unified_line_allowed, unified_line_used, now - unified_line_at)",
          'logf("vk: unified memory: the GPU\'s memory allowed %llu MB (the driver allows %llu; RAM %llu less this process\'s CPU "',
          "return a.allowed;", "vram_usage_now(&used, &allowed);",
          "unified_budget::short_of(unified_used.load(std::memory_order_relaxed), unified_allowed.load(std::memory_order_relaxed))"])
    # (both gates open at their first ask: run 23 at 552cc3d4 started them from INT64_MIN, now - INT64_MIN overflowed, and the
    # system's memory was never read ("the system's memory unread"), nor did the presents ever ask again)
    watch = block(vma, "void unified_memory_watch() {")
    need("vk_vma.cpp: unified_memory_watch()", watch,
         ["static unified_budget::Gate gate;", "if (!gate.take(unified_now_ms(), unified_budget::kWatchMs)) return;"])
    for old in ("INT64_MIN", "now - unified_read_at", "now - at.load"):
        if old in vma:
            raise SystemExit("vk_vma.cpp: a unified gate starts from or subtracts a sentinel again (%s): it never opens" % old)
    need("vk_internal.h", internal, ["bool unified_memory_short();", "void unified_memory_watch();"])
    # (the textures' frame asks again every present, before the every-10-presents return; idle staging not kept when short)
    frame = block(tex, "void texture_frame(uint64_t completed) {")
    need("vk_texture.cpp: texture_frame()", frame,
         ["unified_memory_watch();", "const uint64_t keep_now = unified_memory_short() ? 0 : keep;",
          "const uint64_t keep_now = keep;", "kept + it->size > keep_now"])
    if frame.index("unified_memory_watch();") > frame.index("if (frame_no % 10) return;"):
        raise SystemExit("vk_texture.cpp: unified_memory_watch runs only every 10 presents")
    # (spare capture buffers: not kept, not made ahead, and the others given back, when short)
    need("vk_memory.cpp: cap_buf_free()", block(mem, "void cap_buf_free(VkBuffer buffer"), ["&& !unified_memory_short()"])
    need("vk_memory.cpp: cap_prewarm_class()", block(mem, "void cap_prewarm_class(uint64_t size) {"),
         ["if (unified_memory_short()) return;"])
    need("vk_memory.cpp: cap_spares_drop()", block(mem, "void cap_spares_drop() {"),
         ["if (cap_free.empty() || !unified_memory_short()) return;", "destroy_buffer(f.buffer, f.alloc);", "cap_free_bytes = 0;"])
    if block(mem, "bool cap_buf_get(uint64_t need").count("cap_spares_drop();") != 2:
        raise SystemExit("vk_memory.cpp: cap_buf_get no longer gives the spares back both after taking one and before making one")
    # (every use is Apple's alone: elsewhere the same code as before)
    words = ("unified_", "system_memory", "cap_spares_drop", "keep_now = unified")
    check_apple_only("gpu/vk/vk_vma.cpp", vma, words)
    check_apple_only("gpu/vk/vk_memory.cpp", mem, words)
    check_apple_only("gpu/vk/vk_internal.h", internal, words)
    check_apple_only("gpu/vk/vk_texture.cpp", tex, words)


def self_test():
    """outside_apple itself: an Apple block, its #else, a nested #if"""
    text = "a\n#if defined(__APPLE__)\nb\n#if X\nc\n#endif\n#else\nd\n#endif\ne\n#if !defined(__APPLE__)\nf\n#endif\n"
    got = [line for _, line in outside_apple(text)]
    if got != ["a", "d", "e", "f"]:
        raise SystemExit("outside_apple: " + repr(got))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cxx", default="c++")
    args = parser.parse_args()
    self_test()
    check_source()
    with tempfile.TemporaryDirectory(prefix="unified-budget-") as tmp:
        exe = Path(tmp) / "unified-budget"
        subprocess.run([args.cxx, "-std=c++20", "-Wall", "-Wextra", "-Werror", str(ROOT / "tests/unified_budget_test.cpp"), "-o", str(exe)],
                       check=True)
        subprocess.run([str(exe)], check=True)


if __name__ == "__main__":
    main()
