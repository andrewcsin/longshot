// Window glass that lets rays through (vk_rt_glass.h, rt_glass_policy.h, docs/ray-tracing.md, Emission and openings). The emitters tell which programs draw windows (note_program); the scene asks
// passes() for each instance it makes and gives a pane of such a program instance mask 0 under `glasspass=all`, so that no ray takes it: the sun and the sky come in through the temple's windows.
// The word is the lamp shadows' control file's (RX_VK_RT_LAMPS_CTL, read once a frame here, the others are theirs), RX_VK_RT_GLASSPASS at the start. Off, each call is a lock and a set look-up.
#include "vk_rt_glass.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <mutex>
#include <string>
#include <unordered_set>

#include "rt_glass_policy.h"
#include "vk_internal.h"

namespace mkwvk::rt::glass {
namespace {

struct State {
    std::mutex mu;
    rt_glass::Live live{rt_glass::mode_from(getenv("RX_VK_RT_GLASSPASS")), {}};
    std::unordered_set<uint64_t> windows;   // (the programs the emitters found: a flat lit pane whose colour depends on the view)
    std::string last_ctl;
    bool dirty = true;                       // (a rule that sets masks changed: poll says so once)
    uint64_t passed_frame = 0, passed_now = 0, passed_last = 0, instances_total = 0;
};
State& st() {
    static State& s = *new State;   // (never destroyed: the game's threads may come while the process leaves)
    return s;
}

}  // namespace

void note_program(uint64_t program) {
    State& S = st();
    std::lock_guard lk(S.mu);
    if (!S.windows.insert(program).second) return;
    if (rt_glass::passes_under(S.live.mode)) S.dirty = true;   // (its instances placed before are written again)
    logf("vk: rt glass: program %016llx is a window program (a flat lit pane whose colour depends on the view): %zu known", static_cast<unsigned long long>(program), S.windows.size());
}

bool poll() {
    State& S = st();
    std::lock_guard lk(S.mu);
    static const char* const path = getenv("RX_VK_RT_LAMPS_CTL");
    if (path && *path) {
        char text[256]{};
        if (FILE* f = fopen(path, "rb")) {
            const size_t n = fread(text, 1, sizeof text - 1, f);
            fclose(f);
            if (S.last_ctl != std::string(text, n)) {
                S.last_ctl.assign(text, n);
                rt_glass::Live now = S.live;
                if (rt_glass::apply_text(S.last_ctl, now)) {
                    S.live = now;
                    S.dirty = true;
                    std::string extra;
                    for (const uint64_t p : S.live.extra) {
                        char b[24];
                        std::snprintf(b, sizeof b, "%s%016llx", extra.empty() ? "" : ",", static_cast<unsigned long long>(p));
                        extra += b;
                    }
                    logf("vk: rt glass: glasspass is now %s, extra window programs: %s", rt_glass::mode_name(S.live.mode), extra.empty() ? "none" : extra.c_str());
                }
            }
        }
    }
    if (S.passed_frame != 0) S.passed_last = S.passed_now, S.passed_now = 0;   // (the frame's count restarts)
    S.passed_frame++;
    const bool changed = S.dirty;
    S.dirty = false;
    return changed;
}

bool passes(uint64_t program) {
    State& S = st();
    if (!rt_glass::passes_under(S.live.mode)) return false;   // (read without the lock: a word of a byte, the live word's only reader beside poll's writer, once a frame)
    std::lock_guard lk(S.mu);
    if (!rt_glass::passes_under(S.live.mode)) return false;
    if (!S.windows.count(program) && std::find(S.live.extra.begin(), S.live.extra.end(), program) == S.live.extra.end()) return false;
    S.passed_now++, S.instances_total++;
    return true;
}

void report() {
    State& S = st();
    std::lock_guard lk(S.mu);
    if (S.windows.empty() && S.live.extra.empty() && S.live.mode == rt_glass::Mode::kOff) return;
    logf("vk: rt glass: glasspass %s; %zu window programs found by the emitters, %zu named; %llu instances had mask 0 on the last frame (%llu in all)", rt_glass::mode_name(S.live.mode),
         S.windows.size(), S.live.extra.size(), static_cast<unsigned long long>(S.passed_last), static_cast<unsigned long long>(S.instances_total));
}

}  // namespace mkwvk::rt::glass
