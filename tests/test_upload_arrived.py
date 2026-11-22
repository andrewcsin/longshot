"""Check texture write notifications, page generations and completed buffer ranges.

Runs a game-free C++ fixture using the page scan and write history from the renderer.
"""
import argparse
import os
import subprocess
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from srccut import block  # noqa: E402

RUN_ALL_ARGS = ["--cxx", "{cxx}"]
ROOT = Path(__file__).resolve().parents[1]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cxx", default=os.environ.get("CXX", "clang++"))
    args = parser.parse_args()
    mem = (ROOT / "gpu/vk/vk_memory.cpp").read_text(encoding="utf-8")
    tex = (ROOT / "gpu/vk/vk_texture.cpp").read_text(encoding="utf-8")
    bind = block(mem, "BufferRef gpu_buffer_bind(uint64_t gpu, uint64_t size, bool written) {")
    assert "if (written) texture_gpu_wrote(gpu, size);" not in bind
    for need in ("const bool arrived = written && upload_arrived_on();",
                 "if (written && !arrived) texture_gpu_wrote(gpu, size);",
                 "Notice notice{gpu, size, arrived, nullptr};", "notice.whole = false;", "notice.parts = &notice_parts;"):
        assert need in bind
    assert bind.count("texture_gpu_wrote(") == 3
    assert bind.index("Notice notice{") < bind.index("std::lock_guard lk(pools_mu);")
    assert bind.index("if (!wb_leave_out(wlo, whi, keep))") < bind.index("notice.whole = false;")
    assert "std::max(klo, wlo), hi = std::min(khi, whi)" in bind
    assert "notice_parts.push_back({gpu + (lo - wlo), hi - lo})" in bind
    touch = block(tex, "Texture* texture_touch(Texture* tex, bool for_sampling) {")
    assert "arrived_drop_echo" not in touch and "arrived_over_part" not in touch
    assert touch.index("const uint64_t gen = memory_generation();", touch.index("const uint64_t since =")) < touch.index("!texture_dirty(*tex, since, dirty)")
    assert "dirty.insert(dirty.end(), part.begin(), part.end());" in touch
    assert "const bool up_ok = upload(*tex, partial || sparse_written || gpu_part ? &dirty : nullptr);" in touch
    assert "arrived_taken(*tex, gpu_dirty);" in block(touch, "if (stays_drawn) {")
    assert "if (!stays_drawn) tex->gpu_written = false, tex->released = false;" in touch
    fixture = (ROOT / "tests/test_upload_arrived.cpp").read_text(encoding="utf-8")
    fixture = fixture.replace("@ROOT@", ROOT.as_posix()).replace(
        "@SCAN@", block(mem, "void memory_written_runs(uint64_t guest, uint64_t size, uint64_t gen, std::vector<std::pair<uint64_t, uint64_t>>& out) {"))
    with tempfile.TemporaryDirectory(prefix="upload-arrived-") as tmp:
        cpp, exe = Path(tmp) / "fixture.cpp", Path(tmp) / "fixture"
        cpp.write_text(fixture, encoding="utf-8")
        subprocess.run([args.cxx, "-std=c++20", "-Wall", "-Wextra", "-Werror", str(cpp), "-o", str(exe)], check=True)
        subprocess.run([str(exe)], check=True)


if __name__ == "__main__":
    main()
