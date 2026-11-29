"""Check the actor turf fade, footprint scaling, storage capacity, and submission snapshot.

python -I -B tests/test_turf_budget.py [--cxx clang++]
"""
# SPDX-License-Identifier: GPL-3.0-or-later
import argparse
import os
from pathlib import Path
import subprocess
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parent))
from srccut import block  # noqa: E402

RUN_ALL_ARGS = ["--cxx", "{cxx}"]
SHADER = Path(__file__).resolve().parents[1] / "gpu/vk/host_shaders/turf_population.comp"
RENDERER = SHADER.parents[1]

DRIVER = r"""
#include <algorithm>
#include <array>
#include <cassert>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <mutex>
#include <thread>
#include <utility>
#include <vector>
#include "sim_turf_population.h"
using uint = unsigned;
@CONSTANTS@
uint counts[ring_capacity]{}, offsets[ring_capacity]{};
uint end_ring, demand, dispatch_words[4]{};
struct {
    uint quota, budget;
    float fade_start_fraction;
    float patch_radius_min, patch_radius_step, inverse_reference_radius;
    uint dispatch_base;
    float fade_power = 1.0f;
} pc;
float clamp(float x, float lo, float hi) { return std::clamp(x, lo, hi); }
float max(float a, float b) { return std::max(a, b); }
@SHADER@
@SNAPSHOT@

int main() {
    snapshot_test::check();
    pc = {80, 10000000, 0.25f};
    for (float reach : {64.0f, 100.0f}) {
        assert(density_at(0.0f) == 80.0f);
        assert(density_at((reach * 0.25f) / reach) == 80.0f);
        assert(density_at((reach * 0.625f) / reach) == 40.0f);
        assert(density_at(1.0f) == 0.0f);
    }
    pc.fade_start_fraction = 0.0f;
    assert(density_at(0.5f) == 40.0f);
    assert(density_at(1.1f) == 0.0f);
    pc.fade_start_fraction = 0.25f;
    pc.fade_power = 3.0f;
    assert(density_at(0.2f) == 80.0f && density_at(0.25f) == 80.0f);
    assert(density_at(0.625f) == 10.0f && density_at(1.0f) == 0.0f);
    pc.fade_power = 1.0f;

    const auto requested = [](float fade_start) {
        pc.fade_start_fraction = fade_start;
        uint count = 0;
        for (uint n = 0; n < 86; ++n) {
            const float d = (float(n) + 0.5f) / 86.0f;
            for (uint dither = 0; dither < dither_bins; ++dither)
                count += blade_count(footprint_density(density_at(d), footprint_bins - 1), dither);
        }
        return count;
    };
    constexpr float fade_start = mkwvk::sim_turf_population::fade_start_fraction;
    static_assert(fade_start == 0.43f);
    const uint near_fade = requested(0.06f);
    const uint far_fade = requested(fade_start);
    assert(near_fade < far_fade * 4 / 5);

    // A narrow footprint uses a quarter of the blades for half the radius.
    pc.patch_radius_min = 0.0f;
    pc.patch_radius_step = 0.8f / 255.0f;
    pc.inverse_reference_radius = 2.5f;
    pc.quota = 80;
    const uint half_radius = footprint_bin(64);
    const uint full_radius = footprint_bin(128);
    const uint smallest = footprint_bin(1);
    assert(full_radius == footprint_bins - 1);
    assert(blade_count(footprint_density(80.0f, full_radius), 0) == 80);
    assert(blade_count(footprint_density(80.0f, half_radius), 0) == 20);
    assert(blade_count(footprint_density(80.0f, smallest), 0) == 10);
    assert(blade_count(footprint_density(40.0f, smallest), 0) == 5);
    assert(blade_count(footprint_density(0.0f, smallest), dither_bins - 1) == 0);
    assert(blade_count(footprint_density(0.0f, half_radius), dither_bins - 1) == 0);
    using mkwvk::sim_turf_population::max_blades_per_patch;
    pc.quota = max_blades_per_patch;
    pc.fade_start_fraction = fade_start;
    assert(blade_count(footprint_density(density_at(fade_start), full_radius), 0) == 150);
    assert(density_at(0.5f) < 150.0f);
    assert(blade_count(footprint_density(density_at((fade_start + 1.0f) * 0.5f), full_radius), 0) == 75);
    assert(blade_count(footprint_density(density_at(fade_start), smallest), 0) == 18);
    pc.quota = 16;
    assert(blade_count(footprint_density(16.0f, smallest), 0) == 5);
    pc.quota = 3;
    assert(blade_count(footprint_density(3.0f, smallest), 0) == 3);
    pc.quota = 0;
    assert(footprint_density(0.0f, smallest) == 0.0f);

    counts[0] = 65;
    counts[2] = 45;
    counts[3] = 3;
    for (const auto& [budget, rings, blades] : {std::array{113u, 4u, 113u}, std::array{110u, 3u, 110u},
                                               std::array{109u, 2u, 65u}, std::array{64u, 0u, 0u}}) {
        pc.budget = budget;
        std::fill_n(offsets, 4, UINT32_MAX);
        assign_ring_offsets(4);
        assert(demand == 113 && end_ring == rings);
        assert(dispatch_words[0] == (blades + 63) / 64 && dispatch_words[3] == blades);
        uint first = 0;
        for (uint ring = 0; ring < 4; ++ring) {
            assert(offsets[ring] == (ring < rings ? first : UINT32_MAX));
            first += counts[ring];
        }
    }
    using mkwvk::sim_turf_population::AutoFade;
    using mkwvk::sim_turf_population::Limits;
    constexpr Limits roomy{34'000'000, 35'000'000, 36'000'000};
    static_assert(roomy.capacity() == 34'000'000);
    constexpr uint32_t limit = 65'535;
    static_assert(mkwvk::sim_turf_population::default_density == 70);
    static_assert(mkwvk::sim_turf_population::default_reach == 35);
    using namespace mkwvk::sim_turf_population;
    static_assert(matching_preset({0, 57}) == 0 && preset_settings(0, {70, 57}).reach == 57);
    static_assert(matching_preset({30, 20}) == 1);
    static_assert(matching_preset(default_settings) == 2);
    static_assert(matching_preset({150, 50}) == 3);
    static_assert(matching_preset({150, 100}) == preset_count - 1);
    static_assert(matching_preset({70, 36}) == custom_preset);
    static_assert(step_preset(custom_preset, 1) == 0 && step_preset(custom_preset, -1) == preset_count - 1);
    static_assert(step_preset(0, -1) == preset_count - 1 && step_preset(preset_count - 1, 1) == 0);
    AutoFade fade;
    assert(fade.begin(1, 100) == 1);
    fade.observe(1, 1, 100, limit - 1, limit);
    fade.observe(1, 1, 101, limit, limit);
    assert(fade.begin(1, 102) == 1 && fade.trigger_groups == 0);
    fade.observe(1, 1, 102, limit + 1, limit);
    assert(fade.begin(1, 103) == 2 && fade.trigger_groups == limit + 1);
    fade.observe(1, 1, 102, 70'000, limit);  // queued sample from the old curve
    assert(fade.begin(1, 103) == 2);
    for (uint frame : {281u, 461u, 10'000u}) {
        fade.observe(1, 2, frame, 30'000, limit);
        assert(fade.begin(1, frame + 1) == 2);
    }
    fade.observe(1, 2, 10'001, limit + 50, limit);
    assert(fade.begin(1, 10'002) == 3 && fade.trigger_groups == limit + 1);
    assert(fade.begin(2, 10'003) == 1);
    fade.observe(1, 1, 10'003, limit + 1, limit);  // queued sample from the old settings
    assert(fade.begin(2, 10'004) == 1 && fade.trigger_groups == 0);
    std::puts("PASS: percentage fade, footprint scaling, storage capacity, and automatic workgroup ceiling");
}
"""

SNAPSHOT_DRIVER = r"""
namespace mkwvk::cxx_escape {
void spawn_needed(const char*, void(*)()) {}
}
namespace snapshot_test {
@ACTOR@;
enum JobKind { JOB_SUBMIT };
struct nvn_tex {};
struct nvn_view {};
struct nvn_samp_par {};
struct nvn_prog {};
@JOB@;

float live_x = 0;
bool live_valid = false;
bool actor_path = true, asynchronous = false, ordered = true;
int reads = 0;
int read_actor(float position[3]) {
    reads++;
    if (!live_valid) return 0;
    position[0] = live_x;
    position[1] = live_x + 1;
    position[2] = live_x + 2;
    return 1;
}
struct Host { int (*turf_actor_position)(float[3]) = read_actor; } test_host, *host = &test_host;
bool sim_turf_pools_on() { return actor_path; }
bool async_on() { return asynchronous; }
bool sync_waits_on() { return ordered; }
struct FpsRender {};
struct ReplayPin {};
std::mutex sync_order_mu, submit_order_mu;
std::map<uint64_t, uint64_t> q_last, value_queue;
uint64_t q_values = 0;
void memory_capture_submit() { live_x += 100; live_valid = false; }
uint64_t memory_check_capture_seq() { return 0; }
void memory_check_expect_capture(uint64_t) {}
void gf_note_value(uint64_t) {}
void sync_watch() {}
void update_blocked() {}
void bh_note_waits(const uint64_t*, int) {}
TurfActorSnapshot synchronous_snapshot;
void submit_job(std::vector<uint64_t>&, uint64_t, uint64_t, const TurfActorSnapshot& snapshot) {
    synchronous_snapshot = snapshot;
}
void do_submit(const uint64_t*, int, const TurfActorSnapshot& snapshot) { synchronous_snapshot = snapshot; }
Job pending{JOB_SUBMIT};
void enqueue(Job job) { pending = std::move(job); }
@SUBMIT@

void check() {
    const uint64_t commands = 123;
    live_x = 10;
    live_valid = true;
    submit_q(&commands, 1, 7);
    assert(synchronous_snapshot.valid && synchronous_snapshot.position[0] == 10 &&
           synchronous_snapshot.position[1] == 11 && synchronous_snapshot.position[2] == 12);
    ordered = false;
    live_x = 20;
    live_valid = true;
    submit_q(&commands, 1, 7);
    assert(synchronous_snapshot.valid && synchronous_snapshot.position[0] == 20);
    asynchronous = true;
    live_x = 30;
    live_valid = true;
    submit_q(&commands, 1, 7);
    const Job first = std::move(pending);
    submit_q(&commands, 1, 7);
    assert(first.turf_actor.valid && first.turf_actor.position[0] == 30 && first.handles[0] == commands);
    assert(!pending.turf_actor.valid);
    actor_path = false;
    submit_q(&commands, 1, 7);
    assert(reads == 4 && !pending.turf_actor.valid);
}
}
"""


def cut_replay_snapshot():
    replay = (RENDERER / "vk_replay.cpp").read_text(encoding="utf-8")
    draw = (RENDERER / "vk_draw.cpp").read_text(encoding="utf-8")
    turf = (RENDERER / "sim_turf_dispatch.h").read_text(encoding="utf-8")
    if "host->turf_actor_position" in turf:
        raise SystemExit("FAIL: actor turf reads Link's live position during replay")
    submit = block(replay, "void submit_q(")
    job = block(replay, "void submit_job(")
    run = block(replay, "bool run_submit(")
    resume = block(replay, "void resume_queue(")
    for name, source, markers in (
        ("submitting thread", submit, ("capture_turf_actor()", "submit_job(h, value, queue, turf_actor)",
                                       "return do_submit(handles, n, turf_actor)", "j.turf_actor = capture_turf_actor()")),
        ("replay thread", replay, ("submit_job(j.handles, j.value, j.queue, j.turf_actor)",)),
        ("blocked queue", job, ("push_back({std::move(handles), value, turf_actor})",)),
        ("stopped submission", run, ("q.turf_actor = turf_actor", "replay_handle(cmd,", "turf_actor, may_stop);")),
        ("resume", resume, ("q.turf_actor, q.cb", "s.turf_actor, 0")),
        ("benchmark", block(replay, "void bench_replay("), ("submit.turf_actor",)),
        ("population", draw, ("turf_populate(cmd, s, stage, indirect, turf_actor",)),
    ):
        if any(marker not in source for marker in markers):
            raise SystemExit(f"FAIL: actor turf snapshot is missing from {name}")
    header = (RENDERER / "vk_draw.h").read_text(encoding="utf-8")
    capture = block(replay, "TurfActorSnapshot capture_turf_actor(")
    return (SNAPSHOT_DRIVER.replace("@ACTOR@", block(header, "struct TurfActorSnapshot {"))
            .replace("@JOB@", block(replay, "struct Job {"))
            .replace("@SUBMIT@", capture + "\n" + submit))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cxx", default="clang++")
    args = parser.parse_args()
    snapshot = cut_replay_snapshot()
    source = SHADER.read_text(encoding="utf-8")
    constants = "\n".join(line for line in source.splitlines()
                          if line.startswith(("const uint ring_capacity ", "const uint dither_bins ",
                                              "const uint footprint_bins ")))
    functions = "\n".join(block(source, name, where=SHADER) for name in (
        "float density_at(", "uint blade_count(", "uint footprint_bin(", "float footprint_density(",
        "void assign_ring_offsets("))
    with tempfile.TemporaryDirectory(prefix="turf-budget-") as tmp:
        src = Path(tmp) / "budget.cpp"
        exe = Path(tmp) / ("budget.exe" if os.name == "nt" else "budget")
        src.write_text(DRIVER.replace("@CONSTANTS@", constants).replace("@SHADER@", functions)
                       .replace("@SNAPSHOT@", snapshot), encoding="utf-8")
        env = os.environ.copy()
        env["PATH"] = str(Path(args.cxx).resolve().parent) + os.pathsep + env.get("PATH", "")
        subprocess.run([args.cxx, "-std=c++20", "-O2", "-I", str(RENDERER), str(src), "-o", str(exe)], check=True, env=env)
        subprocess.run([str(exe)], check=True, env=env)


if __name__ == "__main__":
    main()
