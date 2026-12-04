// A fuzzer over the renderer's own checks of the op stream (the plan's section 9, rule 0 and rows 1-5): a hostile game's
// bytes laid out in a render arena as a recording's copy, then what the renderer's process does with a submit's handle:
// the copy into its own memory (gpu/proc/rp_rec_copy.h), stream_check_recording (gpu/vk/stream_check.h), and the walk
// the replay makes over a recording that passed, each op's indexed binds run through the replay's own cases (cut out of
// gpu/vk/vk_replay.cpp into stream_bounds_cases.inc by tests/test_fuzz_checks.py, as tests/test_stream_bounds.py does)
// against a state whose arrays sit between guards. Every pointer a record holds goes through rec_guest_obj against a
// guest window here, and whatever it lets through must lie inside it.
//
// libFuzzer: clang++ -fsanitize=fuzzer,address,undefined; else tests/fuzz/standalone.c's loop. Byte 0: 0 lays the bytes
// after it out as the copy's prefix and ops as they are (the prefix the game's); else a good prefix is put before them.
#define main stream_bounds_main   // (tests/stream_bounds_test.cpp's State, payload and apply; not its checks)
#include "../stream_bounds_test.cpp"
#undef main
#include "gpu/proc/rp_rec_copy.h"
#include "gpu/vk/stream_check.h"
#include <vector>

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
    if (size < 2) return 0;
    constexpr uint64_t kHead = 4096;
    std::vector<uint64_t> arena_words((kHead + RP_REC_PREFIX + size + 7) / 8 + 1, 0);
    uint8_t* arena = reinterpret_cast<uint8_t*>(arena_words.data());
    uint64_t top;
    if (data[0] == 0) {   // (the game's own prefix and ops)
        std::memcpy(arena + kHead, data + 1, size - 1);
        top = kHead + size - 1;
    } else {
        const uint64_t pre[3] = {RP_REC_MAGIC, RP_REC_PREFIX + size - 1, 0};
        std::memcpy(arena + kHead, pre, sizeof pre);
        std::memcpy(arena + kHead + RP_REC_PREFIX, data + 1, size - 1);
        top = kHead + RP_REC_PREFIX + size - 1;
    }
    uint8_t* block = nullptr;
    const uint8_t* rec = rp_rec_copy(arena, kHead, top, kHead + RP_REC_PREFIX, &block);
    if (!rec) return 0;
    std::memset(arena, 0xEE, (size_t)top);   // (the game rewrites the arena at once: nothing below may read it)
    if (mkwvk::stream_check_recording(rec) == mkwvk::kStreamOk) {
        static State* s = static_cast<State*>(std::malloc(sizeof(State)));
        std::memset(s, 0xA5, sizeof *s);
        alignas(8) static uint8_t guest[4096];
        for (const uint8_t* p = rec;;) {
            Header h;
            std::memcpy(&h, p, sizeof h);
            if (h.op == NOP_END) break;
            apply(*s, h.op, p + 8, h.size - 8);
            for (uint32_t k = 8; k + 8 <= h.size; k += 8) {   // (every word as a pointer: only the guest window's let through)
                const nvn_tex* t;
                std::memcpy(&t, p + k, 8);
                const nvn_tex* g = mkwvk::rec_guest_obj(t, guest, sizeof guest);
                CHECK(!g || (reinterpret_cast<const uint8_t*>(g) >= guest &&
                             reinterpret_cast<const uint8_t*>(g) + sizeof(nvn_tex) <= guest + sizeof guest));
            }
            p += h.size;
        }
        CHECK(GUARDS_KEPT(s));
    }
    std::free(block);
    return 0;
}
