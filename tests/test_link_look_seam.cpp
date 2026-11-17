// Link's colours at upload (gpu/vk/link_look.cpp, link_look.h, link_look_upload.h): a table of made-up textures, a choice of colour, and what the renderer's seam
// sees through begin / overlay / end. No game, no GPU: the textures are synthetic BC1 blocks.
#include <algorithm>
#include <atomic>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <span>
#include <string>
#include <thread>
#include <vector>

#include "../gpu/vk/astc_reuse.h"
#include "../gpu/vk/coop_look_paint.h"
#include "../gpu/vk/link_look.h"
#include "../gpu/vk/link_look_recipes.h"
#include "../gpu/vk/link_look_upload.h"

namespace mkwvk {
std::atomic<int> log_lines{0};
void logf(const char*, ...) { log_lines++; }   // (the renderer's log, vk_main.cpp)
}  // namespace mkwvk

using namespace mkwvk;
namespace ll = mkwvk::link_look;

static int failures = 0;
#define CHECK(...)                                                                         \
    do {                                                                                   \
        if (!(__VA_ARGS__)) {                                                              \
            std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #__VA_ARGS__);             \
            failures++;                                                                    \
        }                                                                                  \
    } while (0)

static uint16_t rgb565(int r, int g, int b) { return (uint16_t)(((r * 31 + 127) / 255) << 11 | ((g * 63 + 127) / 255) << 5 | ((b * 31 + 127) / 255)); }

// 16 x 16 BC1 blocks (64 x 64 texels): mostly green ones (the tunic's tone), every sixth brown (a belt: left alone)
static std::vector<uint8_t> make_texture(uint32_t seed) {
    std::vector<uint8_t> t;
    uint32_t x = seed * 2654435761u + 1;
    auto next = [&] { return x = x * 1664525u + 1013904223u; };
    for (int i = 0; i < 256; i++) {
        const bool brown = i % 6 == 5;
        const int r = brown ? 110 + (int)(next() >> 28) : 40 + (int)(next() >> 27), g = brown ? 90 + (int)(next() >> 28) : 80 + (int)(next() >> 26),
                  b = brown ? 70 + (int)(next() >> 28) : 30 + (int)(next() >> 27);
        const uint16_t c0 = rgb565(r, g, b), c1 = rgb565(r / 2, g / 2, b / 2);
        const uint16_t hi = c0 > c1 ? c0 : c1, lo = c0 > c1 ? c1 : c0;   // (c0 > c1: the four-colour mode)
        const uint8_t blk[8] = {(uint8_t)hi, (uint8_t)(hi >> 8), (uint8_t)lo, (uint8_t)(lo >> 8), 0x1b, 0xe4, 0x4e, 0xb1};
        t.insert(t.end(), blk, blk + 8);
    }
    return t;
}

static std::filesystem::path tmp_dir;

static std::string write_table(const char* name, const std::string& body) {
    const std::filesystem::path p = tmp_dir / name;
    std::ofstream(p, std::ios::binary) << body;
    return p.string();
}

static std::string recipe_line(const std::vector<uint8_t>& tex, const char* name) {
    char line[256];
    std::snprintf(line, sizeof line, "tunic %016llx %zu 64 64 bc1 224 %s\n", (unsigned long long)astc_reuse::xxh64(tex.data(), tex.size(), 0), tex.size(), name);
    return line;
}

static ll::Upload upload_of(uint64_t gpu, uint64_t total) {
    ll::Upload u;
    u.gpu = gpu, u.total = total, u.width = 64, u.height = 64, u.nvn_format = 0x1a06, u.vk_format = 133;
    return u;
}

static std::vector<uint8_t> expected_paint(const std::vector<uint8_t>& tex, uint32_t colour) {
    std::vector<uint8_t> out(tex.size());
    CoopLookPaint::Recolour(CoopLookPaint::Format::bc1, tex, out, {CoopLookPaint::Rule{ll::kTunicTones, colour}});
    return out;
}

static void the_choice_and_its_generation() {
    CHECK(ll::tunic() == ll::kGameColour);
    const uint32_t g0 = ll::generation();
    CHECK(g0 >= 1);
    ll::set_tunic(0x1FA67A);
    CHECK(ll::tunic() == 0x1FA67A);
    const uint32_t g1 = ll::generation();
    CHECK(g1 == g0 + 1);
    ll::set_tunic(0x1FA67A);   // (the same again: nothing changed, nothing to make again)
    CHECK(ll::generation() == g1);
    ll::set_tunic(0x000000);   // (black is a colour, not "none")
    CHECK(ll::tunic() == 0 && ll::generation() == g1 + 1);
    ll::set_tunic(0x1000000);
    CHECK(ll::tunic() == ll::kGameColour);
    ll::set_tunic(-5);
    CHECK(ll::tunic() == ll::kGameColour);
    ll::set_tunic(0xFFFFFF);
    CHECK(ll::tunic() == 0xFFFFFF);
    ll::set_tunic(ll::kGameColour);
    CHECK(ll::tunic() == ll::kGameColour);
    CHECK(!ll::stale(0));            // (a texture that is no recipe's is never stale)
    CHECK(!ll::stale(ll::generation()));
    CHECK(ll::stale(ll::generation() - 1));
}

static void no_table_no_work() {
    ll::set_recipes_path((tmp_dir / "missing.txt").string());
    CHECK(!ll::available());
    CHECK(!ll::wanted(2048, 64, 64));
    ll::set_recipes_path(write_table("empty.txt", "# longshot link look recipes 1\n"));
    CHECK(!ll::available());   // (a table that names nothing)
    CHECK(!ll::wanted(2048, 64, 64));
    ll::set_recipes_path(write_table("wrong.txt", "tunic 0123456789abcdef 2048 64 64 bc1 224 N\n"));
    CHECK(!ll::available());
    CHECK(!ll::wanted(2048, 64, 64));
}

static void a_hit_is_recoloured_into_a_copy_and_the_guest_is_untouched() {
    const std::vector<uint8_t> tex = make_texture(1), other = make_texture(2);
    ll::set_recipes_path(write_table("one.txt", "# longshot link look recipes 1\n" + recipe_line(tex, "Test_Tile")));
    CHECK(ll::available());
    CHECK(ll::wanted(tex.size(), 64, 64));
    CHECK(ll::wanted(tex.size() + link_look::kSlack, 64, 64));
    CHECK(!ll::wanted(tex.size(), 64, 32));            // (another shape)
    CHECK(!ll::wanted(tex.size() - 1, 64, 64));         // (too small)
    CHECK(!ll::wanted(tex.size() + link_look::kSlack + 1, 64, 64));

    ll::set_tunic(0x1FA67A);
    const std::vector<uint8_t> guest = tex;
    const ll::Hit h = ll::begin(upload_of(0x10000000, tex.size()), guest.data());
    CHECK(h.hit && h.overlay);
    CHECK(h.generation == ll::generation());
    CHECK(ll::overlaps(0x10000000, tex.size()));
    CHECK(ll::overlaps(0x10000000 + tex.size() - 1, 4));      // (the last byte)
    CHECK(!ll::overlaps(0x10000000 + tex.size(), 4));         // (past the end)
    CHECK(!ll::overlaps(0x0FFFFFF0, 16));                     // (before it)
    CHECK(ll::overlaps(0x0FFFFFF0, 17));
    std::vector<uint8_t> data = guest;
    ll::overlay(0x10000000, data.data(), data.size());
    CHECK(data == expected_paint(tex, 0x1FA67A));
    CHECK(data != guest);
    CHECK(guest == tex);   // (the guest's own bytes are not written)
    // a window of the storage, as an upload of one level or a dirty range asks for it
    std::vector<uint8_t> part(tex.begin() + 64, tex.begin() + 192);
    ll::overlay(0x10000000 + 64, part.data(), part.size());
    const std::vector<uint8_t> want = expected_paint(tex, 0x1FA67A);
    CHECK(std::equal(part.begin(), part.end(), want.begin() + 64));
    // a window that starts before the texture and ends inside it
    std::vector<uint8_t> edge(32, 0xAA);
    std::memcpy(edge.data() + 16, tex.data(), 16);
    ll::overlay(0x10000000 - 16, edge.data(), edge.size());
    CHECK(std::all_of(edge.begin(), edge.begin() + 16, [](uint8_t b) { return b == 0xAA; }));
    CHECK(std::equal(edge.begin() + 16, edge.end(), want.begin()));
    ll::end();
    CHECK(!ll::overlaps(0x10000000, tex.size()));
    std::vector<uint8_t> after = tex;
    ll::overlay(0x10000000, after.data(), after.size());
    CHECK(after == tex);   // (no overlay after end())

    // a texture of the table's shape and size that is not the recipe's (one byte different) is left alone
    std::vector<uint8_t> near = tex;
    near[777] ^= 1;
    const ll::Hit n = ll::begin(upload_of(0x20000000, near.size()), near.data());
    CHECK(!n.hit && !n.overlay);
    CHECK(!ll::overlaps(0x20000000, near.size()));
    const ll::Hit o = ll::begin(upload_of(0x30000000, other.size()), other.data());
    CHECK(!o.hit && !o.overlay);
    ll::end();
    ll::set_tunic(ll::kGameColour);
}

static void a_storage_larger_than_the_image_hashes_the_image_only() {
    const std::vector<uint8_t> tex = make_texture(3);
    ll::set_recipes_path(write_table("slack.txt", "# longshot link look recipes 1\n" + recipe_line(tex, "Test_Tile")));
    ll::set_tunic(0xC83020);
    std::vector<uint8_t> storage = tex;
    storage.resize(tex.size() + 4096, 0x5A);   // (rounded up by the layout)
    const ll::Hit h = ll::begin(upload_of(0x40000000, storage.size()), storage.data());
    CHECK(h.hit && h.overlay);
    std::vector<uint8_t> data = storage;
    ll::overlay(0x40000000, data.data(), data.size());
    const std::vector<uint8_t> want = expected_paint(tex, 0xC83020);
    CHECK(std::equal(want.begin(), want.end(), data.begin()));
    CHECK(std::all_of(data.begin() + (long)tex.size(), data.end(), [](uint8_t b) { return b == 0x5A; }));   // (the padding is as it was)
    ll::end();
    ll::set_tunic(ll::kGameColour);
}

static void the_games_own_colour_finds_the_texture_and_copies_nothing() {
    const std::vector<uint8_t> tex = make_texture(4);
    ll::set_recipes_path(write_table("own.txt", "# longshot link look recipes 1\n" + recipe_line(tex, "Test_Tile")));
    ll::set_tunic(ll::kGameColour);
    const ll::Stats before = ll::stats();
    const ll::Hit h = ll::begin(upload_of(0x50000000, tex.size()), tex.data());
    CHECK(h.hit && !h.overlay);
    CHECK(h.generation == ll::generation());   // (so a colour chosen later makes it again: stale())
    CHECK(!ll::overlaps(0x50000000, tex.size()));
    CHECK(ll::stats().painted == before.painted);
    ll::end();
    ll::set_tunic(0x2050FF);
    CHECK(ll::stale(h.generation));
}

static void the_painted_copy_is_made_once_for_a_choice() {
    const std::vector<uint8_t> tex = make_texture(5);
    ll::set_recipes_path(write_table("cache.txt", "# longshot link look recipes 1\n" + recipe_line(tex, "Test_Tile")));
    ll::set_tunic(0x30C060);
    const ll::Stats s0 = ll::stats();
    for (int i = 0; i < 3; i++) {   // (the scene is entered three times: the same texture made at three addresses)
        const ll::Hit h = ll::begin(upload_of(0x60000000 + (uint64_t)i * 0x100000, tex.size()), tex.data());
        CHECK(h.hit && h.overlay);
        std::vector<uint8_t> data = tex;
        ll::overlay(0x60000000 + (uint64_t)i * 0x100000, data.data(), data.size());
        CHECK(data == expected_paint(tex, 0x30C060));
        ll::end();
    }
    const ll::Stats s1 = ll::stats();
    CHECK(s1.painted - s0.painted == 1);
    CHECK(s1.from_cache - s0.from_cache == 2);
    ll::set_tunic(0xE0C020);   // (a new choice: painted again, and not from the old colour's copy)
    const ll::Hit h = ll::begin(upload_of(0x70000000, tex.size()), tex.data());
    std::vector<uint8_t> data = tex;
    ll::overlay(0x70000000, data.data(), data.size());
    CHECK(data == expected_paint(tex, 0xE0C020));
    CHECK(h.overlay);
    ll::end();
    CHECK(ll::stats().painted - s1.painted == 1);
    ll::set_tunic(ll::kGameColour);
}

static void each_thread_has_its_own_overlay() {
    const std::vector<uint8_t> tex = make_texture(6), plain = make_texture(7);
    ll::set_recipes_path(write_table("threads.txt", "# longshot link look recipes 1\n" + recipe_line(tex, "Test_Tile")));
    ll::set_tunic(0x1FA67A);
    std::atomic<int> bad{0};
    auto work = [&](int id) {
        for (int i = 0; i < 200; i++) {
            const uint64_t at = 0x80000000ull + (uint64_t)id * 0x1000000 + (uint64_t)i * 0x10000;
            const bool mine = (i + id) % 2 == 0;
            const std::vector<uint8_t>& src = mine ? tex : plain;
            const ll::Hit h = ll::begin(upload_of(at, src.size()), src.data());
            if (h.hit != mine || h.overlay != mine) bad++;
            std::vector<uint8_t> data = src;
            ll::overlay(at, data.data(), data.size());
            if ((data != src) != mine) bad++;
            if (ll::overlaps(0x80000000ull + (uint64_t)((id + 1) % 4) * 0x1000000, 16)) bad++;   // (another thread's addresses)
            ll::end();
        }
    };
    std::vector<std::thread> pool;
    for (int id = 0; id < 4; id++) pool.emplace_back(work, id);
    for (std::thread& t : pool) t.join();
    CHECK(bad == 0);
    ll::set_tunic(ll::kGameColour);
}

static void the_choice_before_the_table_is_kept() {
    const std::vector<uint8_t> tex = make_texture(8);
    ll::set_recipes_path((tmp_dir / "later.txt").string());
    ll::set_tunic(0x123456);   // (the menu reads the options file before the first texture)
    CHECK(!ll::available());
    write_table("later.txt", "# longshot link look recipes 1\n" + recipe_line(tex, "Test_Tile"));
    ll::set_recipes_path((tmp_dir / "later.txt").string());
    CHECK(ll::available());
    CHECK(ll::tunic() == 0x123456);
    const ll::Hit h = ll::begin(upload_of(0x90000000, tex.size()), tex.data());
    CHECK(h.hit && h.overlay);
    ll::end();
    ll::set_tunic(ll::kGameColour);
}

int main() {
    tmp_dir = std::filesystem::temp_directory_path() / ("link-look-seam-" + std::to_string((unsigned long long)std::hash<std::string>{}(__FILE__) % 100000));
    std::filesystem::remove_all(tmp_dir);
    std::filesystem::create_directories(tmp_dir);
    the_choice_and_its_generation();
    no_table_no_work();
    a_hit_is_recoloured_into_a_copy_and_the_guest_is_untouched();
    a_storage_larger_than_the_image_hashes_the_image_only();
    the_games_own_colour_finds_the_texture_and_copies_nothing();
    the_painted_copy_is_made_once_for_a_choice();
    each_thread_has_its_own_overlay();
    the_choice_before_the_table_is_kept();
    std::filesystem::remove_all(tmp_dir);
    if (failures) {
        std::printf("%d check(s) failed\n", failures);
        return 1;
    }
    std::printf("link look seam: all checks passed\n");
    return 0;
}
