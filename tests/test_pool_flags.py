"""Verify NVN2 pool-flag PC policy and host-to-Vulkan plumbing without game files."""
import argparse
import os
import re
import subprocess
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent

RUN_ALL_ARGS = ["--cxx", "{cxx}"]

CXX_TEST = r'''
#include <cassert>
#include <cstdint>
#include <vector>
#include "gpu/vk/pool_flags_policy.h"

struct Pool {
    uint64_t lo = 0, hi = 0;
    uint32_t nvn_flags = 0;
    uint64_t reach = 0;
};

int main() {
    using namespace pool_flags_policy;
    // Flag bit classification (from gpu/render/nvn_api.h)
    assert(is_gpu_only(0x1u));            // CPU_NO_ACCESS
    assert(is_gpu_only(0x21u));           // CPU_NO_ACCESS | GPU_CACHED
    assert(is_gpu_only(0xa1u));           // CPU_NO_ACCESS | GPU_CACHED | COMPRESSIBLE
    assert(!is_gpu_only(0x100u));         // PHYSICAL alone does not disallow CPU mapping
    assert(is_gpu_only(0x101u));          // CPU_NO_ACCESS | PHYSICAL
    assert(!is_gpu_only(0x102u));         // CPU_UNCACHED | PHYSICAL (CPU-mappable)
    assert(!is_gpu_only(0x104u));         // CPU_CACHED | PHYSICAL (CPU-mappable)
    assert(!is_gpu_only(0x0u));           // default
    assert(!is_gpu_only(0x2u));           // CPU_UNCACHED
    assert(!is_gpu_only(0x4u));           // CPU_CACHED
    assert(!is_gpu_only(0x12u));          // CPU_UNCACHED | GPU_UNCACHED
    assert(!is_gpu_only(0x22u));          // CPU_UNCACHED | GPU_CACHED
    assert(!is_gpu_only(0x24u));          // CPU_CACHED | GPU_CACHED
    assert(!is_gpu_only(0x40u));          // SHADER_CODE alone is NOT CPU_NO_ACCESS
    assert(!is_gpu_only(0x62u));          // CPU_UNCACHED | GPU_CACHED | SHADER_CODE
    assert(!is_gpu_only(0x64u));          // CPU_CACHED | GPU_CACHED | SHADER_CODE

    std::vector<Pool> pools = {
        {0x10000, 0x20000, 0x21u},        // GPU-only
        {0x20000, 0x30000, 0xa1u},        // contiguous GPU-only
        {0x40000, 0x50000, 0x104u},       // CPU_CACHED | PHYSICAL (CPU-accessible)
        {0x50000, 0x60000, 0x101u},       // CPU_NO_ACCESS | PHYSICAL
    };
    set_reach(pools);
    assert(!range_all_gpu_only(0x10000, 0x10000, pools)); // empty
    assert(range_all_gpu_only(0x10000, 0x20000, pools));
    assert(range_all_gpu_only(0x12000, 0x28000, pools));  // spans two GPU-only pools
    assert(!range_all_gpu_only(0x20000, 0x38000, pools)); // gap at 0x30000..0x40000
    assert(!range_all_gpu_only(0x40000, 0x60000, pools)); // mixed CPU_CACHED|PHYSICAL + CPU_NO_ACCESS
    assert(range_all_gpu_only(0x50000, 0x60000, pools));  // CPU_NO_ACCESS | PHYSICAL alone

    // Overlapping pools: if any overlapping pool is CPU-accessible, return false
    std::vector<Pool> overlap = {
        {0x10000, 0x30000, 0x24u},
        {0x10000, 0x20000, 0x21u},
    };
    set_reach(overlap);
    assert(!range_all_gpu_only(0x10000, 0x20000, overlap));

    // Nested overlap: a long CPU-accessible pool started before shorter GPU-only ones; [0x40000, 0x50000) lies in it and in
    // the GPU-only [0x30000, 0x80000), past the GPU-only [0x10000, 0x20000) between them in the sorted order
    std::vector<Pool> nested = {
        {0x00000, 0x100000, 0x24u},
        {0x10000, 0x20000, 0x21u},
        {0x30000, 0x80000, 0x21u},
    };
    set_reach(nested);
    assert(!range_all_gpu_only(0x40000, 0x50000, nested));
    nested[0].nvn_flags = 0x21u;   // (the same layout, all GPU-only)
    assert(range_all_gpu_only(0x40000, 0x50000, nested));
    assert(range_all_gpu_only(0x00000, 0x100000, nested));
    return 0;
}
'''


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--cxx", default="clang++")
    a = p.parse_args()

    api = (ROOT / "gpu/vk/vk_api.h").read_text(encoding="utf-8")
    ver = int(re.search(r"#define MKWVK_API_VERSION (\d+)", api).group(1))
    assert ver >= 90, f"MKWVK_API_VERSION must be >= 90, gpu_pools_flags' version (got {ver})"
    assert "gpu_pools_flags" in api

    nvn = (ROOT / "host/nvn_native.c").read_text(encoding="utf-8")
    assert "hos_gpu_track_flags(o->gpu, o->size, o->flags, 1)" in nvn
    assert "hos_gpu_track_flags(o->gpu, o->size, o->flags, 0)" in nvn
    assert "hos_gpu_note_host_write(" in nvn

    nvdrv = (ROOT / "host/nvdrv.c").read_text(encoding="utf-8")
    assert "hos_gpu_pools_with_flags" in nvdrv
    assert "HOS_NVN_POOL_GPU_ONLY" in nvdrv

    backend = (ROOT / "host/rx_backend.c").read_text(encoding="utf-8")
    assert "hos_gpu_pools_with_flags" in backend
    assert "hos_gpu_take_host_writes" in backend

    mem = (ROOT / "gpu/vk/vk_memory.cpp").read_text(encoding="utf-8")
    assert '#include "pool_flags_policy.h"' in mem
    assert "pool_flags_policy::is_gpu_only" in mem
    assert "pool_flags_policy::range_all_gpu_only" in mem

    with tempfile.TemporaryDirectory(prefix="pool-flags-") as tmp:
        cpp = Path(tmp) / "test.cpp"
        exe = Path(tmp) / ("test.exe" if os.name == "nt" else "test")
        cpp.write_text(CXX_TEST, encoding="utf-8")
        subprocess.run(
            [a.cxx, "-std=c++20", "-O1", "-Wall", "-Wextra", "-Werror",
             f"-I{ROOT}", str(cpp), "-o", str(exe)],
            check=True,
        )
        subprocess.run([str(exe)], check=True)
    print("ok: pool_flags_policy and host/Vulkan NVN2 pool-flag plumbing")


if __name__ == "__main__":
    main()
