// (longshot) Cached program stage-signature sidecar and NOP_BIND_PROGRAM update helper (RX_VK_PROG_FAST).
// Standalone header with no Vulkan or Device/NvnState dependencies so unit tests can exercise it directly.
#pragma once

#include <cstdint>
#include <cstring>
#include <unordered_map>

namespace mkwvk::prog_sig {

template <class Prog>
inline uint64_t stage_sig(const Prog& p) {
    uint64_t h = (uint64_t)p.nstage << 32 | p.magic;
    for (int i = 0; i < 6; i++) h = h * 1099511628211ull ^ p.sd[i].data ^ (p.sd[i].control << 1);
    return h ^ p.serial;
}

template <class State>
struct ProgSigCache {
    using Prog = decltype(State::prog);

    const State* base_state = nullptr;
    const State* cur_state = nullptr;
    uint64_t base_sig = 0;
    uint64_t* cur_sig = nullptr;
    std::unordered_map<const State*, uint64_t> q_sigs;

    ProgSigCache(const State* s, uint64_t empty_sig)
        : base_state(s), cur_state(s), base_sig(empty_sig), cur_sig(&base_sig) {}
    ProgSigCache(const ProgSigCache&) = delete;
    ProgSigCache& operator=(const ProgSigCache&) = delete;

    void reset(uint64_t empty_sig) {
        cur_state = base_state;
        base_sig = empty_sig;
        cur_sig = &base_sig;
        q_sigs.clear();
    }

    uint64_t* sig_for(const State& s) {
        if (&s == cur_state) return cur_sig;
        if (&s == base_state) return &base_sig;
        return &q_sigs[&s];
    }

    uint64_t get(const State& s) const {
        if (&s == cur_state) return *cur_sig;
        if (&s == base_state) return base_sig;
        const auto it = q_sigs.find(&s);
        return it != q_sigs.end() ? it->second : stage_sig(s.prog);
    }

    void on_new_queue(const State& new_s) { q_sigs.emplace(&new_s, *cur_sig); }

    void on_switch_queue(const State* s) {
        cur_state = s;
        cur_sig = (s == base_state) ? &base_sig : &q_sigs[s];
    }

    void bind_program(State& s, const Prog* bprog) {
        // (the same program bound again: its descriptors already stand)
        const bool same =
            bprog && s.has_prog ? std::memcmp(&s.prog, bprog, sizeof s.prog) == 0 : !bprog && !s.has_prog;
        if (!same) {
            s.bind_gen++;
            if (bprog) {
                s.prog = *bprog;
                *sig_for(s) = stage_sig(s.prog);
            }
        }
        s.has_prog = bprog != nullptr && bprog->nstage > 0;
    }
};

} // namespace mkwvk::prog_sig
