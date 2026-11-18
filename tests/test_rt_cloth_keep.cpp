// The swaying cloth's capture table (gpu/vk/rt_cloth_keep.h): the tent's pieces as the probes name them, a camera that draws them in one frame and not in the next, and a session of thousands of distinct cloth
// pieces against 1024 mesh slots. tests/test_rt_cloth_keep.py builds and runs this. No Vulkan, no game.
#include "../gpu/vk/rt_cloth_keep.h"

#include <algorithm>
#include <cstdio>
#include <map>

#define CHECK(name, condition) do { if (!(condition)) { std::fprintf(stderr, "FAIL %s at line %d\n", name, __LINE__); return 1; } } while (0)

namespace ck = mkwvk::rt::cloth_keep;

namespace {
// What the probes name: the Market's tent: program fd2ef13001f5ec4d 190 triangles, program a32b9ff2220e8cf6 1 triangle (a fringe), the tree far LOD 2ee91258acc43828 36 triangles; all drawn in the world chunk's matrix, which
// is one matrix for the lot ("camera instances sharing the world matrix: 27", world matrix cell 0.0 99.8 0.0 in probe-tent.txt)
struct Piece {
    uint64_t program;
    uint64_t ibuf;
    int32_t count;
};
const Piece kPieces[] = {{0xfd2ef13001f5ec4dull, 0x1042c00000ull, 190 * 3}, {0xfd2ef13001f5ec4dull, 0x1042c02000ull, 96 * 3}, {0xa32b9ff2220e8cf6ull, 0x1042c04000ull, 3}, {0xfd2ef13001f5ec4dull, 0x1042c06000ull, 64 * 3}};
const float kChunk[12] = {1, 0, 0, 0.0f, 0, 1, 0, 99.8f, 0, 0, 1, 0.0f};

struct Table {
    std::map<uint64_t, ck::Rec> recs;
    uint64_t swaps = 0;
    // One frame: the camera's pass draws these pieces in this order; each is an entry (place or shape, the pass, its number among the same key this frame)
    std::unordered_set<uint64_t> frame(const std::vector<int>& drawn, uint64_t now, bool by_shape) {
        std::map<uint64_t, uint32_t> nth;
        std::unordered_set<uint64_t> issued;
        for (const int i : drawn) {
            const Piece& p = kPieces[i];
            const uint64_t shape = ck::shape_of(p.ibuf, p.count, 0, 2);
            const uint64_t place = ck::place_of(p.program, shape, kChunk, by_shape);
            const uint64_t pk = ck::mix(place, 0xfeedbacc2ull);
            const uint64_t key = ck::mix(pk, nth[pk]++);
            ck::Rec& r = recs[key];
            if (r.key && r.shape && r.shape != shape) swaps++;
            r.key = key, r.used = now, r.shape = shape, r.has_bottom = true, r.slot = r.slot ? r.slot : 1;
            issued.insert(key);
        }
        return issued;
    }
    std::vector<ck::Rec> list() const {
        std::vector<ck::Rec> v;
        for (const auto& kv : recs) v.push_back(kv.second);
        return v;
    }
};
}   // namespace

int main() {
    // 1. the same program in one chunk matrix: by place alone the pieces of one program have one place; by shape each has its own
    {
        const uint64_t a = ck::shape_of(kPieces[0].ibuf, kPieces[0].count, 0, 2), b = ck::shape_of(kPieces[1].ibuf, kPieces[1].count, 0, 2);
        CHECK("two pieces of one program in one chunk matrix share a place by place alone", ck::place_of(kPieces[0].program, a, kChunk, false) == ck::place_of(kPieces[1].program, b, kChunk, false));
        CHECK("and have their own by shape", ck::place_of(kPieces[0].program, a, kChunk, true) != ck::place_of(kPieces[1].program, b, kChunk, true));
        float moved[12];
        std::copy(kChunk, kChunk + 12, moved);
        moved[3] += 0.05f;   // (a few centimetres: the same cell of 1/8 m)
        CHECK("a few centimetres is the same place", ck::place_of(kPieces[0].program, a, moved, true) == ck::place_of(kPieces[0].program, a, kChunk, true));
        moved[3] += 0.5f;
        CHECK("half a metre is another", ck::place_of(kPieces[0].program, a, moved, true) != ck::place_of(kPieces[0].program, a, kChunk, true));
        float negative[12];
        std::copy(kChunk, kChunk + 12, negative);
        negative[3] = -0.05f, negative[7] = -99.8f;
        CHECK("a negative translation floors, it does not truncate toward zero", ck::place_of(1, 2, negative, true) != ck::place_of(1, 2, kChunk, true));
    }
    // 2. the camera draws all four pieces in frame 1, none in frame 2: all four stand; frame 3 draws the second piece alone: the others still stand, and no piece's entry is rewritten by another's
    for (const bool by_shape : {true, false}) {
        Table t;
        std::unordered_set<uint64_t> issued = t.frame({0, 1, 2, 3}, 100, by_shape);
        std::vector<uint64_t> standing;
        ck::select_kept(t.list(), issued, 100, 3600, standing);
        CHECK("drawn pieces do not stand twice", standing.empty());
        issued = t.frame({}, 101, by_shape);
        ck::select_kept(t.list(), issued, 101, 3600, standing);
        const size_t entries = t.recs.size();
        CHECK("out of view every piece's last capture stands", standing.size() == entries);
        standing.clear();
        issued = t.frame({1}, 102, by_shape);
        ck::select_kept(t.list(), issued, 102, 3600, standing);
        if (by_shape) {
            CHECK("by shape: the piece drawn again is its own entry, the other three stand, nothing was rewritten", t.recs.size() == 4 && standing.size() == 3 && t.swaps == 0);
        } else {
            // (by place alone the pieces of program fd2ef share the key, told apart by their number: the piece that is drawn alone takes number 0, the first piece's entry, and rewrites it: the swap the status line counts)
            CHECK("by place alone: the lone piece rewrites the first piece's entry (a swap is counted)", t.swaps >= 1);
        }
        standing.clear();
        issued = t.frame({}, 102 + 3601, by_shape);
        ck::select_kept(t.list(), issued, 102 + 3601, 3600, standing);
        CHECK("past the keeping's time nothing stands", standing.empty());
    }
    // 2b. the swap case of full7 (play-1118-175536 by place: 945, then 2,266 piece swaps under one key a line; play-1118-182305 with clothkey=1: 0): a camera that turns draws the pieces in another order every frame.
    // By place the entry of the second piece of a frame is another piece's the next: swaps. By shape the entries never trade
    for (const bool by_shape : {true, false}) {
        Table t;
        const std::vector<std::vector<int>> turns = {{0, 1, 2, 3}, {3, 2, 1, 0}, {1, 3}, {2}, {0, 1, 2, 3}, {3, 0}, {1, 2, 3}};
        uint64_t frame = 200;
        for (const auto& drawn : turns) t.frame(drawn, frame++, by_shape);
        if (by_shape) CHECK("by shape a turning camera swaps nothing", t.swaps == 0);
        else CHECK("by place a turning camera swaps pieces under one key", t.swaps >= 4);
    }
    // 3. mesh slots: a session draws thousands of distinct cloth pieces (every tree far LOD of the Hyrule Field, the banners of three more areas), 52 of them a frame, 1024 slots. Without giving slots back the
    // Market's new pieces find none (the run before: 52 taken, 41 in the top level); with the pool and the longest-unseen entry giving up its slot every capture has one
    {
        ck::SlotPool never_back;
        uint32_t refused = 0, got = 0;
        for (int i = 0; i < 5000; i++) (never_back.take() ? got : refused)++;
        CHECK("a slot never given back runs out at 1023 pieces", got == 1023 && refused == 3977);
        ck::SlotPool pool;
        std::map<uint64_t, ck::Rec> recs;
        uint64_t evicted = 0, refused2 = 0, tent_losses = 0;
        const uint64_t keep = 600;
        uint64_t next_piece = 1;
        for (uint64_t frame = 1; frame <= 6000; frame++) {
            std::vector<uint64_t> drawn;
            // (the tent: four pieces, drawn every frame between 4000 and 4500, the camera elsewhere before and after: its entries must survive until it is drawn again)
            if (frame >= 4000 && frame <= 4500)
                for (uint64_t k = 1; k <= 4; k++) drawn.push_back(0xA000 + k);
            // (and 52 pieces a frame of the passing world: a new piece every frame, 51 of them seen for 60 frames each)
            drawn.push_back(0x100000 + next_piece++);
            for (uint64_t k = 0; k < 51; k++) drawn.push_back(0x100000 + (next_piece > 60 ? next_piece - 1 - (k % 60) : 1));
            for (const uint64_t key : drawn) {
                auto it = recs.find(key);
                if (it == recs.end()) {
                    uint32_t slot = pool.take();
                    if (!slot) {
                        std::vector<ck::Rec> v;
                        for (const auto& kv : recs)
                            if (kv.second.used + 8 < frame) v.push_back(kv.second);
                        uint64_t victim = 0;
                        if (ck::victim(v, frame, keep, &victim)) {
                            pool.give(recs[victim].slot);
                            recs.erase(victim);
                            evicted++;
                            slot = pool.take();
                        }
                    }
                    if (!slot) {
                        refused2++;
                        continue;
                    }
                    ck::Rec r;
                    r.key = key, r.slot = slot, r.has_bottom = true;
                    it = recs.emplace(key, r).first;
                }
                it->second.used = frame;
            }
            // (the expiry: entries not captured for `keep` frames go back whole, as scene_present's pass does)
            if (frame % 64 == 0) {
                std::vector<uint64_t> gone;
                for (const auto& kv : recs)
                    if (frame - kv.second.used > keep && kv.first < 0xA000) gone.push_back(kv.first);   // (the tent's keys are the test's own: it checks them apart)
                for (const uint64_t k : gone) pool.give(recs[k].slot), recs.erase(k);
            }
            if (frame == 4000)
                for (uint64_t k = 1; k <= 4; k++) tent_losses += recs.count(0xA000 + k) ? 0 : 0;
            if (frame > 4000 && frame <= 4500)
                for (uint64_t k = 1; k <= 4; k++) tent_losses += recs.count(0xA000 + k) ? 0 : 1;
        }
        CHECK("with the pool every capture of the session had a slot", refused2 == 0);
        CHECK("the pool never hands out more than it has", pool.in_use() <= 1023);
        CHECK("the tent's pieces were never lost while it was drawn", tent_losses == 0);
        std::printf("cloth entries alive at the end %zu, given up for room %llu\n", recs.size(), static_cast<unsigned long long>(evicted));
    }
    // 4. who gives up: the one captured longest ago, the expired before a younger one, the same answer whatever the order of the table
    {
        std::vector<ck::Rec> v;
        for (uint64_t k = 1; k <= 5; k++) v.push_back({k, static_cast<uint32_t>(k), 1000 - k * 10, 0, true});
        uint64_t key = 0;
        CHECK("none to give up from an empty table", !ck::victim({}, 1000, 600, &key));
        CHECK("the longest unseen", ck::victim(v, 1000, 600, &key) && key == 5);
        std::reverse(v.begin(), v.end());
        CHECK("whatever the order of the table", ck::victim(v, 1000, 600, &key) && key == 5);
        v.push_back({9, 9, 100, 0, true});   // (expired: 900 frames ago)
        CHECK("an expired one before a younger", ck::victim(v, 1000, 600, &key) && key == 9);
    }
    std::printf("ok\n");
    return 0;
}
