// (longshot) Things the GPU may still be using are held until what they were retired at is safely past, then freed. Every
// item waits for the submission timeline's value that followed it (vk_fsr3.cpp, vk_fsr3fi.cpp); those of vk_reactive.cpp,
// vk_fsr3_inputs.cpp and vk_temporal.cpp wait for their frames as well. The holder knows what an item is and how to free
// it; this knows when. tests/test_retire_later.py.
#pragma once

#include <cstddef>
#include <cstdint>
#include <utility>
#include <vector>

namespace retire_later {

/// Frames a frame-stamped item is held for: freed no sooner than this many frames past the one it was retired in.
constexpr uint64_t kFrameAge = 4;

constexpr bool frame_aged(uint64_t now, uint64_t stamp) { return now - stamp > kFrameAge; }

/// A timeline stamp of 0 is no ticket (the timeline was unavailable): such an item is never freed.
constexpr bool value_reached(uint64_t completed, uint64_t stamp) { return stamp && completed >= stamp; }

template <class Item>
class Held {
public:
    /// Held until the timeline reaches `value` (vk_retirement_value when it was let go).
    void hold(uint64_t value, Item item) { items_.push_back({0, value, std::move(item)}); }

    /// Held until the timeline reaches `value` and the frames since `frame` have passed: free_aged.
    void hold(uint64_t frame, uint64_t value, Item item) { items_.push_back({frame, value, std::move(item)}); }

    /// free(item) for each item the frame `now` is past and whose value `completed` has reached, in swap-and-pop order: a
    /// freed slot takes the last item. (With no window nothing waits for the present ring, so the frames alone do not
    /// prove the GPU done with an item: tests/test_async_safe_frees.py.)
    template <class Free>
    void free_aged(uint64_t now, uint64_t completed, Free&& free) {
        free_if([=](const Entry& e) { return frame_aged(now, e.frame) && value_reached(completed, e.value); }, free);
    }

    /// free(item) for each item whose value `completed` has reached.
    template <class Free>
    void free_reached(uint64_t completed, Free&& free) {
        free_if([=](const Entry& e) { return value_reached(completed, e.value); }, free);
    }

    /// free(item) for every item, whatever it was retired at.
    template <class Free>
    void free_all(Free&& free) {
        free_if([](const Entry&) { return true; }, free);
    }

    bool empty() const { return items_.empty(); }
    size_t size() const { return items_.size(); }

private:
    struct Entry { uint64_t frame; uint64_t value; Item item; };

    // (the entry leaves before free runs: an item that frees by holding another leaves the list consistent, and the one
    // that took its slot is looked at next)
    template <class Due, class Free>
    void free_if(Due&& due, Free& free) {
        for (size_t i = 0; i < items_.size();) {
            if (!due(items_[i])) {
                i++;
                continue;
            }
            Item item = std::move(items_[i].item);
            if (i + 1 != items_.size()) items_[i] = std::move(items_.back());
            items_.pop_back();
            free(item);
        }
    }

    std::vector<Entry> items_;
};

}  // namespace retire_later
