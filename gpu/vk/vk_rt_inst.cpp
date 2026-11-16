// The ray tracing scene's persistent instance store: the mode, the frame's begin and end, the upload of the rows that changed (vk_rt_inst.h).
#include "vk_rt_inst.h"

#include <cstdlib>
#include <cstring>
#include <utility>

#include "vk_internal.h"

namespace mkwvk::rt::inst {
namespace {

struct State {
    Mode mode = Mode::kOff;
    bool read = false, active = false, again = true, told_forced = false, reset = false;
    uint64_t frame = 0, resynced = 0;
    uint32_t kept = 0;
    std::vector<Run> runs, tab;
    bool tab_taken = false, tab_all = false;
    // the period's numbers
    uint64_t logged = 0, frames = 0, rows = 0, run_n = 0, dyn_rows = 0, placed = 0, resyncs = 0, checked_frames = 0, compared = 0, bad_frames = 0, bad_total = 0, told = 0, bad_period = 0, deferred = 0;
    uint64_t why[(size_t)Why::kCount]{}, sent = 0, woken = 0, aged = 0;
    Store store;
};
State& st() {
    static State& s = *new State;   // (never destroyed: the process leaves with the device alive)
    return s;
}

Mode read_mode() {
    const char* e = getenv("RX_VK_RT_PERSIST");
    if (!e || !*e) return Mode::kOn;   // (on by default)
    if (!strcmp(e, "check")) return Mode::kCheck;
    return atoi(e) != 0 ? Mode::kOn : Mode::kOff;
}

}   // namespace

Mode mode() {
    State& S = st();
    if (!S.read) {
        S.read = true;
        S.mode = read_mode();
        const char* e = getenv("RX_VK_RT_PERSIST");
        const bool asked = e && *e;
        if (S.mode != Mode::kOff)
            logf("vk: rt inst: the instance store is %s (%s): the models the camera drew and the static shadow map's casters keep their slots in the top level; RX_VK_RT_PERSIST=0 makes it again each frame",
                 S.mode == Mode::kCheck ? "on and checked each frame" : "on", asked ? "RX_VK_RT_PERSIST" : "the default");
        else
            logf("vk: rt inst: the instance store is off (RX_VK_RT_PERSIST=0): the top level is made from every instance each frame");
    }
    return S.mode;
}

Store& store() { return st().store; }
bool active() { return st().active; }
bool checking() { return st().active && st().mode == Mode::kCheck; }
uint32_t stable() { return st().active ? st().store.base() : 0; }
bool was_reset() {
    State& S = st();
    return std::exchange(S.reset, false);
}
uint32_t kept_rows() { return st().active ? st().kept : 0; }

void frame_begin(uint64_t frame, const char* forced) {
    State& S = st();
    const bool want = mode() != Mode::kOff && !forced;
    if (mode() != Mode::kOff && forced && !S.told_forced) {
        S.told_forced = true;
        logf("vk: rt inst: the instance store is off while %s: the top level is made as before", forced);
    }
    if (want && !S.active) S.reset = true;   // (starts: the scene seeds the list of remembered models with no slot)
    if (S.active && !want) {   // (on and not now: the tables and the array are the frame's again; the store starts over when it is back)
        S.store = Store{};
        S.again = true;
        S.reset = true;
    }
    const uint32_t before = S.active && want ? S.store.base() : 0;
    S.active = want;
    S.kept = before;
    S.tab_taken = false;
    S.frame = frame;
    if (!want) return;
    if (frame - S.resynced >= 256) S.again = true, S.resynced = frame;   // (the CPU's copy and the buffer agree again whatever was recorded and not submitted)
    S.resyncs += S.again;
    S.store.begin(512, S.again);
    S.again = false;
}

const std::vector<Run>& table_runs(bool* all) {
    State& S = st();
    if (!S.tab_taken) {
        S.tab_taken = true;
        S.tab_all = S.store.take_tab_runs(S.tab);
    }
    *all = S.tab_all;
    return S.tab;
}

void buffer_made() { st().again = true; }
void release_logged(Kind k, const char* why) {
    State& S = st();
    const uint32_t n = S.store.live_of(k);
    S.store.release_kind(k);
    if (S.active && n && S.logged++ < 40)
        logf("vk: rt inst: %s: %u %s slots let go (%u slots live, %u bottom levels pinned by them)", why, n, k == kStatic ? "static shadow map caster" : "remembered model", S.store.live(), S.store.pins());
}
void gap() {
    State& S = st();
    S.again = true;
    release_logged(kRemembered, "a gap in the frames (a loading screen or a frame with no scene): the remembered models are the area before's");
    S.store.pending.clear(), S.store.dormant.clear();
}

void upload(VkCommandBuffer cmd, VkBuffer buffer, const VkAccelerationStructureInstanceKHR* dyn, uint32_t ndyn) {
    State& S = st();
    static_assert(sizeof(VkAccelerationStructureInstanceKHR) == 64, "the store's rows are instances");
    const bool all = S.store.take_inst_runs(S.runs);
    const auto write = [&](uint32_t first, uint32_t n, const void* data) {
        for (uint32_t at = 0; at < n; at += 1024) {   // (65536 bytes an update at most)
            const uint32_t k = std::min<uint32_t>(1024, n - at);
            vkCmdUpdateBuffer(cmd, buffer, (uint64_t)(first + at) * 64, (uint64_t)k * 64, (const uint8_t*)data + (size_t)at * 64);
        }
        (first >= S.store.base() ? S.dyn_rows : S.rows) += n, S.run_n++;
    };
    if (all || S.runs.size() > 256) {
        write(0, S.store.base(), S.store.gpu_data());
    } else {
        for (const Run& r : S.runs) write(r.first, r.second - r.first + 1, S.store.gpu_data() + r.first);
    }
    if (ndyn) write(S.store.base(), ndyn, dyn);
}

void frame_end(uint32_t placed_fresh) {
    State& S = st();
    if (!S.active) return;
    S.frames++, S.placed += placed_fresh;
}

void mismatch(Why why, const char* text) {
    State& S = st();
    S.bad_period++, S.bad_total++, S.why[(size_t)why]++;
    if (S.told < 40) {
        S.told++;
        logf("vk: rt inst: check, frame %llu: %s", (unsigned long long)S.frame, text);
    }
}
void check_deferred(uint32_t n) { st().deferred += n; }
void note_dormant(uint32_t sent, uint32_t woken, uint32_t aged) {
    State& S = st();
    S.sent += sent, S.woken += woken, S.aged += aged;
}
void check_done(uint32_t compared) {
    State& S = st();
    S.checked_frames++, S.compared += compared;
    if (S.bad_period) S.bad_frames++;
}

void report() {
    State& S = st();
    if (!S.active || !S.frames) return;
    const double f = (double)S.frames;
    const Store& T = S.store;
    logf("vk: rt inst: %u slots live (%u casters of the static shadow map, %u remembered models), %u hidden by what the camera draws, %u of %u rows; a frame: %.1f of the store's rows written in %.1f runs "
         "(and the %.1f instances placed fresh after them); %llu full writes; the kept set's bound: %llu let go for distance, %llu woken, %llu aged out",
         T.live(), T.live_of(kStatic), T.live_of(kRemembered), T.suppressed_now(), T.high_water(), T.base(), S.rows / f, S.run_n / f, S.dyn_rows / f, (unsigned long long)S.resyncs,
         (unsigned long long)S.sent, (unsigned long long)S.woken, (unsigned long long)S.aged);
    if (S.mode == Mode::kCheck)
        logf("vk: rt inst: check over %llu frames (%.1f slots compared a frame): %llu frames with a mismatch, %llu mismatches in all, this period %llu: %llu slots with no source, %llu with a "
             "bottom level gone, %llu with a field that differs, %llu hidden with no camera instance at their place, %llu not hidden with one, %llu sources with no slot, %llu hit records that are not the one the old rules make now; and %llu sources "
             "that waited a frame for a row (not mismatches)", (unsigned long long)S.checked_frames, S.checked_frames ? (double)S.compared / (double)S.checked_frames : 0.0,
             (unsigned long long)S.bad_frames, (unsigned long long)S.bad_total, (unsigned long long)S.bad_period, (unsigned long long)S.why[0], (unsigned long long)S.why[1],
             (unsigned long long)S.why[2], (unsigned long long)S.why[3], (unsigned long long)S.why[4], (unsigned long long)S.why[5], (unsigned long long)S.why[6], (unsigned long long)S.deferred);
    S.frames = S.rows = S.run_n = S.dyn_rows = S.placed = S.resyncs = S.checked_frames = S.compared = S.bad_frames = S.bad_period = S.deferred = S.sent = S.woken = S.aged = 0;
    std::memset(S.why, 0, sizeof S.why);
}

}   // namespace mkwvk::rt::inst
