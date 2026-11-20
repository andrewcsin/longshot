"""A program keeps its vertex stage's place (gpu/vk/vk_draw.cpp vertex_info, gpu/vk/vk_shader.h Program::vertex_at).

vertex_info walked the program's stages (each Stage some 840 bytes, a cache line of each read) at every draw past
pipe_fast to find the vertex stage. It now looks once and keeps the place in the program. vertex_info is cut out of the
source and run over 20,000 random stage lists (a vertex stage anywhere, several, none, no stage at all), asked twice
each, against the scan it was: the same Info, or none, every time. Program::vertex_at must start at -1 (not looked for).

python -I -B tests/test_vertex_at.py [--cxx g++]
"""
import argparse
import os
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from srccut import block

RUN_ALL_ARGS = ["--cxx", "{cxx}"]

ROOT = Path(__file__).resolve().parents[1]

FIXTURE = r"""
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <vector>
enum VkShaderStageFlagBits : uint32_t { VK_SHADER_STAGE_VERTEX_BIT = 1, VK_SHADER_STAGE_FRAGMENT_BIT = 16, VK_SHADER_STAGE_COMPUTE_BIT = 32 };
namespace Shader { struct Info { int tag = 0; }; }
struct Stage { int nvn_stage = 0; VkShaderStageFlagBits vk_stage = VK_SHADER_STAGE_VERTEX_BIT; Shader::Info info; };
struct Program { mutable std::atomic<int8_t> vertex_at{-1}; std::vector<Stage> stages; };
@VERTEX_INFO@
// (the scan it was)
const Shader::Info* vertex_info_scan(const Program& p) {
    for (const Stage& st : p.stages)
        if (st.vk_stage == VK_SHADER_STAGE_VERTEX_BIT) return &st.info;
    return p.stages.empty() ? nullptr : &p.stages[0].info;
}
static int bad;
static void check(bool ok, const char* what) { if (!ok && bad++ < 10) std::printf("FAIL: %s\n", what); }
int main() {
    uint64_t seed = 0x9E3779B97F4A7C15ull;
    auto rnd = [&] { seed ^= seed << 13, seed ^= seed >> 7, seed ^= seed << 17; return seed; };
    for (int round = 0; round < 20000; round++) {
        Program p;
        const size_t n = rnd() % 6;
        const VkShaderStageFlagBits kinds[3] = {VK_SHADER_STAGE_VERTEX_BIT, VK_SHADER_STAGE_FRAGMENT_BIT, VK_SHADER_STAGE_COMPUTE_BIT};
        for (size_t i = 0; i < n; i++) { Stage st; st.vk_stage = kinds[rnd() % 3]; p.stages.push_back(st); }
        const Shader::Info* want = vertex_info_scan(p);
        check(vertex_info(p) == want, "the first look: as the scan");
        check(p.vertex_at.load() >= 0, "the place is kept after the first look");
        check(vertex_info(p) == want, "the kept place: as the scan");
    }
    if (!bad) std::puts("ok");
    return bad != 0;
}
"""


def compiler(given):
    """The C++ compiler: --cxx, else CXX, else the configured llvm-mingw's clang++ (LONGSHOT_MINGW), else clang++, g++ or c++
    from the path"""
    for c in (given, os.environ.get("CXX")):
        if c:
            return shutil.which(c) or c
    mingw = os.path.join(os.environ.get("LONGSHOT_MINGW", ""), "bin", "clang++.exe")
    if os.environ.get("LONGSHOT_MINGW") and os.path.isfile(mingw):
        return mingw
    for name in ("clang++", "g++", "c++"):
        if shutil.which(name):
            return shutil.which(name)
    sys.exit("no C++ compiler: give --cxx or set CXX")


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--cxx", help="the C++ compiler (else CXX, then llvm-mingw's clang++, then clang++, g++ or c++)")
    a = p.parse_args()
    a.cxx = compiler(a.cxx)
    draw = (ROOT / "gpu" / "vk" / "vk_draw.cpp").read_text(encoding="utf-8")
    shader_h = (ROOT / "gpu" / "vk" / "vk_shader.h").read_text(encoding="utf-8")
    if "mutable std::atomic<int8_t> vertex_at{-1};" not in block(shader_h, "struct Program {"):
        raise SystemExit("FAIL: Program has no vertex_at starting at -1 (not looked for)")
    code = block(draw, "const Shader::Info* vertex_info(const Program& p) {")
    if "p.vertex_at.load(" not in code or "p.vertex_at.store(" not in code:
        raise SystemExit("FAIL: vertex_info does not keep the vertex stage's place in the program")
    with tempfile.TemporaryDirectory(prefix="vertex-at-") as tmp:
        c = Path(tmp) / "fixture.cpp"
        exe = Path(tmp) / ("fixture.exe" if os.name == "nt" else "fixture")
        c.write_text(FIXTURE.replace("@VERTEX_INFO@", code), encoding="utf-8")
        subprocess.run([a.cxx, "-std=c++17", "-O1", "-Wall", "-Wextra", "-Werror", str(c), "-o", str(exe)], check=True, timeout=120)
        r = subprocess.run([str(exe)], capture_output=True, text=True, timeout=120)
        print(r.stdout, end="")
        if r.returncode or "ok" not in r.stdout:
            raise SystemExit("FAIL: vertex_info")
    print("PASS: vertex_info's kept place gives the stage the scan gave")


if __name__ == "__main__":
    main()
