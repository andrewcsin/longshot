// The emissive triangles of the lights we make (gpu/vk/rt_emissive.h, rt_light_grid.h's Book, rt_emit_islands.h's triangles), run on invented values. tests/test_rt_emissive.py builds and runs this.
// No Vulkan, no game.
#include "../gpu/vk/rt_emissive.h"
#include "../gpu/vk/rt_emit_islands.h"
#include "../gpu/vk/rt_light_grid.h"

#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <memory>
#include <vector>

#define CHECK(name, condition) do { if (!(condition)) { std::fprintf(stderr, "FAIL %s at line %d\n", name, __LINE__); return 1; } } while (0)

namespace re = mkwvk::rt_emitters;
namespace rm = mkwvk::rt_emissive;
namespace rg = mkwvk::rt_grid;

namespace {
bool near_to(float a, float b, float eps = 1e-3f) { return std::fabs(a - b) <= eps; }
float rd(const std::vector<uint32_t>& w, size_t at) {
    float f;
    std::memcpy(&f, &w[at], 4);
    return f;
}
/// A rectangle in the plane x = 0, y from y0 to y1 and z from z0 to z1, two triangles wound so that the normal points to +x
void quad(std::vector<float>& w, float y0, float y1, float z0, float z1) {
    const float a[3] = {0, y0, z0}, b[3] = {0, y1, z0}, c[3] = {0, y1, z1}, d[3] = {0, y0, z1};
    for (const float* v : {a, b, c, a, c, d})
        for (int k = 0; k < 3; k++) w.push_back(v[k]);
}
}  // namespace

int main() {
    // the alias table: each triangle comes up in proportion to its area
    {
        const float area[4] = {1, 2, 5, 0.5f};
        float prob[4];
        uint32_t alias[4];
        rm::alias_build(area, 4, prob, alias);
        double hits[4] = {0, 0, 0, 0};
        const int n = 400;
        for (int i = 0; i < n; i++)
            for (int j = 0; j < n; j++) {
                const uint32_t k = std::min(static_cast<uint32_t>((static_cast<float>(i) + 0.5f) / n * 4.0f), 3u);
                hits[(static_cast<float>(j) + 0.5f) / n < prob[k] ? k : alias[k]] += 1.0;
            }
        const double total = 8.5;
        for (int i = 0; i < 4; i++) CHECK("alias: the share of each triangle is its area's", std::fabs(hits[i] / (static_cast<double>(n) * n) - area[i] / total) < 0.005);
        float one_p;
        uint32_t one_a;
        const float one = 3;
        rm::alias_build(&one, 1, &one_p, &one_a);
        CHECK("one triangle: itself", one_p == 1.0f && one_a == 0);
        const float zero[2] = {0, 0};
        float zp[2];
        uint32_t za[2];
        rm::alias_build(zero, 2, zp, za);
        CHECK("no area: uniform, and no crash", zp[0] == 1.0f && zp[1] == 1.0f);
    }
    // a bulb's ball
    {
        std::vector<float> ball;
        const float c[3] = {10, 20, 30};
        rm::icosphere(c, 0.05f, ball);
        CHECK("80 triangles", ball.size() == 80 * 9);
        double area = 0;
        bool outward = true;
        for (size_t t = 0; t < 80; t++) {
            const float* v = &ball[t * 9];
            const float e1[3] = {v[3] - v[0], v[4] - v[1], v[5] - v[2]}, e2[3] = {v[6] - v[0], v[7] - v[1], v[8] - v[2]};
            const float n[3] = {e1[1] * e2[2] - e1[2] * e2[1], e1[2] * e2[0] - e1[0] * e2[2], e1[0] * e2[1] - e1[1] * e2[0]};
            const float mid[3] = {(v[0] + v[3] + v[6]) / 3 - c[0], (v[1] + v[4] + v[7]) / 3 - c[1], (v[2] + v[5] + v[8]) / 3 - c[2]};
            outward = outward && n[0] * mid[0] + n[1] * mid[1] + n[2] * mid[2] > 0;
            area += 0.5 * std::sqrt(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
        }
        CHECK("every triangle faces out", outward);
        CHECK("the area is a sphere's, within the flat faces' deficit", area > 0.92 * 4 * 3.14159265 * 0.05 * 0.05 && area < 4 * 3.14159265 * 0.05 * 0.05);
    }
    // the region: two lights, a pane with a slot and a bulb
    {
        auto pane = std::make_shared<std::vector<float>>();
        quad(*pane, 0, 2, 0, 1);   // (2 m2, normal +x)
        quad(*pane, 0, 2, 3, 4);   // (another 2 m2: the group's second window)
        std::vector<float> ball;
        const float centre[3] = {5, 5, 5};
        rm::icosphere(centre, 0.05f, ball);
        std::vector<rm::Source> src(3);
        src[0].tris = pane.get(), src[0].slot = 7, src[0].flags = rm::kOneSided | rm::kHasSlot, src[0].kind = 3, src[0].emission[0] = 1.5f;
        src[1].tris = &ball, src[1].flags = rm::kBulb | rm::kClosed, src[1].kind = 0, src[1].emission[0] = 6.7f;
        src[2].tris = nullptr, src[2].slot = 9, src[2].kind = 3;   // (a withheld draw: no triangles)
        const rm::Built b = rm::build(src);
        CHECK("the counts", b.lights == 3 && b.triangles == 4 + 80 && b.with_slot == 2 && b.left_out == 0);
        CHECK("the header", b.words[0] == 3 && b.words[1] == 84 && b.words[2] == rm::kHeadWords && b.words[3] == rm::kHeadWords + rm::kSlotWords);
        CHECK("the slot bits (a withheld draw's slot too: it is the slot's own)", (b.words[rm::kHeadWords + 0] & (1u << 7)) != 0 && (b.words[rm::kHeadWords + 0] & (1u << 9)) != 0 && (b.words[rm::kHeadWords + 0] & (1u << 8)) == 0);
        const size_t rec = rm::kHeadWords + rm::kSlotWords;
        CHECK("light 0: first, count, slot, flags, kind", b.words[rec] == 0 && b.words[rec + 1] == 4 && b.words[rec + 2] == 7 && b.words[rec + 3] == (rm::kOneSided | rm::kHasSlot) && b.words[rec + 15] == 3);
        CHECK("light 0: emission, area, centre, normal", near_to(rd(b.words, rec + 4), 1.5f) && near_to(rd(b.words, rec + 7), 4.0f) && near_to(rd(b.words, rec + 8), 0.0f) && near_to(rd(b.words, rec + 9), 1.0f) &&
                                                         near_to(rd(b.words, rec + 10), 2.0f) && near_to(rd(b.words, rec + 12), 1.0f) && near_to(rd(b.words, rec + 13), 0.0f));
        const size_t rec1 = rec + rm::kLightWords;
        CHECK("light 1: the ball follows the pane's triangles", b.words[rec1] == 4 && b.words[rec1 + 1] == 80 && b.words[rec1 + 2] == rm::kNoSlot && b.words[rec1 + 3] == (rm::kBulb | rm::kClosed));
        CHECK("light 1: closed, no mean normal", rd(b.words, rec1 + 12) == 0.0f && rd(b.words, rec1 + 13) == 0.0f && rd(b.words, rec1 + 14) == 0.0f && near_to(rd(b.words, rec1 + 8), 5.0f, 1e-3f));
        CHECK("light 2: no triangles, its slot's bit set", b.words[rec + 2 * rm::kLightWords + 1] == 0);
        CHECK("the total area", near_to(b.area, 4.0f + rd(b.words, rec1 + 7), 1e-4f) && near_to(b.area_by_kind[3], 4.0f) && b.tris_by_kind[0] == 80 && b.lights_by_kind[3] == 2);
        // sampling: points inside the pane's rectangles, the normal is +x, and the share between the two windows is even
        int in_first = 0, total = 0;
        for (int i = 0; i < 50; i++)
            for (int j = 0; j < 50; j++) {
                const float xi[4] = {(static_cast<float>(i) + 0.5f) / 50, 0.37f, (static_cast<float>(j) + 0.5f) / 50, 0.61f};
                float p[3], n[3], area;
                CHECK("a pane has a point", rm::sample(b, 0, xi, p, n, &area));
                CHECK("on the plane, on a window, facing +x", near_to(p[0], 0.0f) && p[1] >= -1e-4f && p[1] <= 2.0001f && ((p[2] >= -1e-4f && p[2] <= 1.0001f) || (p[2] >= 2.9999f && p[2] <= 4.0001f)) && near_to(n[0], 1.0f) && near_to(area, 4.0f));
                total++, in_first += p[2] < 2.0f ? 1 : 0;
            }
        CHECK("the two windows of equal area come up equally", std::fabs(static_cast<double>(in_first) / total - 0.5) < 0.03);
        float p[3], n[3], area;
        const float xi[4] = {0.5f, 0.5f, 0.5f, 0.5f};
        CHECK("a withheld light has no point", !rm::sample(b, 2, xi, p, n, &area) && !rm::sample(b, 7, xi, p, n, &area));
        CHECK("a bulb's point is on its ball", rm::sample(b, 1, xi, p, n, &area) && std::fabs(std::sqrt((p[0] - 5) * (p[0] - 5) + (p[1] - 5) * (p[1] - 5) + (p[2] - 5) * (p[2] - 5)) - 0.05f) < 0.003f);
    }
    // the pool's end
    {
        std::vector<float> big;
        for (uint32_t i = 0; i < rm::kTrisMax - 10; i++) quad(big, 0, 1, 0, 1), big.resize(big.size() - 9);
        std::vector<float> ten;
        for (int i = 0; i < 20; i++) quad(ten, 0, 1, 0, 1), ten.resize(ten.size() - 9);
        std::vector<rm::Source> src(2);
        src[0].tris = &big, src[1].tris = &ten;
        const rm::Built b = rm::build(src);
        CHECK("past the pool the light loses its triangles, counted", b.triangles == rm::kTrisMax - 10 && b.left_out == 20 && b.words[rm::kHeadWords + rm::kSlotWords + rm::kLightWords + 1] == 0);
    }
    // over the pool the strongest lights keep their triangles, not the last in order
    {
        std::vector<float> big;
        for (uint32_t i = 0; i < rm::kTrisMax - 10; i++) quad(big, 0, 1, 0, 1), big.resize(big.size() - 9);
        std::vector<float> ten;
        for (int i = 0; i < 20; i++) quad(ten, 0, 1, 0, 1), ten.resize(ten.size() - 9);
        std::vector<rm::Source> src(2);
        src[0].tris = &big, src[1].tris = &ten;
        src[0].emission[0] = src[0].emission[1] = src[0].emission[2] = 0.1f;
        src[1].emission[0] = src[1].emission[1] = src[1].emission[2] = 5000.0f;
        const rm::Built b = rm::build(src);
        CHECK("the strong small light keeps its triangles, the weak large one loses them", b.triangles == 20 && b.left_out == rm::kTrisMax - 10 && b.words[rm::kHeadWords + rm::kSlotWords + 1] == 0 && b.words[rm::kHeadWords + rm::kSlotWords + rm::kLightWords + 1] == 20);
    }
    // the shapes of a draw carry their triangles, outward by the winding, the largest kept
    {
        std::vector<float> w;
        quad(w, 0, 2, 0, 1);
        const auto shapes = re::island_shapes(w, true, 0.0f);
        CHECK("a shape has its triangles", shapes.size() == 1 && shapes[0].tris && shapes[0].tris->size() == 2 * 9 && shapes[0].tris_dropped == 0);
        const float* v = shapes[0].tris->data();
        const float e1[3] = {v[3] - v[0], v[4] - v[1], v[5] - v[2]}, e2[3] = {v[6] - v[0], v[7] - v[1], v[8] - v[2]};
        CHECK("outward for a counter-clockwise draw: +x", e1[1] * e2[2] - e1[2] * e2[1] > 0);
        const auto flipped = re::island_shapes(w, false, 0.0f);
        const float* f = flipped[0].tris->data();
        const float f1[3] = {f[3] - f[0], f[4] - f[1], f[5] - f[2]}, f2[3] = {f[6] - f[0], f[7] - f[1], f[8] - f[2]};
        CHECK("a clockwise draw's triangles are turned: the normal is the opposite", f1[1] * f2[2] - f1[2] * f2[1] < 0);
        std::vector<float> many;
        for (uint32_t i = 0; i < re::kTrisPerLight + 40; i++) {
            const float z = static_cast<float>(i) * 0.01f;
            const float a[3] = {0, 0, z}, b[3] = {0, 0.01f, z}, c[3] = {0, 0, z + 0.01f};
            for (const float* p : {a, b, c})
                for (int k = 0; k < 3; k++) many.push_back(p[k]);
        }
        const auto cut = re::island_shapes(many, true, 100.0f);
        CHECK("past the cap: the largest kept, the rest counted", cut.size() == 1 && cut[0].tris->size() == re::kTrisPerLight * 9 && cut[0].tris_dropped == 40);
    }
    // the book: the list follows the set of lights, a slot and a withheld draw; not a colour or the gain
    {
        auto tris = std::make_shared<std::vector<float>>();
        quad(*tris, 0, 2, 0, 1);
        re::Emitter e;
        e.kind = re::kWindow, e.flat = true, e.area = 2.0f, e.radius = 0.8f, e.range = 5.0f, e.key = 11, e.colour[0] = 1.0f, e.tris = tris;
        e.place[0] = 0, e.place[1] = 1, e.place[2] = 0.5f;
        re::Emitter bulb;
        bulb.kind = re::kBulb, bulb.radius = 0.15f, bulb.range = 3.0f, bulb.key = 12, bulb.drawn_radius = 0.05f, bulb.colour[0] = 6.7f;
        bulb.place[0] = 4, bulb.place[1] = 1, bulb.place[2] = 1;
        rg::Book book;
        std::vector<re::Emitter> in = {e, bulb};
        book.update(in, 1.0f, 0.1);
        book.update(in, 1.0f, 0.6);
        const rm::Built& b = book.emissive();
        CHECK("two lights, a pane without a record is not in the list (no triangle), a bulb is a bulb", b.lights == 2 && b.triangles == 80);
        const size_t rec = rm::kHeadWords + rm::kSlotWords;
        uint32_t flags_a = b.words[rec + 3], flags_b = b.words[rec + rm::kLightWords + 3];
        // (the lights are in the grid's order, by key: the pane's key 11 first)
        CHECK("flags", b.words[rec + 1] == 0 && (flags_b & rm::kBulb) != 0 && b.words[rec + 2] == rm::kNoSlot && flags_a == 0);
        // (the pane gets its record: a slot and the estimate the host knows: it is in the list, flagged an estimate, radiating that value)
        in[0].slot = 7, in[0].slot_has_record = true, in[0].slot_estimate = true, in[0].record[0] = 0.6f, in[0].record[1] = 0.3f;
        book.update(in, 1.0f, 0.1);
        const rm::Built& rb = book.emissive();
        flags_a = rb.words[rec + 3];
        CHECK("with a record: its triangles, its slot, an estimate, the record's value", rb.triangles == 2 + 80 && rb.words[rec + 2] == 7 && (flags_a & rm::kHasSlot) != 0 && (flags_a & rm::kEstimate) != 0 &&
                                                                              (flags_a & rm::kOneSided) != 0 && near_to(rd(rb.words, rec + 4), 0.6f) && near_to(rd(rb.words, rec + 5), 0.3f));
        in[0].slot_estimate = false;
        book.update(in, 1.0f, 0.1);
        CHECK("a record that is a texture's mean is no estimate", (book.emissive().words[rec + 3] & rm::kEstimate) == 0);
        in[0].slot = 0xffffffffu, in[0].slot_has_record = false;
        in[0].record[0] = in[0].record[1] = 0.0f;
        in[0].colour[0] = 1.0f;
        book.update(in, 1.0f, 0.1);
        in[0].slot = 9, in[0].slot_has_record = true, in[0].record[0] = 1.0f;
        book.update(in, 1.0f, 0.1);
        const uint64_t v = book.emissive_version();
        book.update(in, 3.0f, 0.1);
        CHECK("the gain is no change of the list", book.emissive_version() == v);
        in[0].record[0] = 1.02f;
        book.update(in, 1.0f, 0.1);
        CHECK("a value moved by 2 % is no change of the list", book.emissive_version() == v);
        in[0].record[0] = 2.0f;
        book.update(in, 1.0f, 0.1);
        CHECK("the record's value follows the game's (the hour moves a bulb's): patched in place, the triangles not made again",
              book.emissive_version() != v && near_to(rd(book.emissive().words, rec + 4), 2.0f) && book.emissive().triangles == 2 + 80);
        const uint64_t v2 = book.emissive_version();
        in[0].slot = 42, in[0].slot_has_record = true;
        book.update(in, 1.0f, 0.1);
        CHECK("a slot makes the list again and sets the slot's bit", book.emissive_version() != v2 && (book.emissive().words[rm::kHeadWords + 1] & (1u << 10)) != 0 &&
                                                                    (book.emissive().words[rec + 3] & rm::kHasSlot) != 0 && book.emissive().words[rec + 2] == 42);
        const uint64_t v3 = book.emissive_version();
        in[0].withheld = true;
        book.update(in, 1.0f, 0.1);
        CHECK("a withheld draw is no longer in the list: no triangles, no slot bit", book.emissive_version() != v3 && book.emissive().words[rec + 1] == 0 && book.emissive().triangles == 80 &&
                                                                                 (book.emissive().words[rm::kHeadWords + 1] & (1u << 10)) == 0);
        CHECK("the grid's buffer has room for the region after the pane region", rg::emissive_region_word(book.params()) == rg::pane_region_word(book.params()) + book.params().capacity * rg::kPaneLightWords &&
                                                                              rg::buffer_bytes(book.params()) == (static_cast<uint64_t>(rg::emissive_region_word(book.params())) * 4) + rm::region_bytes(book.params().capacity));
    }
    // the listing weight and the cell lists
    {
        rm::Info pane;
        pane.has_tris = true, pane.one_sided = true, pane.area = 2.0f, pane.power = 1.0f, pane.normal[0] = 1.0f;
        const float front_lo[3] = {1, -1, -1}, front_hi[3] = {9, 1, 1}, behind_lo[3] = {-9, -1, -1}, behind_hi[3] = {-1, 1, 1}, far_lo[3] = {49, -1, -1}, far_hi[3] = {57, 1, 1};
        CHECK("a pane weighs on its front side", rm::listing_weight(pane, front_lo, front_hi, 0.0f) > 0.0f);
        CHECK("not in a cell wholly behind its plane", rm::listing_weight(pane, behind_lo, behind_hi, 0.0f) == 0.0f);
        CHECK("farther weighs less", rm::listing_weight(pane, far_lo, far_hi, 0.0f) < rm::listing_weight(pane, front_lo, front_hi, 0.0f));
        pane.one_sided = false;
        CHECK("a closed object weighs on every side", rm::listing_weight(pane, behind_lo, behind_hi, 0.0f) > 0.0f);
        const float w = rm::listing_weight(pane, front_lo, front_hi, 0.0f);
        CHECK("under the cut: 0", rm::listing_weight(pane, front_lo, front_hi, w * 2.0f) == 0.0f && rm::listing_weight(pane, front_lo, front_hi, w * 0.5f) == w);
        rm::Info dark = pane;
        dark.power = 0.0f;
        rm::Info bare = pane;
        bare.has_tris = false;
        CHECK("off, or with no triangle: 0", rm::listing_weight(dark, front_lo, front_hi, 0.0f) == 0.0f && rm::listing_weight(bare, front_lo, front_hi, 0.0f) == 0.0f);
        // twelve lights in one cell: one near and bright, one off, one dim far, and nine more that are on: the list is the eight heaviest, the heaviest first
        std::vector<float> quad_a, quad_b;
        quad(quad_a, 0, 1, 0, 1);
        std::vector<rm::Source> src(12);
        for (int i = 0; i < 12; i++) {
            std::vector<float>* t = new std::vector<float>();
            const float z = static_cast<float>(i) * 2.0f;
            quad(*t, 0, 1, z, z + 1);
            src[static_cast<size_t>(i)].tris = t, src[static_cast<size_t>(i)].flags = rm::kClosed, src[static_cast<size_t>(i)].kind = 1;
            src[static_cast<size_t>(i)].emission[0] = i == 3 ? 0.0f : 1.0f + static_cast<float>(i == 7 ? 50 : 0);   // (light 3 is off, light 7 is bright)
        }
        rm::Built b = rm::build(src);
        std::vector<uint32_t> indices(12);
        for (uint32_t i = 0; i < 12; i++) indices[i] = i;
        std::vector<rm::CellBox> cells(1);
        cells[0] = {{-4, -4, -4}, {4, 4, 30}, 0, 12};
        rm::append_cells(b, cells, indices, 0.0f);
        CHECK("the header says where the lists are and how long", b.words[8] > 0 && b.words[9] == 12 && b.words.size() == b.words[8] + 12);
        const uint32_t first = b.words[b.words[8]];
        CHECK("eight lights, capped from eleven that are on, the bright one first", (first >> 16) == 8 && (first & 0xffffu) == 7 && b.cells == 1 && b.cells_capped == 1 && b.cells_hist[8] == 1);
        bool off_listed = false;
        for (uint32_t k = 0; k < 8; k++) off_listed = off_listed || (k == 0 ? (first & 0xffffu) : b.words[b.words[8] + k]) == 3;
        CHECK("the light that is off is not listed", !off_listed);
        CHECK("the nearest of the others come next (the cell's own box is near the first windows)", b.words[b.words[8] + 1] == 0 || b.words[b.words[8] + 1] == 1);
        CHECK("the mean length", near_to(b.cells_mean, 8.0f));
        for (const rm::Source& s : src) delete s.tris;
    }
    // a lantern's bulb with its glass merged into it: the glass stands for it, the ball does not also come
    {
        auto glass = std::make_shared<std::vector<float>>();
        quad(*glass, 0, 1, 0, 1), quad(*glass, 0, 1, 2, 3);
        re::Emitter bulb;
        bulb.kind = re::kBulb, bulb.radius = 0.15f, bulb.range = 3.0f, bulb.key = 21, bulb.drawn_radius = 0.05f, bulb.colour[0] = 6.7f;
        bulb.place[0] = 0, bulb.place[1] = 0.5f, bulb.place[2] = 0.5f;
        bulb.glass_tris = glass, bulb.glass_area = 4.0f;
        rg::Book book;
        std::vector<re::Emitter> in = {bulb};
        book.update(in, 1.0f, 0.1);
        book.update(in, 1.0f, 0.6);
        const rm::Built& b = book.emissive();
        const size_t rec = rm::kHeadWords + rm::kSlotWords;
        CHECK("a lantern whose glass has no record is not in the list (no ball, no guess)", b.lights == 1 && b.triangles == 0 && b.words[rec + 1] == 0);
        in[0].glass_slot = 33, in[0].glass_has_record = true, in[0].glass_estimate = true, in[0].glass_record[0] = 2.5f, in[0].glass_record[1] = 1.0f;
        book.update(in, 1.0f, 0.1);
        const rm::Built& g = book.emissive();
        CHECK("the lantern is ONE emitter: the glass's triangles, not the ball's, by the glass's slot, an estimate, the glass record's value (the bulb's power is in it)",
              g.lights == 1 && g.triangles == 4 && g.words[rec + 15] == 2 && (g.words[rec + 3] & rm::kHasSlot) != 0 && (g.words[rec + 3] & rm::kEstimate) != 0 && (g.words[rec + 3] & rm::kBulb) == 0 &&
                  g.words[rec + 2] == 33 && (g.words[rm::kHeadWords + 1] & (1u << 1)) != 0 && near_to(rd(g.words, rec + 4), 2.5f) && near_to(rd(g.words, rec + 5), 1.0f));
        // (the cells: the bulb's cells list the lantern)
        CHECK("the cell lists exist for the grid's cells", book.emissive().cells > 0 && book.emissive().words[9] == book.grid().indices.size());
    }
    // a flame: its proxy is an ellipsoid at the sprite, its radiance keeps the intensity the sprite shows, and it follows the flame that moves
    {
        const float at[3] = {1, 2, 3};
        std::vector<float> e;
        rm::ellipsoid(at, 0.1f, 0.2f, e);
        float lo = 1e9f, hi = -1e9f, wide = 0;
        for (size_t i = 0; i + 3 <= e.size(); i += 3) lo = std::min(lo, e[i + 1]), hi = std::max(hi, e[i + 1]), wide = std::max(wide, std::fabs(e[i] - 1.0f));
        CHECK("the proxy is 80 triangles, tall as its semi-axis and narrower", e.size() == 80 * 9 && near_to(hi, 2.2f, 1e-3f) && near_to(lo, 1.8f, 1e-3f) && near_to(wide, 0.1f, 1e-2f));
        CHECK("its area is below the bounding box's and above the sphere of the horizontal axis", rm::triangles_area(e) > 4.0f * 3.14159265f * 0.01f * 0.9f && rm::triangles_area(e) < 4.0f * 3.14159265f * 0.04f);
        re::Emitter flame;
        flame.kind = re::kBulb, flame.flame = true, flame.radius = 0.15f, flame.range = 3.0f, flame.key = 31, flame.drawn_radius = 0.2f, flame.width = 0.1f, flame.height = 0.2f;
        flame.colour[0] = 3.0f, flame.place[0] = 1, flame.place[1] = 2, flame.place[2] = 3;
        rg::Book book;
        std::vector<re::Emitter> in = {flame};
        book.update(in, 1.0f, 0.1);
        book.update(in, 1.0f, 0.6);
        const rm::Built& b = book.emissive();
        const size_t rec = rm::kHeadWords + rm::kSlotWords;
        const float gain = 8.0f * 0.2f * 0.2f / rm::triangles_area(e);
        CHECK("one light of 80 triangles, a bulb and a guess", b.lights == 1 && b.triangles == 80 && (b.words[rec + 3] & rm::kBulb) != 0 && (b.words[rec + 3] & rm::kGuess) != 0 && (b.words[rec + 3] & rm::kHasSlot) == 0);
        CHECK("its radiance: the colour times 8 R^2 over the proxy's area", near_to(rd(b.words, rec + 4), 3.0f * gain, 1e-3f));
        const std::vector<uint32_t> first = b.words;
        in[0].place[0] = 1.5f;
        book.update(in, 1.0f, 0.1);
        CHECK("the flame moved: the proxy is made again at its new place", book.emissive().words != first && book.emissive().triangles == 80);
        in[0].colour[0] = 4.0f;
        book.update(in, 1.0f, 0.1);
        CHECK("its colour changed: the record keeps the gain", near_to(rd(book.emissive().words, rec + 4), 4.0f * gain, 1e-3f));
    }
    // the cell lists take all the lights, ranked by their own weight, not the grid's stand-in membership
    {
        std::vector<rm::Source> src(10);
        std::vector<std::vector<float>*> tris;
        for (int i = 0; i < 10; i++) {
            std::vector<float>* t = new std::vector<float>();
            quad(*t, 0, 1, static_cast<float>(i) * 2.0f, static_cast<float>(i) * 2.0f + 1.0f);
            tris.push_back(t);
            src[static_cast<size_t>(i)].tris = t, src[static_cast<size_t>(i)].flags = rm::kClosed, src[static_cast<size_t>(i)].kind = 1;
            src[static_cast<size_t>(i)].emission[0] = i == 9 ? 100.0f : 1.0f;
        }
        rm::Built b = rm::build(src);
        std::vector<uint32_t> indices(16, 0u);
        indices[0] = 0;   // (the grid lists only light 0 in this cell: its stand-in ranges reach nothing else)
        std::vector<rm::CellBox> cells(1);
        cells[0] = {{-3, -3, -3}, {3, 3, 25}, 0, 1};
        rm::append_cells(b, cells, indices, rm::kListCut);
        const uint32_t first = b.words[b.words[8]];
        CHECK("the list has eight of the ten (all of them were candidates, the grid's one is not the limit), the bright one first", (first >> 16) == 8 && (first & 0xffffu) == 9 && b.cells_capped == 1);
        CHECK("the cap's cut is counted: two candidates left out", b.cells_cut == 2);
        for (std::vector<float>* t : tris) delete t;
        // a faint light far away is under the cut: not a candidate
        rm::Source far;
        std::vector<float> ft;
        quad(ft, 0, 1, 0, 1);
        far.tris = &ft, far.flags = rm::kClosed, far.kind = 1, far.emission[0] = 0.01f;
        rm::Built fb = rm::build({far});
        std::vector<rm::CellBox> distant(1);
        distant[0] = {{200, 0, 0}, {208, 8, 8}, 0, 1};
        std::vector<uint32_t> idx(8, 0u);
        rm::append_cells(fb, distant, idx, rm::kListCut);
        CHECK("a light that weighs under the cut in a cell is not listed", (fb.words[fb.words[8]] >> 16) == 0 && fb.cells_capped == 0);
    }
    // the grid pads a cell's segment to a cell list's length; a path-mode light is listed where its record's power reaches
    {
        rg::Params p;
        std::vector<rg::Input> in(1);
        in[0].place[0] = 1, in[0].place[1] = 1, in[0].place[2] = 1, in[0].range = 2.0f, in[0].peak = 1.0f, in[0].key = 5;
        const rg::Built g = rg::build(in, p);
        CHECK("every cell's segment is at least kCellMax words, the counts are the grid's", g.indices.size() >= rm::kCellMax && g.indices.size() % rm::kCellMax == 0 && g.stats.most == 1);
        re::Emitter e;
        e.kind = re::kWindow, e.flat = true, e.area = 2.0f, e.record[0] = e.record[1] = e.record[2] = 1.0f;
        CHECK("the reach of a window of 2 m2 at 1: sqrt(2 / 0.02 - 2), capped by the range max", near_to(rg::Book::emissive_reach(e, 30.0f), std::sqrt(98.0f), 1e-3f) && near_to(rg::Book::emissive_reach(e, 5.0f), 5.0f));
        e.record[0] = e.record[1] = e.record[2] = 0.0f, e.colour[0] = 0.0f;
        CHECK("no value, no reach", rg::Book::emissive_reach(e, 30.0f) == 0.0f);
    }
    std::puts("ok");
    return 0;
}
