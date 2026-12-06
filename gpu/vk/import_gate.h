// (longshot, the map-change proposal 04's B2) One driver import at a time (vk_memory.cpp import_pool, RX_VK_IMPORT_GATE). An
// import commits the guest pages, asks the driver what the pointer can be imported as and allocates over it: 5-45 ms alone, and
// 80-127 ms in the prefetch's notes when the background thread's import ran beside the replay's own (guess: the two contending
// in the driver). With the gate a synchronous import (the replay waits on it) waits at most for the one import in progress:
// - a synchronous import asks first: from the moment it asks until its import is over, the background thread takes no turn;
// - the background thread takes the gate only when no synchronous import is asking, one chunk at a time.
// A synchronous import that asks while the background's is under way waits for that one alone.
//
// Pure: no Vulkan. Tests: tests/test_import_gate.py (tests/import_gate_test.cpp).
#pragma once
#include <condition_variable>
#include <mutex>

namespace import_gate {

struct Gate {
    std::mutex turn;                       // (held through one import's driver half)
    std::mutex asking_mu;
    std::condition_variable none_asking;   // (the background thread waits on it)
    int asking = 0;                        // (synchronous imports waiting for the turn or holding it; under asking_mu)
};

/// One import's turn, for its scope. `on` false (RX_VK_IMPORT_GATE=0): none taken, as before
class Turn {
public:
    Turn(Gate& g, bool background, bool on) : g_(on ? &g : nullptr), background_(background) {
        if (!g_) return;
        if (background_) {
            std::unique_lock lk(g_->asking_mu);
            g_->none_asking.wait(lk, [this] { return g_->asking == 0; });
        } else {
            std::lock_guard lk(g_->asking_mu);
            g_->asking++;
        }
        g_->turn.lock();
    }
    ~Turn() {
        if (!g_) return;
        g_->turn.unlock();
        if (background_) return;
        std::lock_guard lk(g_->asking_mu);
        if (--g_->asking == 0) g_->none_asking.notify_all();
    }
    Turn(const Turn&) = delete;
    Turn& operator=(const Turn&) = delete;

private:
    Gate* g_;
    bool background_;
};

}  // namespace import_gate
