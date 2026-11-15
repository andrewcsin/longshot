"""The pipeline cache's files are dropped when they were made for another translator (gpu/vk/pcache_stamp.h; no game/GPU
required): the header compiled and run against a temporary folder, and a check that vk_draw.cpp's pcache_init asks it with
program_cache_stamp before the cache file is read (keeping those of the same translator under an earlier program cache format:
pipelines_stamp_ok), drops them whether or not this start reads the file (RX_VK_PCACHE_LOAD=0, or pcache_load.h's rule, issue 388).

Then whether a start reads and writes the files at all: vk_draw.cpp's pcache_load_off, pcache_files_unused, pcache_drop_stale and
pcache_init, cut from the source and run in a process each with a made-up driver: NVIDIA's (and any other) as before, unset (read,
play files merged, saved, stamp checked), RX_VK_PCACHE_LOAD=0 or empty (nothing read, merged or saved: main's #415); MoltenVK's
(device_policy.h pcache_no_load) unset or 0: nothing read, merged, saved or stamped, and said in the log; RX_VK_PCACHE_LOAD=1 there:
as on every other driver. And in the source: no play file is written and RX_VK_LOAD=create's marker is dropped where the files
are not used.

python -I -B tests/test_pcache_stamp.py [--cxx g++]
"""
import argparse
import subprocess
import tempfile
from pathlib import Path

RUN_ALL_ARGS = ["--cxx", "g++"]

ROOT = Path(__file__).resolve().parents[1]


def block(text, marker):
    start = text.index(marker)
    end = text.index("{", start) + 1
    depth = 1
    while depth:
        depth += (text[end] == "{") - (text[end] == "}")
        end += 1
    return text[start:end]


def check_source():
    draw = (ROOT / "gpu/vk/vk_draw.cpp").read_text(encoding="utf-8")
    if '#include "pcache_stamp.h"' not in draw:
        raise SystemExit("vk_draw.cpp does not include pcache_stamp.h")
    drop = block(draw, "bool pcache_drop_stale()")
    for needle in ("pcache_stamp::check(dir, program_cache_stamp(), pipelines_stamp_ok)", "return gone.files > 0;"):
        if needle not in drop:
            raise SystemExit("vk_draw.cpp: pcache_drop_stale() no longer has: " + needle)
    # (issue 388: the files of another translator go whether or not this start reads the file: kept unread, they were 1.2 GB of
    # disk after every update on the PCs that don't read it, and a start that reads it would drop them anyway)
    if "pcache_load_off()" in drop:
        raise SystemExit("vk_draw.cpp: pcache_drop_stale() keeps another translator's files when the file is not read")
    init = block(draw, "void pcache_init()")
    # (the stale files go before anything reads them: the main file here, the play files in play_files_merge)
    if not init.index("pcache_drop_stale();") < init.index("pcache_file_read(pcache_path)") < init.index("play_files_merge()"):
        raise SystemExit("vk_draw.cpp: pcache_init() reads the cache's files before it drops those of another translator")
    # (the warm pass keeps the stage libraries in the dropped file: its record must not say they are made)
    prep = block(draw, "bool prepare_run(")
    reset = "if (!background && pcache_drop_stale() && rewarm_once.exchange(false)) prepared_for.warmed = 0;"
    if reset not in prep or not prep.index("prepare_check(") < prep.index(reset) < prep.index("prepared_for.warmed == warmed"):
        raise SystemExit("vk_draw.cpp: prepare_run() keeps the warm record when the pipeline cache's files were dropped "
                         "(the stage libraries went with them and were not made again)")
    # (a file another driver made, refused by pcache_file_read, empties the cache as a dropped one does: the noted pipelines'
    # marker goes, and create mode warms again before the game rather than compile them in play, after a driver update)
    if not init.index("pcache_file_read(pcache_path)") < init.index("pcache_file_rejected = true;") < init.index("vkCreatePipelineCache"):
        raise SystemExit("vk_draw.cpp: pcache_init() does not note a cache file it refused (another driver's) before it makes the cache")
    run = block(draw, "void precompile_run(")
    drop = "if (pcache_drop_stale() || pcache_file_rejected || pcache_files_unused()) remove(precompile_built_path().c_str());"
    if drop not in run or not run.index("pcache_init();") < run.index(drop) < run.index("const bool warms = !precompile_covers_notes();") < run.index("if (warms) precompile_warm("):
        raise SystemExit("vk_draw.cpp: precompile_run() judges the pipelines' marker before the cache's file is read, or keeps it "
                         "when another driver's file was refused (the noted pipelines compile in play after a driver update)")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cxx", default="g++")
    args = parser.parse_args()
    check_source()
    with tempfile.TemporaryDirectory(prefix="pcache-stamp-") as tmp:
        exe = Path(tmp) / "pcache-stamp"
        work = Path(tmp) / "folder"
        work.mkdir()
        subprocess.run([args.cxx, "-std=c++20", "-Wall", "-Wextra", "-Werror", str(ROOT / "tests/test_pcache_stamp.cpp"), "-o", str(exe)],
                       check=True)
        subprocess.run([str(exe), str(work)], check=True)
    check_load_decision(args.cxx)


LOAD_FIXTURE = r"""
#include <algorithm>
#include <atomic>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>
#include "longshot_env.h"
#include "pcache_stamp.h"
#include "pcache_load.h"
#include "nvidia_cache_limit.h"
#ifndef _WIN32
#include <unistd.h>
#endif
using VkResult = int;
using VkPipelineCache = void*;
enum VkDriverId { VK_DRIVER_ID_AMD_PROPRIETARY = 1, VK_DRIVER_ID_NVIDIA_PROPRIETARY = 4 };
constexpr VkResult VK_SUCCESS = 0;
enum { VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO = 17 };
struct VkPipelineCacheCreateInfo { int sType; const void* pNext = nullptr; unsigned flags = 0; size_t initialDataSize = 0; const void* pInitialData = nullptr; };
namespace compute_gate { struct CgroupMemory { uint64_t limit_mb = 0; }; inline CgroupMemory cgroup_memory() { return {}; } }
static nvidia_cache_limit::Limit nvidia_limit() { return {}; }
static struct { int device = 1; VkDriverId driver_id = VK_DRIVER_ID_AMD_PROPRIETARY; struct { bool pcache_no_load = false; } policy; } dev;
static std::string folder;
static int reads = 0, merges = 0, unused_logged = 0, created_with_data = 0;
static void logf(const char* fmt, ...) {
    char line[1024];
    va_list a;
    va_start(a, fmt);
    std::vsnprintf(line, sizeof line, fmt, a);
    va_end(a);
    if (std::strstr(line, "neither read nor written")) unused_logged++;
}
// (vk_paths.h cache_path: the game folder's cache/, here the case's folder)
static std::string cache_path(const char* name) { return folder + "/" + name; }
static uint64_t program_cache_stamp() { return 42; }
struct PipelineCacheFile {
    std::vector<uint8_t> bytes;
    static size_t cleanup_temporaries(const std::string&) { return 0; }
    size_t size() const { return bytes.size(); }
    const uint8_t* data() const { return bytes.data(); }
    bool empty() const { return bytes.empty(); }
};
static PipelineCacheFile pcache_file_read(const std::string&) { reads++; return PipelineCacheFile{std::vector<uint8_t>(64, 1)}; }
static size_t play_files_merge() { return (size_t)++merges; }
static VkResult vkCreatePipelineCache(int, const VkPipelineCacheCreateInfo* ci, const void*, VkPipelineCache* out) {
    created_with_data += ci->initialDataSize != 0;
    *out = (VkPipelineCache)&dev;
    return VK_SUCCESS;
}
static VkResult vkGetPipelineCacheData(int, VkPipelineCache, size_t* n, void*) { *n = 64; return VK_SUCCESS; }
struct PcacheFetch {   // (vk_draw.cpp's fetch lock, #190: Intel's; nothing builds here)
    explicit PcacheFetch(int, bool = true) {}
};
static VkPipelineCache pcache = nullptr;
static std::string pcache_dir, pcache_path;
static std::atomic<size_t> pcache_saved_size{0};
bool pcache_no_save = false, pcache_file_rejected = false;
static bool programs_load_at_create() { return false; }
static bool pipelines_stamp_ok(uint64_t) { return true; }
@@PIECES@@
int main(int argc, char** argv) {
    if (argc != 3) return 2;
    folder = argv[1];
    dev.policy.pcache_no_load = std::strcmp(argv[2], "moltenvk") == 0;
    pcache_init();
    uint64_t kept = 0;
    const bool stamped = pcache_stamp::read(folder + "/", &kept);
    std::printf("reads=%d created_with_data=%d merges=%d no_save=%d unused=%d stamp=%d unused_logged=%d\n", reads, created_with_data,
                merges, (int)pcache_no_save, (int)pcache_files_unused(), (int)stamped, unused_logged);
    return 0;
}
"""


def check_load_decision(cxx):
    draw = (ROOT / "gpu/vk/vk_draw.cpp").read_text(encoding="utf-8")
    fails = []
    pieces = [block(draw, "bool pcache_load_off()")]
    if "bool pcache_files_unused() {" in draw:   # (the definition, not the declaration above play_cache_save)
        pieces.append(block(draw, "bool pcache_files_unused() {"))
    else:
        fails.append("vk_draw.cpp: no pcache_files_unused")
        pieces.append("bool pcache_files_unused() { return false; }   // (the fixture's: the source has none)")
    pieces += [block(draw, "bool pcache_drop_stale()"), block(draw, "void pcache_init()")]
    # (driver, RX_VK_PCACHE_LOAD or None) -> reads, created_with_data, merges, no_save, unused, stamp, unused_logged
    cases = [("other", None, "1 1 1 0 0 1 0"), ("other", "0", "0 0 0 1 0 1 0"), ("other", "", "0 0 0 1 0 1 0"),
             ("other", "1", "1 1 1 0 0 1 0"), ("moltenvk", None, "0 0 0 1 1 1 1"), ("moltenvk", "0", "0 0 0 1 1 1 1"),
             ("moltenvk", "off", "0 0 0 1 1 1 1"), ("moltenvk", "1", "1 1 1 0 0 1 0")]
    with tempfile.TemporaryDirectory(prefix="pcache-load-") as tmp:
        tmp = Path(tmp)
        src, exe = tmp / "fixture.cpp", tmp / "fixture"
        src.write_text(LOAD_FIXTURE.replace("@@PIECES@@", "\n".join(pieces)), encoding="utf-8")
        r = subprocess.run([cxx, "-std=c++20", "-Wall", "-Wextra", "-Werror", "-Wno-unused-function", "-Wno-missing-field-initializers",
                            "-I" + str(ROOT / "gpu/vk"), "-I" + str(ROOT / "gpu/vk/compat"), str(src), "-o", str(exe)],
                           capture_output=True, text=True, timeout=120)
        if r.returncode:
            print(r.stdout + r.stderr)
            raise SystemExit("FAIL: the load decision's fixture did not build")
        for k, (driver, value, want) in enumerate(cases):
            work = tmp / ("folder-%d" % k)
            work.mkdir()
            (work / "longshot_vk_pipelines.bin").write_bytes(b"x" * 64)
            env = {"PATH": "/usr/bin:/bin"}
            if value is not None:
                env["RX_VK_PCACHE_LOAD"] = value
            out = subprocess.run([str(exe), str(work), driver], capture_output=True, text=True, timeout=30, env=env, check=True).stdout
            got = " ".join(part.split("=")[1] for part in out.split())
            if got != want:
                fails.append("%s, RX_VK_PCACHE_LOAD %s: %s, expected %s (%s)" % (driver, "unset" if value is None else repr(value), got,
                                                                                want, out.strip()))
    # (in the source: play files neither written nor read, and the create marker dropped, where the files are not used)
    play = block(draw, "void play_cache_save(int wait_ms")   # (#190: the fetch lock's wait and queue)
    if not play[play.index("{") + 1:].lstrip().startswith("if (pcache_files_unused()) return;"):
        fails.append("vk_draw.cpp: play_cache_save writes a play file where the cache's files are not used")
    if "if (pcache_drop_stale() || pcache_file_rejected || pcache_files_unused()) remove(precompile_built_path().c_str());" not in block(draw, "void precompile_run("):
        fails.append("vk_draw.cpp: precompile_run keeps RX_VK_LOAD=create's marker where the cache's files are not used")
    if fails:
        raise SystemExit("FAIL:\n  " + "\n  ".join(fails))
    print("ok: %d starts: the cache's files read, merged, saved and stamped as before on other drivers; on MoltenVK none of it "
          "unless RX_VK_PCACHE_LOAD=1" % len(cases))


if __name__ == "__main__":
    main()
