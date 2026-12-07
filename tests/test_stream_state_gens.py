"""Every NVN state the replay keeps takes a bind_gen base no other state has had (vk_replay.cpp state_gens_fresh): a queue's
state (use_queue_state) and a Direct stream's own state (ReplayStream's constructor). The caches keyed on a state's address
and its generations then never take another state's entries, even one made where a freed state was: vk_bank.cpp's
pointer_table memo, a per-thread memo that stays out of the context because vk_bank.cpp is stamped (shader_stamp.rs).

Compiles the real pointer_table (vk_bank.cpp) and the real state_gens_fresh (vk_replay.cpp) against stubs. Two streams are
made one after the other at the same address, on one thread, their storage buffers pointing at different pools: the second
must get its own table, not the first's. A copy whose state_gens_fresh does nothing must fail the same check.

python -I -B tests/test_stream_state_gens.py [--cxx clang++]
"""
import argparse
from pathlib import Path
import re
import subprocess
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parent))
from srccut import block   # noqa: E402

RUN_ALL_ARGS = ["--cxx", "{cxx}"]

ROOT = Path(__file__).resolve().parents[1]

FIXTURE = r"""
#include <algorithm>
#include <array>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <map>
#include <new>
constexpr int kNvnStages = 8;
struct nvn_p_bind_buf { uint64_t addr = 0, size = 0; };
struct NvnState {
    uint64_t bind_gen = 0, rt_serial = 0;
    uint64_t tex_gen[kNvnStages] = {}, ssbo_gen[kNvnStages] = {};
    nvn_p_bind_buf ssbo[kNvnStages][16] = {};
};
// (guest memory: 8-byte words; two pools of 1 GB, at 8 GB and 12 GB)
std::map<uint64_t, uint64_t> guest;
bool memory_read_as_submitted(uint64_t addr, void* dst, uint64_t n) {
    for (uint64_t i = 0; i < n; i += 8) {
        const uint64_t w = guest.count(addr + i) ? guest[addr + i] : 0;
        std::memcpy((char*)dst + i, &w, 8);
    }
    return true;
}
uint64_t gpu_pool_start(uint64_t gpu) { return gpu & ~((1ull << 30) - 1); }
uint64_t gpu_pool_end(uint64_t gpu) { return gpu_pool_start(gpu) + (1ull << 30); }
struct { uint64_t gpu_guest(uint64_t v) { return v; } } host_obj, *host = &host_obj;
struct { struct { struct { uint64_t maxStorageBufferRange = 1ull << 27; } limits; } props; } dev;
@POINTER_TABLE@
@GENS@
// (vk_replay.cpp's ReplayStream: its constructor gives its own state a base of its own)
struct Stream {
    NvnState own_state;
    std::array<uint64_t, 8> state_ubo_gen_arr{};
    Stream() { state_gens_fresh(own_state, state_ubo_gen_arr.data()); }
};
int main() {
    alignas(Stream) static unsigned char at[sizeof(Stream)];
    guest[0x10000000] = 0x200000000ull;   // (stream A's storage buffer: a pointer into the pool at 8 GB)
    guest[0x20000000] = 0x300000000ull;   // (stream B's: into the pool at 12 GB)
    Stream* a = new (at) Stream;
    a->own_state.ssbo[0][0] = {0x10000000, 16};
    const uint64_t first = pointer_table(a->own_state, 0)[0].addr;
    a->~Stream();
    Stream* b = new (at) Stream;   // (made where A was: the same state address, the same thread's memo)
    b->own_state.ssbo[0][0] = {0x20000000, 16};
    const uint64_t second = pointer_table(b->own_state, 0)[0].addr;
    b->~Stream();
    std::printf("stream A's table at %#llx, stream B's at %#llx\n", (unsigned long long)first, (unsigned long long)second);
    if (first != 0x200000000ull || second != 0x300000000ull) {
        std::printf("FAIL: the second stream read the first one's pointer table\n");
        return 1;
    }
    std::printf("PASS\n");
    return 0;
}
"""


def build_run(cxx, tmp, name, code):
    cpp, exe = tmp / (name + ".cpp"), tmp / (name + ".exe")
    cpp.write_text(code, encoding="utf-8")
    subprocess.run([cxx, "-std=c++20", "-O1", "-Wall", "-Wextra", "-Werror", str(cpp), "-o", str(exe)], check=True)
    return subprocess.run([str(exe)], capture_output=True, text=True, timeout=60)


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--cxx", default="g++")
    a = p.parse_args()
    vk = ROOT / "gpu" / "vk"
    replay = (vk / "vk_replay.cpp").read_text(encoding="utf-8")
    bank = (vk / "vk_bank.cpp").read_text(encoding="utf-8")
    gens = block(replay, "void state_gens_fresh(NvnState& s, uint64_t* ubo_gen) {")
    base = re.search(r"^std::atomic<uint64_t> state_gen_base\{0\};", replay, re.M)
    if not base:
        raise SystemExit("FAIL: vk_replay.cpp has no state_gen_base, the bases' counter")
    # (both places a state is made take a base of their own)
    if "ReplayStream() { state_gens_fresh(own_state, state_ubo_gen_arr.data()); }" not in block(replay, "struct ReplayStream {"):
        raise SystemExit("FAIL: a Direct stream's own state is made without a base of its own")
    if "state_gens_fresh(*s, ug);" not in block(replay, "void use_queue_state(uint64_t queue) {"):
        raise SystemExit("FAIL: a queue's state is used without a base of its own")
    table = "struct PointerEntry { uint64_t addr, size; };\nconstexpr uint32_t kPointerEntries = 3;\n"
    table += block(bank, "const PointerEntry* pointer_table(const NvnState& s, int stage) {")
    code = FIXTURE.replace("@POINTER_TABLE@", table).replace("@GENS@", base.group(0) + "\n" + gens)
    with tempfile.TemporaryDirectory(prefix="stream-gens-") as td:
        tmp = Path(td)
        r = build_run(a.cxx, tmp, "real", code)
        print(r.stdout.strip())
        if r.returncode:
            raise SystemExit("FAIL: two streams at one address shared pointer_table's memo")
        body = gens[gens.index("{") + 1:gens.rindex("}")]
        broken = code.replace(body, "\n    (void)s, (void)ubo_gen;\n")
        r = build_run(a.cxx, tmp, "broken", broken)
        if r.returncode == 0:
            raise SystemExit("FAIL: a copy with no fresh base passed: the check does not see the memo's collision")
        print("broken copy (no fresh base) caught: " + r.stdout.strip().splitlines()[-1])
    print("PASS: each stream's state takes a bind_gen base of its own; a state at a freed one's address misses its memo")


if __name__ == "__main__":
    main()
