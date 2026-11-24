// Skip only the programs that draw the low ground mist. The fluid manager keeps running.
#include "menu/fluid_effects.h"
#include "menu/settings_apply.h"

#include <algorithm>
#include <array>
#include <atomic>

namespace mkwvk {
namespace {

std::atomic<bool> ground_mist_hidden{false};

// Program keys isolated with RX_VK_SKIP_FILE, sorted for binary search.
constexpr std::array<uint64_t, 12> ground_mist_programs = {
    0x00f5ab4196271dabULL, 0x18a84e428afff4c9ULL, 0x195ec728a735d906ULL, 0x3c707b6384727e98ULL,
    0x3d233ab7e11fef84ULL, 0x723f07e71cf995b0ULL, 0x94855c598addb0aaULL, 0x974ea2c913cc8443ULL,
    0x9d982359c66d2b1fULL, 0xa63e5cf901bdc56dULL, 0xda7a7ab28b8e73d9ULL, 0xee9308df9930dabbULL,
};

} // namespace

MENU_SETTINGS(ground_mist, "ground_mist_off") {
    ground_mist_hidden.store(now.ground_mist_off != 0, std::memory_order_relaxed);
}

bool ground_mist_draw_hidden(uint64_t program) {
    return ground_mist_hidden.load(std::memory_order_relaxed) &&
           std::binary_search(ground_mist_programs.begin(), ground_mist_programs.end(), program);
}

} // namespace mkwvk
