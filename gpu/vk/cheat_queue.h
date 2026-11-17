// (longshot) The Debug tab's actions on their way from the menu to Link's update (host/hos_main.c oot_update_player_cheats takes one at
// each update, through MkwVkHost's option HOS_OPT_CHEAT_ACTION). They were one atomic int: a second press before Link's next update
// replaced the first, so a key held on an amount (12 presses a second, 30 after a second and a half) or a quick run of presses lost
// all but the last whenever the game ran slower than the keys repeat (issue #871: "repeated presses result in only one item being
// added"). Now they wait in order, and the presses of one amount (Left and Right on an item's quantity) are summed into the action
// that is waiting, so one update gives the whole change. Plain C++ and a mutex (the menu's thread puts, the game's executor takes):
// tests/test_cheat_queue.py runs it on its own.
#pragma once

#include <algorithm>
#include <mutex>

namespace mkwvk {

class CheatQueue {
public:
    static constexpr int kCapacity = 16;
    /// The Inventory page's actions: kItemBase + item * kItemStride + op; op 64 + n (0 to 127) adds n (-64 to 63), 200 unlocks or relocks
    static constexpr int kItemBase = 3000, kItemStride = 256, kOpZero = 64, kOpMax = 127;

    /// An action, after those waiting. false when sixteen wait already (the press is not kept: the player presses again)
    bool push(int action) {
        std::lock_guard<std::mutex> lock(m_);
        if (action <= 0 || n_ >= kCapacity) return false;
        q_[(head_ + n_++) % kCapacity] = action;
        return true;
    }

    /// An amount press (step +1 or -1) of an Inventory page item: summed into the last action waiting when that is an amount of the
    /// same item, else queued. The sum stays within what one action holds (-64 to 63): a press past that is not kept. false when the
    /// press is not kept (as push, or the action holds as much as it can)
    bool push_amount(int item, int step) {
        std::lock_guard<std::mutex> lock(m_);
        if (item < 0 || !step) return false;
        const int base = kItemBase + item * kItemStride;
        if (n_) {
            int& last = q_[(head_ + n_ - 1) % kCapacity];
            const int op = last - base;
            if (op >= 0 && op <= kOpMax) {
                const int sum = std::clamp(op + step, 0, kOpMax);
                if (sum == op) return false;
                last = base + sum;
                return true;
            }
        }
        if (n_ >= kCapacity) return false;
        q_[(head_ + n_++) % kCapacity] = base + kOpZero + std::clamp(step, -kOpZero, kOpMax - kOpZero);
        return true;
    }

    /// The oldest action waiting (0: none), taken out
    int take() {
        std::lock_guard<std::mutex> lock(m_);
        if (!n_) return 0;
        const int a = q_[head_];
        head_ = (head_ + 1) % kCapacity, n_--;
        return a;
    }

private:
    std::mutex m_;
    int q_[kCapacity] = {};
    int head_ = 0, n_ = 0;
};

}   // namespace mkwvk
