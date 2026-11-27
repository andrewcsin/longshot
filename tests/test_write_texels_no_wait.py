"""Execute write_texels and its render-thread job: with the render thread a WriteTexels waits for no GPU work.

A WriteTexels is the game's CPU write into a texture's memory; on the console it waits for nothing. The renderer first
waited for all GPU work (finish(): the queue empty and the GPU done with everything pushed) and took replay_mu, on the
game's thread: OoT's job workers write small textures (4x1 to 4x4x6 RGBA8) in its parallel jobs, and every other worker
waited in the job barrier behind that one. With the render thread the texels now go into memory at once, and the
bookkeeping (texture_texels_written) is a job the render thread runs in order with the submits, under replay_mu.
RX_VK_TEXELS_NO_WAIT=0, and the replay on the submitting thread, keep the wait.
write_texels, texels_written_job and the job's case are cut from gpu/vk/vk_replay.cpp and run against stand-ins, one mode a
process (the switch is read once). No GPU or game.

python -I -B tests/test_write_texels_no_wait.py [--cxx g++]
"""
import argparse
import os
from pathlib import Path
import subprocess
import sys
import tempfile

RUN_ALL_ARGS = ["--cxx", "{cxx}"]

ROOT = Path(__file__).resolve().parents[1]

FIXTURE = r"""
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <vector>
struct Layout { uint64_t size = 4096; };
struct nvn_tex { uint64_t gpu = 0; int id = 0; Layout L; };
struct Host { uint64_t gpu_guest(uint64_t gpu) { return gpu; } };
static Host the_host;
[[maybe_unused]] static Host* host = &the_host;
static uint64_t written_back_at = 0;   // (a texture there has a page written back from a mirror before)
[[maybe_unused]] static bool memory_writeback_ever(uint64_t guest, uint64_t size) {
    return written_back_at && written_back_at >= guest && written_back_at < guest + size;
}
[[maybe_unused]] static bool env_on(const char*) { return false; }
[[maybe_unused]] static void logf(const char*, ...) {}
struct NVNcopyRegion { int width = 0; };
struct Mu {   // (replay_mu: whether it is held, without a second lock by its own thread)
    bool held = false;
    void lock() { held = true; }
    void unlock() { held = false; }
};
static Mu replay_mu;
static bool async = true;
static int switch_value = -1;   // (-1: unset)
[[maybe_unused]] static bool async_on() { return async; }
[[maybe_unused]] static bool env_on_or(const char*, int def) { return switch_value < 0 ? def != 0 : switch_value != 0; }
static int finishes;
static void finish() { finishes++; }
struct Call { bool write, bookkeeping, locked; };
static std::vector<Call> reads;
static bool texture_read_texels(const nvn_tex* t, unsigned, unsigned, const NVNcopyRegion*, uint8_t*, uint64_t, uint64_t,
                                bool write, bool bookkeeping = true) {
    reads.push_back({write, bookkeeping, replay_mu.held});
    return t && t->gpu;   // (false: nothing copied, as vk_texture.cpp's early returns)
}
static std::vector<int> written;
static bool written_locked;
[[maybe_unused]] static void texture_texels_written(const nvn_tex* t) {
    written.push_back(t->id);
    written_locked = replay_mu.held;
}
enum JobKind { JOB_SUBMIT, JOB_TEXELS_WRITTEN };
struct Job { JobKind kind; nvn_tex tex{}; bool has_tex = false; };
static std::vector<Job> jobs;
[[maybe_unused]] static void enqueue(Job&& j) { jobs.push_back(std::move(j)); }
/* JOB_FN */
/* WRITE_TEXELS */
static void run_job(Job& j) {
    switch (j.kind) {
        /* CASE */
        default: break;
    }
}
static int failures;
static void expect(bool good, const char* what) {
    std::printf("%s  %s\n", good ? "ok  " : "FAIL", what);
    failures += !good;
}
int main(int argc, char** argv) {
    const char* mode = argc > 1 ? argv[1] : "async";
    if (!std::strcmp(mode, "off")) switch_value = 0;
    if (!std::strcmp(mode, "sync")) async = false;
    nvn_tex t;
    t.gpu = 0x1000, t.id = 7;
    NVNcopyRegion r{4};
    uint8_t texels[64] = {};
    write_texels(&t, 0, 0, &r, texels, 16, 64);
    const bool one = reads.size() == 1 && reads[0].write;
    if (!std::strcmp(mode, "async")) {
        expect(finishes == 0, "the render thread: a WriteTexels waits for no GPU work (no finish)");
        expect(one && !reads[0].locked, "the texels are written at once, without replay_mu");
        expect(one && !reads[0].bookkeeping, "the write leaves its bookkeeping to the render thread");
        expect(jobs.size() == 1 && jobs[0].kind == JOB_TEXELS_WRITTEN && jobs[0].has_tex && jobs[0].tex.id == 7,
               "the bookkeeping is a job of the render thread's, for that texture");
        for (Job& j : jobs) run_job(j);
        expect(written.size() == 1 && written[0] == 7 && written_locked, "the job does the texture's bookkeeping under replay_mu");
        // a WriteTexels that copies nothing (no storage, no region or no block size: texture_read_texels false): no job, as
        // without the switch, where the early return skipped the bookkeeping too
        nvn_tex none;
        none.gpu = 0, none.id = 8;
        jobs.clear();
        write_texels(&none, 0, 0, &r, texels, 16, 64);
        expect(jobs.empty(), "a write that copied nothing schedules no bookkeeping");
        // a texture with a page written back from a mirror before: as without the switch (an earlier submit's write-back
        // would put its capture's older copy over the texels: tests/test_write_texels_coherency.py)
        nvn_tex back;
        back.gpu = 0x9000, back.id = 9;
        written_back_at = 0x9000 + 100;
        reads.clear(), jobs.clear();
        write_texels(&back, 0, 0, &r, texels, 16, 64);
        expect(finishes == 1 && reads.size() == 1 && reads[0].locked && reads[0].bookkeeping && jobs.empty(),
               "a texture whose pages were written back before: all GPU work first, the write and its bookkeeping under replay_mu");
    } else {
        const char* what = !std::strcmp(mode, "off") ? "RX_VK_TEXELS_NO_WAIT=0" : "without the render thread";
        char line[160];
        std::snprintf(line, sizeof line, "%s: all GPU work first (finish), then the write and its bookkeeping under replay_mu", what);
        expect(finishes == 1 && one && reads[0].locked && reads[0].bookkeeping && jobs.empty(), line);
    }
    if (failures) return 1;
    std::printf("PASS (%s)\n", mode);
    return 0;
}
"""


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--source", type=Path, default=ROOT)
    p.add_argument("--cxx", default=os.environ.get("CXX", "g++"))
    a = p.parse_args()
    sys.path.insert(0, str(Path(__file__).resolve().parent))   # (python -I leaves the check's own folder off the path)
    from srccut import block
    source = (a.source / "gpu/vk/vk_replay.cpp").read_text(encoding="utf-8")
    fixture = FIXTURE.replace("/* WRITE_TEXELS */", block(source, "void write_texels(const nvn_tex* t, unsigned level,"))
    job_fn = "void texels_written_job(const nvn_tex* t) {"
    fixture = fixture.replace("/* JOB_FN */", block(source, job_fn) if job_fn in source else "")
    case = "case JOB_TEXELS_WRITTEN: {"
    fixture = fixture.replace("/* CASE */", block(source, case) if case in source else "")
    with tempfile.TemporaryDirectory(prefix="texels-no-wait-") as temp:
        src = Path(temp) / "texels_no_wait.cpp"
        exe = Path(temp) / "texels_no_wait.exe"   # (the name llvm-mingw writes on Windows; any name runs on Linux)
        src.write_text(fixture, encoding="utf-8")
        subprocess.run([a.cxx, "-std=c++20", "-O1", "-Wall", "-Wextra", "-Werror", str(src), "-o", str(exe)], check=True)
        code = 0
        for mode in ("async", "off", "sync"):
            r = subprocess.run([str(exe), mode], text=True, capture_output=True, timeout=20)
            print(r.stdout, end="")
            code = code or r.returncode
        raise SystemExit(code)


if __name__ == "__main__":
    main()
