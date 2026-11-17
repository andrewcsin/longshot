// The flip-book flame's sprites as lights (gpu/vk/rt_flame_sprite.h, rt_light_grid.h's cheap path): the checks a sprite passes before it is a quad of the list, its triangles, the transmittance of an alpha-blended
// stack, and that a light that moves every frame costs no rebuild of the cells. No game, no Vulkan.
#include "../gpu/vk/rt_flame_sprite.h"
#include "../gpu/vk/rt_light_grid.h"

#include <chrono>
#include <cmath>
#include <cstdio>
#include <memory>
#include <vector>

#define CHECK(name, condition) do { if (!(condition)) { std::fprintf(stderr, "FAIL %s at line %d\n", name, __LINE__); return 1; } } while (0)

namespace fs = mkwvk::rt_flame_sprite;
namespace re = mkwvk::rt_emitters;
namespace rg = mkwvk::rt_grid;
namespace rm = mkwvk::rt_emissive;

namespace {
fs::Sprite good(float x = 0, float y = 1.0f, float z = 0, float half = 0.15f) {
    fs::Sprite s;
    const float c[4][2] = {{-1, -1}, {1, -1}, {-1, 1}, {1, 1}};
    for (int k = 0; k < 4; k++) {
        s.corner[k][0] = x + c[k][0] * half, s.corner[k][1] = y + c[k][1] * half, s.corner[k][2] = z;
        s.uv[k][0] = c[k][0] * 0.5f + 0.5f, s.uv[k][1] = c[k][1] * 0.5f + 0.5f;
    }
    s.layer = 3, s.opacity = 1.0f, s.size = half * 2.0f * 1.41421356f;
    for (int c2 = 0; c2 < 4; c2++) s.in4[c2] = 1.0f, s.in5[c2] = 0.5f, s.in12[c2] = 1.0f;
    s.origin[0] = x, s.origin[1] = y - 0.5f, s.origin[2] = z, s.has_origin = true;
    return s;
}
}  // namespace

int main() {
    fs::Sprite s = good();
    CHECK("a good sprite passes", fs::check(s) == fs::Why::kOk);
    s = good(), s.corner[2][1] = std::nanf("");
    CHECK("a corner that is not finite", fs::check(s) == fs::Why::kNotFinite);
    s = good(), s.has_origin = false;
    CHECK("no origin read", fs::check(s) == fs::Why::kNoOrigin);
    s = good(0, 5.0f, 0);
    s.origin[1] = 0.0f;
    CHECK("a quad five metres from its record's origin: a wrong reading, not a flame", fs::check(s) == fs::Why::kFarFromOrigin);
    s = good(0, 1.0f, 0);
    s.origin[1] = 1.0f - 2.9f;
    CHECK("2.9 m from the origin passes: the bound is 3 m, twice what the torch's puffs rise", fs::check(s) == fs::Why::kOk);
    s = good(0, 1, 0, 0.01f);
    CHECK("a quad of 3 cm is a spark", fs::check(s) == fs::Why::kSpark);
    s = good(0, 1, 0, 4.0f), s.origin[1] = 1.0f;
    CHECK("a quad of 11 m is no puff", fs::check(s) == fs::Why::kTooLarge || fs::check(s) == fs::Why::kFarFromOrigin);
    s = good(), s.size = 6.0f;
    CHECK("larger than 5 m", fs::check(s) == fs::Why::kTooLarge);
    s = good(), s.layer = 1.0e9f;
    CHECK("a flip-book layer of a billion", fs::check(s) == fs::Why::kLayer);
    s = good(), s.in4[1] = 5000.0f;
    CHECK("a colour of 5000", fs::check(s) == fs::Why::kColour);
    s = good(), s.in12[3] = std::numeric_limits<float>::infinity();
    CHECK("a weight that is infinite", fs::check(s) == fs::Why::kColour);
    s = good(), s.opacity = -1.0f;
    CHECK("a negative opacity", fs::check(s) == fs::Why::kOpacity);
    s = good(), s.uv[1][0] = 100.0f;
    CHECK("texture coordinates of 100", fs::check(s) == fs::Why::kUv);
    CHECK("every reason has a name", std::string(fs::why_name(fs::Why::kLanesFull)).find("8") != std::string::npos && std::string(fs::why_name(fs::Why::kFarFromOrigin)).find("origin") != std::string::npos);
    // the quad
    s = good(0, 1, 0, 0.5f);
    float tri[18];
    fs::triangles(s, tri);
    CHECK("two triangles of the strip's corners 0 1 2 and 2 1 3", tri[0] == s.corner[0][0] && tri[9] == s.corner[2][0] && tri[12] == s.corner[1][0] && tri[15] == s.corner[3][0]);
    CHECK("the area is the quad's: 1 m x 1 m", std::fabs(fs::area(s) - 1.0f) < 1e-5f);
    // the stack: a nearer opaque sprite in front of a farther one hides it; far apart on the screen it does not; the nearer one is not hidden by the farther
    const float eye[3] = {0, 1, 5};
    std::vector<fs::Sprite> stack = {good(0, 1, 0, 0.3f), good(0, 1, 3, 0.3f)};
    std::vector<float> t = fs::transmittance(stack, eye);
    CHECK("the nearer sprite is whole, the farther behind it is hidden by its opacity", std::fabs(t[1] - 1.0f) < 1e-6f && t[0] < 1e-3f);
    stack[1].corner[0][0] = stack[1].corner[1][0] = stack[1].corner[2][0] = stack[1].corner[3][0] = 4.0f;   // (the nearer one moves aside)
    t = fs::transmittance(stack, eye);
    CHECK("two sprites that do not overlap on the screen hide nothing", std::fabs(t[0] - 1.0f) < 1e-6f && std::fabs(t[1] - 1.0f) < 1e-6f);
    stack = {good(0, 1, 0, 0.3f), good(0.2f, 1, 3, 0.3f)};
    stack[1].opacity = 0.5f;
    t = fs::transmittance(stack, eye);
    CHECK("a half-opaque sprite in front hides part: between 0 and 1", t[0] > 0.2f && t[0] < 1.0f && std::fabs(t[1] - 1.0f) < 1e-6f);
    // a light that moves every frame: the cells are not made again. 600 static lights, eight flame lanes whose quads move each frame
    {
        rg::Book book;
        std::vector<re::Emitter> in;
        for (int i = 0; i < 600; i++) {
            re::Emitter w;
            w.kind = re::kWindow, w.flat = true, w.area = 2.0f, w.radius = 0.8f, w.range = 6.0f, w.key = 1000 + static_cast<uint64_t>(i);
            w.place[0] = static_cast<float>(i % 30) * 6.0f, w.place[1] = 2.0f, w.place[2] = static_cast<float>(i / 30) * 6.0f;
            auto tris = std::make_shared<std::vector<float>>(std::vector<float>{0, 0, 0, 1, 0, 0, 0, 1, 0, 1, 0, 0, 0, 1, 0, 1, 1, 0});
            w.tris = tris, w.slot = static_cast<uint32_t>(10 + i), w.slot_has_record = true, w.slot_estimate = true, w.record[0] = w.record[1] = w.record[2] = 0.5f;
            in.push_back(w);
        }
        const size_t statics = in.size();
        for (uint32_t lane = 0; lane < 8; lane++) {
            re::Emitter e;
            e.kind = re::kBulb, e.flame = e.sprite = e.particle = true, e.lane = lane, e.key = 5000 + lane, e.radius = 0.3f, e.range = 2.0f;
            e.place[0] = 60.0f, e.place[1] = 1.0f, e.place[2] = 20.0f;
            e.slot = 4000 + lane, e.slot_has_record = true, e.radiance[0] = e.radiance[1] = e.radiance[2] = 1.0f;
            in.push_back(e);
        }
        const auto frame = [&](int f) {
            for (uint32_t lane = 0; lane < 8; lane++) {
                const fs::Sprite sp = good(60.0f + 0.01f * static_cast<float>(f) + 0.2f * static_cast<float>(lane), 1.0f + 0.02f * static_cast<float>(f), 20.0f, 0.2f);
                auto tris = std::make_shared<std::vector<float>>(18);
                fs::triangles(sp, tris->data());
                in[statics + lane].tris = tris, in[statics + lane].area = fs::area(sp);
            }
        };
        frame(0);
        book.update(in, 1.0f, 0.1);
        book.update(in, 1.0f, 0.6);
        const uint64_t grid_v = book.grid_version();
        const std::vector<uint32_t> list0(book.emissive().words.begin() + static_cast<std::ptrdiff_t>(book.emissive().words[8]), book.emissive().words.end());
        std::printf("lights %u triangles %u sprites %u no_record %u\n", book.emissive().lights, book.emissive().triangles, book.emissive().sprites, book.emissive().no_record);
        CHECK("the lanes are in the list as two-sided quads by their own slots", book.emissive().sprites == 8 && book.emissive().triangles == 600 * 2 + 16);
        const size_t rec = rm::kHeadWords + rm::kSlotWords + (statics) * rm::kLightWords;
        bool flags_ok = false;
        for (size_t i = 0; i < in.size() && !flags_ok; i++) {
            const size_t at = rm::kHeadWords + rm::kSlotWords + i * rm::kLightWords;
            flags_ok = (book.emissive().words[at + 3] & rm::kTwoSided) != 0 && book.emissive().words[at + 2] >= 4000 && book.emissive().words[at + 2] < 4008;
        }
        (void)rec;
        CHECK("a flame's quad has the two-sided flag and its slot", flags_ok);
        double total_ms = 0;
        const uint64_t ev0 = book.emissive_version();
        for (int f = 1; f <= 60; f++) {
            frame(f);
            const auto t0 = std::chrono::steady_clock::now();
            book.update(in, 1.0f, 1.0 / 43.0);
            total_ms += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
        }
        const std::vector<uint32_t> list1(book.emissive().words.begin() + static_cast<std::ptrdiff_t>(book.emissive().words[8]), book.emissive().words.end());
        CHECK("sixty frames of moving quads: the grid was not made again", book.grid_version() == grid_v);
        CHECK("the region was written again each frame (the quads moved)", book.emissive_version() >= ev0 + 60);
        CHECK("the cells' lists are the same words: they were kept, not made again", list0 == list1 && book.emissive().cells > 0);
        std::printf("a frame of eight moving quads among 600 static lights: %.3f ms an update, %zu cells kept\n", total_ms / 60.0, static_cast<size_t>(book.emissive().cells));
        // (a full make of the same lights, with its cell lists, for the comparison)
        const auto t1 = std::chrono::steady_clock::now();
        rg::Book fresh;
        fresh.update(in, 1.0f, 0.1);
        const double full_ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t1).count();
        std::printf("a full make of the grid, the region and the cells: %.3f ms\n", full_ms);
        CHECK("the update that keeps the cells is cheaper than the full make", total_ms / 60.0 < full_ms);
    }
    std::puts("ok");
    return 0;
}
