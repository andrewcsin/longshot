// Which scene-formatted target may become the mode's scene (ours, not #727's; vk_rt_mask.cpp mask_note_draw, docs/ray-tracing.md, Reflection views, the scene gate). Nothing of Vulkan here, so that
// tests/test_rt_scene_gate.py can build and run these rules without the game.
//
// The game draws into other scene-formatted targets with a depth than its main scene: a loading screen, the map, a menu at the output's size (three times in the full6 run a 2560x1440 one became the mode's scene and
// every image was made again at four times the size, the lights went, and the render targets grew to 2 GB). A target of another size than the established scene is taken as the scene only when 24 draws went into it
// the frame before (24, RX_VK_RT_SCENE_GATE) and the established scene had fewer than a third of that. The first scene, and one after 120 frames with none, needs the draws too (a frame later than its first draw).
#pragma once

#include <cstdint>

namespace mkwvk::rt {

struct SceneGate {
    static constexpr uint32_t kNeedDraws = 24, kEstablishedGone = 8;   // (the defaults: the full6 run's lit draws a frame were 2 at the least, 15 or under in 5 % of its frames: a real scene has more scene-formatted draws than that, a screen a handful)
    uint32_t need = kNeedDraws, gone = kEstablishedGone;   // (RX_VK_RT_SCENE_GATE=<draws>: the draws needed; 0 turns the gate off)
    static constexpr uint64_t kStale = 120;   // (frames without a view after which no scene is established)
    struct Count {
        uint64_t area = 0;
        uint32_t now_n = 0, prev_n = 0;
    } counts[6];
    uint64_t frame = 0, refused = 0;

    /// One scene-formatted draw into a target of `area` pixels at frame `now`
    void note(uint64_t area, uint64_t now) {
        if (frame != now) {
            for (Count& c : counts) c.prev_n = frame + 1 == now ? c.now_n : 0, c.now_n = 0;
            frame = now;
        }
        Count* mine = nullptr;
        for (Count& c : counts)
            if (c.area == area) mine = &c;
        if (!mine)
            for (Count& c : counts)
                if (!c.area || (!c.now_n && !c.prev_n)) {
                    c = Count{};
                    c.area = area, mine = &c;
                    break;
                }
        if (mine) mine->now_n++;
    }
    uint32_t drawn_before(uint64_t area) const {
        for (const Count& c : counts)
            if (c.area == area) return c.prev_n;
        return 0;
    }
    /// Whether a draw into a target of `area` pixels may make it the scene: the view that is established (valid, last taken at established_frame, of established_area pixels) against it. The established scene's own
    /// size always may; any other needs 64 draws the frame before, and where a scene is established (taken in the last 120 frames) that scene under 16: a scene stopped by a loading screen is no scene for the
    /// screen's few draws, however long it lasts
    bool allow(uint64_t area, bool established_valid, uint64_t established_frame, uint64_t established_area, uint64_t now) {
        if (need == 0) return true;
        const bool established = established_valid && now <= established_frame + kStale;
        if (established && area == established_area) return true;
        if (drawn_before(area) >= need && (!established || drawn_before(established_area) < gone)) return true;
        refused++;
        return false;
    }
};

}  // namespace mkwvk::rt
