// SPDX-License-Identifier: GPL-3.0-or-later
// (longshot, FanKey) tests/test_fan_key.py: gpu/vk/fan_key.h's census, and vk_draw.cpp's topology and topology_class (CUT_TOPOLOGY),
// census hooks (CUT_CENSUS) and report (CUT_REPORT), cut out of the source, against a model of MoltenVK 1.4.2 written out here from
// its source (reports/2026-11-14-fan-key.md): a pipeline whose static topology is TRIANGLE_FAN converts every draw's vertices as a
// fan and draws triangles (MVKCmdDraw.mm:183, :456, :731, :1052 through encodeIndexedIndirect); any other draws the Metal primitive
// of the topology set per draw, a fan's being MTLPrimitiveTypeTriangle (mvk_datatypes.mm:491-517). LS's entries are made as
// graphics_pipeline makes them: one for each key, its pipeline built with the topology of the draw that first asked for it.
#define VK_NO_PROTOTYPES
#include <vulkan/vulkan.h>

#include <atomic>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <map>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include "fan_key.h"

enum NVNdrawPrimitive : int {   // (gpu/render/nvn_api.h)
    NVN_DRAW_PRIMITIVE_POINTS = 0x0,
    NVN_DRAW_PRIMITIVE_LINES = 0x1,
    NVN_DRAW_PRIMITIVE_LINE_LOOP = 0x2,
    NVN_DRAW_PRIMITIVE_LINE_STRIP = 0x3,
    NVN_DRAW_PRIMITIVE_TRIANGLES = 0x4,
    NVN_DRAW_PRIMITIVE_TRIANGLE_STRIP = 0x5,
    NVN_DRAW_PRIMITIVE_TRIANGLE_FAN = 0x6,
    NVN_DRAW_PRIMITIVE_QUADS = 0x7,
    NVN_DRAW_PRIMITIVE_QUAD_STRIP = 0x8,
    NVN_DRAW_PRIMITIVE_POLYGON = 0x9,
    NVN_DRAW_PRIMITIVE_LINES_ADJACENCY = 0xA,
    NVN_DRAW_PRIMITIVE_LINE_STRIP_ADJACENCY = 0xB,
    NVN_DRAW_PRIMITIVE_TRIANGLES_ADJACENCY = 0xC,
    NVN_DRAW_PRIMITIVE_TRIANGLE_STRIP_ADJACENCY = 0xD,
    NVN_DRAW_PRIMITIVE_PATCHES = 0xE,
};

namespace mkwvk {
std::vector<std::string> lines;   // (every log line)
void logf(const char* fmt, ...) {
    char b[2048];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(b, sizeof b, fmt, ap);
    va_end(ap);
    lines.push_back(b);
}
struct Device {
    VkDriverId driver_id{};
} dev;
struct PipeEntry {
    std::atomic<uint8_t> fan_drawn{0};
};

/* CUT_TOPOLOGY */

/* CUT_CENSUS */

/* CUT_REPORT */
}   // namespace mkwvk

using namespace mkwvk;

namespace {
int64_t checks = 0, failures = 0;
#define CHECK(c, ...)                                                       \
    do {                                                                    \
        checks++;                                                           \
        if (!(c)) {                                                         \
            if (++failures <= 40) {                                         \
                printf("FAIL %s:%d: ", __FILE__, __LINE__);                 \
                printf(__VA_ARGS__);                                        \
                printf("\n");                                               \
            }                                                               \
        }                                                                   \
    } while (0)

// ---- MoltenVK 1.4.2, from its source ----
enum class Mtl { Point, Line, LineStrip, Triangle, TriangleStrip };
Mtl mtl_type(VkPrimitiveTopology t) {   // (mvk_datatypes.mm:491-517)
    switch (t) {
    case VK_PRIMITIVE_TOPOLOGY_POINT_LIST: return Mtl::Point;
    case VK_PRIMITIVE_TOPOLOGY_LINE_LIST: case VK_PRIMITIVE_TOPOLOGY_LINE_LIST_WITH_ADJACENCY: return Mtl::Line;
    case VK_PRIMITIVE_TOPOLOGY_LINE_STRIP: case VK_PRIMITIVE_TOPOLOGY_LINE_STRIP_WITH_ADJACENCY: return Mtl::LineStrip;
    case VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP: case VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP_WITH_ADJACENCY: return Mtl::TriangleStrip;
    default: return Mtl::Triangle;   // (lists, list with adjacency, patches and fans)
    }
}
struct Drawn {
    Mtl type;
    bool as_fan;   // (the vertices converted as a fan's first)
    bool operator==(const Drawn&) const = default;
};
Drawn mvk_draws(VkPrimitiveTopology static_topo, VkPrimitiveTopology dynamic_topo) {
    if (static_topo == VK_PRIMITIVE_TOPOLOGY_TRIANGLE_FAN) return {Mtl::Triangle, true};
    return {mtl_type(dynamic_topo), false};
}
Drawn asked(VkPrimitiveTopology t) {
    return t == VK_PRIMITIVE_TOPOLOGY_TRIANGLE_FAN ? Drawn{Mtl::Triangle, true} : Drawn{mtl_type(t), false};
}

const VkDriverId kDrivers[] = {VK_DRIVER_ID_MOLTENVK, VK_DRIVER_ID_MESA_KOSMICKRISP, VK_DRIVER_ID_NVIDIA_PROPRIETARY,
                               VK_DRIVER_ID_MESA_RADV};
const int kPrims[] = {0x0, 0x1, 0x2, 0x3, 0x4, 0x5, 0x6, 0x7, 0x8, 0x9, 0xA, 0xB, 0xC, 0xD, 0xE};

fan_key::Census::Counts now() { return fan_tally.counts(); }
fan_key::Census::Counts minus(const fan_key::Census::Counts& a, const fan_key::Census::Counts& b) {
    return {a.fan_draws - b.fan_draws, a.polygons - b.polygons, a.fan_as_list - b.fan_as_list, a.other_as_fan - b.other_as_fan,
            a.both - b.both, a.made_fan - b.made_fan, a.made_other - b.made_other};
}
bool same(const fan_key::Census::Counts& a, const fan_key::Census::Counts& b) {
    return a.fan_draws == b.fan_draws && a.polygons == b.polygons && a.fan_as_list == b.fan_as_list &&
           a.other_as_fan == b.other_as_fan && a.both == b.both && a.made_fan == b.made_fan && a.made_other == b.made_other;
}
std::string show(const fan_key::Census::Counts& c) {
    char b[256];
    snprintf(b, sizeof b, "fans %lld polygons %lld fan_as_list %lld other_as_fan %lld both %lld made_fan %lld made_other %lld",
             (long long)c.fan_draws, (long long)c.polygons, (long long)c.fan_as_list, (long long)c.other_as_fan, (long long)c.both,
             (long long)c.made_fan, (long long)c.made_other);
    return b;
}

uint64_t next_handle = 0x1000;   // (each pipeline built a handle of its own, unless a case reuses one)

// LS's entries for one program and state, as graphics_pipeline keys them (key_of), with what the census should have counted
struct Ls {
    struct Entry {
        PipeEntry pe;
        VkPipeline pl = VK_NULL_HANDLE;
        VkPrimitiveTopology built = VK_PRIMITIVE_TOPOLOGY_MAX_ENUM;
        bool fan = false, other = false;
    };
    std::map<int, std::unique_ptr<Entry>> entries;
    fan_key::Census::Counts want{};
    int wrong = 0;   // (draws MoltenVK draws otherwise than asked)
    bool moltenvk = false;
    static int key_of(VkPrimitiveTopology t) { return topology_class(t); }
    Entry& entry_for(VkPrimitiveTopology t) {
        auto& e = entries[key_of(t)];
        if (!e) {
            e = std::make_unique<Entry>();
            build(*e, t);
        }
        return *e;
    }
    void build(Entry& e, VkPrimitiveTopology t, uint64_t handle = 0) {
        e.pl = (VkPipeline)(handle ? handle : next_handle++);
        e.built = t;
        census_fan_made(e.pl, t);
        if (!moltenvk) return;
        if (t == VK_PRIMITIVE_TOPOLOGY_TRIANGLE_FAN) want.made_fan++;
        else if (topology_class(t) == 2) want.made_other++;
    }
    void draw(Entry& e, VkPrimitiveTopology t, int prim) {
        census_fan_draw(e.pe, e.pl, t, prim);
        const bool right = mvk_draws(e.built, t) == asked(t);
        wrong += !right;
        if (!moltenvk || topology_class(t) != 2) return;
        const bool fan = t == VK_PRIMITIVE_TOPOLOGY_TRIANGLE_FAN;
        if (fan) want.fan_draws++, want.polygons += prim == NVN_DRAW_PRIMITIVE_POLYGON;
        if (!right) (fan ? want.fan_as_list : want.other_as_fan)++;
        const bool had_both = e.fan && e.other;
        (fan ? e.fan : e.other) = true;
        if (!had_both && e.fan && e.other) want.both++;
    }
    /// One NVN draw (false: Vulkan has no topology for it, nothing drawn)
    bool draw_prim(int prim) {
        VkPrimitiveTopology t;
        if (!topology(prim, t)) return false;
        draw(entry_for(t), t, prim);
        return true;
    }
};

void check_topologies() {
    for (int t = 0; t <= (int)VK_PRIMITIVE_TOPOLOGY_PATCH_LIST; t++)
        CHECK(fan_key::triangle_class(t) == (topology_class((VkPrimitiveTopology)t) == 2), "topology %d: fan_key.h's triangle class", t);
    VkPrimitiveTopology t{};
    CHECK(topology(NVN_DRAW_PRIMITIVE_POLYGON, t) && t == VK_PRIMITIVE_TOPOLOGY_TRIANGLE_FAN, "NVN's polygon is not drawn as a fan");
    CHECK(topology(NVN_DRAW_PRIMITIVE_TRIANGLE_FAN, t) && t == VK_PRIMITIVE_TOPOLOGY_TRIANGLE_FAN, "NVN's fan is not drawn as a fan");
    CHECK(topology(NVN_DRAW_PRIMITIVE_QUADS, t) && t == VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, "NVN's quads are not a triangle list");
    CHECK(!topology(NVN_DRAW_PRIMITIVE_LINE_LOOP, t) && !topology(NVN_DRAW_PRIMITIVE_QUAD_STRIP, t), "line loops or quad strips drawn");
    for (int a = 0; a <= 10; a++)
        for (int b = 0; b <= 10; b++) {
            const bool fa = a == 5, fb = b == 5;
            CHECK(fan_key::moltenvk_draws(fa, fb) == (fa == fb ? fan_key::kAsAsked : fb ? fan_key::kFanAsList : fan_key::kOtherAsFan),
                  "moltenvk_draws(%d, %d)", a, b);
        }
}

/// Every sequence of NVN draws of one program and state (pairs and triples of every primitive), on every driver
void check_sequences(int64_t* wrong_on_moltenvk) {
    for (VkDriverId driver : kDrivers) {
        dev.driver_id = driver;
        const bool mvk = driver == VK_DRIVER_ID_MOLTENVK;
        for (int a : kPrims)
            for (int b : kPrims)
                for (int c = -1; c < (int)(sizeof kPrims / sizeof kPrims[0]); c++) {
                    const auto before = now();
                    const size_t lines_before = lines.size();
                    Ls ls;
                    ls.moltenvk = mvk;
                    ls.draw_prim(a), ls.draw_prim(b);
                    if (c >= 0) ls.draw_prim(kPrims[c]);
                    const auto got = minus(now(), before);
                    CHECK(same(got, ls.want), "driver %d, prims %x %x %d: counted %s, the model %s", (int)driver, a, b, c,
                          show(got).c_str(), show(ls.want).c_str());
                    if (mvk) *wrong_on_moltenvk += ls.wrong;
                    for (size_t i = lines_before; i < lines.size(); i++)   // (topology's own line, its first five patches)
                        CHECK(lines[i] == "vk: a draw with patches", "a draw or a build logged a line: %s", lines[i].c_str());
                }
    }
}

/// A quick pipeline made by a later draw before the entry's full build, then the full build in its place
void check_quick_then_full() {
    dev.driver_id = VK_DRIVER_ID_MOLTENVK;
    for (VkPrimitiveTopology first : {VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_FAN})
        for (VkPrimitiveTopology second : {VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_FAN}) {
            const auto before = now();
            Ls ls;
            ls.moltenvk = true;
            Ls::Entry& e = *(ls.entries[2] = std::make_unique<Ls::Entry>());   // (made by `first`'s draw; its full build queued)
            ls.build(e, second);   // (the quick pipeline, made for `second`'s draw)
            ls.draw(e, second, NVN_DRAW_PRIMITIVE_TRIANGLES);
            ls.draw(e, first, NVN_DRAW_PRIMITIVE_TRIANGLES);
            ls.build(e, first);    // (the full build, with the entry's first draw's topology)
            ls.draw(e, second, NVN_DRAW_PRIMITIVE_TRIANGLES);
            ls.draw(e, first, NVN_DRAW_PRIMITIVE_TRIANGLES);
            CHECK(same(minus(now(), before), ls.want), "quick %d then full %d: counted %s, the model %s", (int)second, (int)first,
                  show(minus(now(), before)).c_str(), show(ls.want).c_str());
        }
}

/// A handle the driver hands out again after the pipeline was destroyed: registered by its new pipeline
void check_reuse() {
    dev.driver_id = VK_DRIVER_ID_MOLTENVK;
    const uint64_t h = next_handle++;
    for (int round = 0; round < 3; round++) {
        const auto before = now();
        Ls ls;
        ls.moltenvk = true;
        Ls::Entry e;
        ls.build(e, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_FAN, h);
        ls.draw(e, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, NVN_DRAW_PRIMITIVE_TRIANGLES);
        ls.build(e, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, h);   // (destroyed, and the same handle made again as a list)
        ls.draw(e, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, NVN_DRAW_PRIMITIVE_TRIANGLES);
        ls.draw(e, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_FAN, NVN_DRAW_PRIMITIVE_TRIANGLE_FAN);
        ls.build(e, VK_PRIMITIVE_TOPOLOGY_POINT_LIST, h);   // (and as points: not a fan)
        ls.draw(e, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, NVN_DRAW_PRIMITIVE_TRIANGLES);
        CHECK(same(minus(now(), before), ls.want) && ls.want.other_as_fan == 1 && ls.want.fan_as_list == 1,
              "reused handle, round %d: counted %s, the model %s", round, show(minus(now(), before)).c_str(), show(ls.want).c_str());
    }
}

/// This thread's last answer: dropped when another thread registers the handle again
void check_thread_answer() {
    dev.driver_id = VK_DRIVER_ID_MOLTENVK;
    const uint64_t h = next_handle++;
    PipeEntry pe;
    census_fan_made((VkPipeline)h, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST);
    const auto before = now();
    census_fan_draw(pe, (VkPipeline)h, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, NVN_DRAW_PRIMITIVE_TRIANGLES);
    std::thread([&] { census_fan_made((VkPipeline)h, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_FAN); }).join();
    census_fan_draw(pe, (VkPipeline)h, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, NVN_DRAW_PRIMITIVE_TRIANGLES);
    const auto got = minus(now(), before);
    CHECK(got.other_as_fan == 1 && got.made_fan == 1, "the thread's answer was not dropped: %s", show(got).c_str());
    census_fan_made((VkPipeline)h, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST);
}

/// Eight threads drawing on two entries at once: every count exact, each entry counted drawn both ways once
void check_threads() {
    dev.driver_id = VK_DRIVER_ID_MOLTENVK;
    const uint64_t fan = next_handle++, list = next_handle++;
    PipeEntry e_fan, e_list;
    const auto before = now();
    census_fan_made((VkPipeline)fan, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_FAN);
    census_fan_made((VkPipeline)list, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP);
    constexpr int kThreads = 8, kDraws = 20000;
    std::vector<std::thread> threads;
    for (int t = 0; t < kThreads; t++)
        threads.emplace_back([&, t] {
            for (int i = 0; i < kDraws; i++) {
                const bool f = (i + t) % 3 == 0;
                const VkPrimitiveTopology topo = f ? VK_PRIMITIVE_TOPOLOGY_TRIANGLE_FAN : VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
                const int prim = f ? (i % 2 ? NVN_DRAW_PRIMITIVE_POLYGON : NVN_DRAW_PRIMITIVE_TRIANGLE_FAN) : NVN_DRAW_PRIMITIVE_TRIANGLES;
                if (i % 2) census_fan_draw(e_fan, (VkPipeline)fan, topo, prim);
                else census_fan_draw(e_list, (VkPipeline)list, topo, prim);
            }
        });
    for (auto& t : threads) t.join();
    int64_t fans = 0, polys = 0, fal = 0, oaf = 0;
    for (int t = 0; t < kThreads; t++)
        for (int i = 0; i < kDraws; i++) {
            const bool f = (i + t) % 3 == 0;
            fans += f, polys += f && i % 2;
            if (i % 2) oaf += !f;
            else fal += f;
        }
    const auto got = minus(now(), before);
    CHECK(got.fan_draws == fans && got.polygons == polys && got.fan_as_list == fal && got.other_as_fan == oaf && got.both == 2 &&
              got.made_fan == 1 && got.made_other == 1,
          "eight threads: counted %s; expected fans %lld polygons %lld fan_as_list %lld other_as_fan %lld both 2", show(got).c_str(),
          (long long)fans, (long long)polys, (long long)fal, (long long)oaf);
}

void check_report() {
    for (VkDriverId driver : kDrivers) {
        dev.driver_id = driver;
        const size_t before = lines.size();
        draw_fan_census_report("at present 120");
        if (driver != VK_DRIVER_ID_MOLTENVK) {
            CHECK(lines.size() == before, "driver %d: the report printed", (int)driver);
            continue;
        }
        CHECK(lines.size() == before + 1, "MoltenVK: no report line");
        const auto c = now();
        char want[1024];
        snprintf(want, sizeof want,
                 "vk: fans on MoltenVK (at present 120; MoltenVK 1.4.2 converts a fan by its pipeline's static topology, and LS sets "
                 "the topology per draw): %lld fan draws (%lld of them NVN polygons); drawn wrong: %lld fans on a pipeline made with "
                 "another triangle topology (drawn as triangle lists), %lld other triangle draws on a pipeline made as a fan (drawn as "
                 "fans); %lld pipelines drawn both by fans and by other triangle draws; graphics pipelines built: %lld as fans, %lld "
                 "with another triangle topology",
                 (long long)c.fan_draws, (long long)c.polygons, (long long)c.fan_as_list, (long long)c.other_as_fan, (long long)c.both,
                 (long long)c.made_fan, (long long)c.made_other);
        CHECK(lines.size() == before + 1 && lines.back() == want, "the report line: %s", lines.empty() ? "" : lines.back().c_str());
        printf("%s\n", lines.back().c_str());
    }
}
}   // namespace

int main() {
    check_topologies();
    int64_t wrong = 0;
    check_sequences(&wrong);
    printf("sequences: %lld draws drawn otherwise than asked on MoltenVK, all counted\n", (long long)wrong);
    check_quick_then_full();
    check_reuse();
    check_thread_answer();
    check_threads();
    check_report();
    printf("%lld checks, %lld failures\n", (long long)checks, (long long)failures);
    if (failures) return 1;
    printf("ALL PASS\n");
    return 0;
}
