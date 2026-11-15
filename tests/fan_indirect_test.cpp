// SPDX-License-Identifier: GPL-3.0-or-later
// (longshot, FanIndirect) tests/test_fan_indirect.py: gpu/vk/fan_indirect.h, and vk_draw.cpp's census of the indirect fan draws on
// MoltenVK with its report (CUT_FAN_INDIRECT; the program's question from DrawIdDirect, CUT_DRAWINDEX), cut out of the source: every
// draw over four drivers, eleven topologies, direct and indirect, seven maxDrawCounts, indexed or not, with a count or not, reading
// the draw index or not, against a model of what is counted; the report's line word for word; nothing counted or printed off
// MoltenVK; eight threads at once.
#define VK_NO_PROTOTYPES
#include <vulkan/vulkan.h>

#include <algorithm>
#include <atomic>
#include <bitset>
#include <climits>
#include <cstdarg>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <thread>
#include <vector>

#include "fan_indirect.h"

namespace Shader {
namespace IR {
enum class Attribute : uint64_t { Generic0X = 32, DrawID = 258, BaseInstance = 259, BaseVertex = 260 };
}   // namespace IR
struct VaryingState {
    std::bitset<512> mask{};
    void Set(IR::Attribute a, bool on = true) { mask[static_cast<size_t>(a)] = on; }
    bool operator[](IR::Attribute a) const noexcept { return mask[static_cast<size_t>(a)]; }
};
struct Info {
    VaryingState loads;
};
}   // namespace Shader

namespace mkwvk {
enum LogLevel : int { log_error, log_warn, log_info, log_debug, log_trace };
std::vector<std::string> lines;   // (every log line, with its level)
void logv(LogLevel level, const char* fmt, va_list ap) {
    char b[2048];
    vsnprintf(b, sizeof b, fmt, ap);
    lines.push_back(std::string(level == log_error ? "E " : "I ") + b);
}
void logf_at(LogLevel level, const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    logv(level, fmt, ap);
    va_end(ap);
}
void logf(const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    logv(log_info, fmt, ap);
    va_end(ap);
}
struct Stage {
    Shader::Info info;
};
struct Program {
    uint64_t key = 0;
    std::vector<Stage> stages;
};
struct Device {
    VkDriverId driver_id{};
} dev;
struct DrawArgs {   // (vk_draw.h's fields the census reads)
    bool indexed = false;
    int itype = 0;
    int count = 0, first = 0, base_vertex = 0, base_instance = 0, instances = 1;
    uint64_t indirect = 0, count_addr = 0;
    int max = 0, stride = 0;
};

namespace {
/* CUT_DRAWINDEX */
}   // namespace

/* CUT_FAN_INDIRECT */

}   // namespace mkwvk

using namespace mkwvk;

static int checks = 0, failures = 0;
#define CHECK(c, ...)                                                                                                                  \
    do {                                                                                                                               \
        checks++;                                                                                                                      \
        if (!(c)) {                                                                                                                    \
            if (++failures <= 40) {                                                                                                    \
                std::printf("FAIL %s:%d: ", __FILE__, __LINE__);                                                                      \
                std::printf(__VA_ARGS__);                                                                                              \
                std::printf("\n");                                                                                                     \
            }                                                                                                                          \
        }                                                                                                                              \
    } while (0)

struct Model {   // (what the census must hold)
    int64_t fans = 0, indexed = 0, counted = 0, multi = 0, draw_index = 0;
    uint64_t records = 0, most = 0;
};
static Model model;

static Program program(bool reads_draw_index, int stages) {
    Program p;
    p.key = reads_draw_index ? 0xD1D1 : 0x0101;
    p.stages.resize(stages);
    if (reads_draw_index) p.stages.back().info.loads.Set(Shader::IR::Attribute::DrawID);
    p.stages.front().info.loads.Set(Shader::IR::Attribute::Generic0X);
    return p;
}

static void expect(VkDriverId driver, int topo, const DrawArgs& d, bool reads) {
    if (driver != VK_DRIVER_ID_MOLTENVK || !d.indirect || topo != VK_PRIMITIVE_TOPOLOGY_TRIANGLE_FAN) return;
    const uint64_t n = d.max > 1 ? (uint64_t)d.max : 1;
    model.fans++, model.indexed += d.indexed, model.counted += d.count_addr != 0;
    if (n < 2) return;
    model.multi++, model.records += n, model.draw_index += reads, model.most = std::max(model.most, n);
}

static void same_as_model(const char* where) {
    const FanIndirectTally& t = fan_indirect_tally;
    CHECK(t.fans.load() == model.fans && t.indexed.load() == model.indexed && t.counted.load() == model.counted &&
              t.multi.load() == model.multi && t.draw_index.load() == model.draw_index && t.records.load() == model.records &&
              t.most.load() == model.most,
          "%s: the census (%lld fans, %lld indexed, %lld counted, %lld multi, %lld draw index, %llu records, %llu most) is not the "
          "model's (%lld, %lld, %lld, %lld, %lld, %llu, %llu)",
          where, (long long)t.fans.load(), (long long)t.indexed.load(), (long long)t.counted.load(), (long long)t.multi.load(),
          (long long)t.draw_index.load(), (unsigned long long)t.records.load(), (unsigned long long)t.most.load(),
          (long long)model.fans, (long long)model.indexed, (long long)model.counted, (long long)model.multi,
          (long long)model.draw_index, (unsigned long long)model.records, (unsigned long long)model.most);
}

int main() {
    // ---- fan_indirect.h ----
    CHECK(fan_indirect::records(INT_MIN) == 1 && fan_indirect::records(-1) == 1 && fan_indirect::records(0) == 1 &&
              fan_indirect::records(1) == 1 && fan_indirect::records(2) == 2 && fan_indirect::records(7) == 7 &&
              fan_indirect::records(INT_MAX) == (uint32_t)INT_MAX,
          "records(): not maxDrawCount, at least one");
    for (int topo = 0; topo <= 10; topo++)
        for (int m = 0; m < 2; m++)
            for (int ind = 0; ind < 2; ind++)
                CHECK(fan_indirect::counted(m, ind, topo) == (m && ind && topo == VK_PRIMITIVE_TOPOLOGY_TRIANGLE_FAN),
                      "counted(%d, %d, %d)", m, ind, topo);

    const Program plain = program(false, 2), reading = program(true, 2), reading_vs = program(true, 1);

    // ---- the line, word for word: four draws on MoltenVK over two frames ----
    dev.driver_id = VK_DRIVER_ID_MOLTENVK;
    {
        DrawArgs a;
        a.indirect = 0x1000, a.max = 3, a.indexed = true, a.count_addr = 0x2000, a.stride = 20;
        fan_indirect_note(reading, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_FAN, a), expect(dev.driver_id, 5, a, true);
        DrawArgs b;
        b.indirect = 0x1100, b.max = 1;
        fan_indirect_note(plain, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_FAN, b), expect(dev.driver_id, 5, b, false);
        DrawArgs c;   // (a direct fan: not counted)
        c.count = 9;
        fan_indirect_note(plain, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_FAN, c), expect(dev.driver_id, 5, c, false);
        DrawArgs e;   // (an indirect list: not counted)
        e.indirect = 0x1200, e.max = 5;
        fan_indirect_note(reading, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, e), expect(dev.driver_id, 3, e, true);
    }
    same_as_model("four draws");
    lines.clear();
    draw_fan_indirect_report("at present 120", 2.0);
    const std::string head = "I vk: indirect fans on MoltenVK (at present 120; MoltenVK 1.4.2 converts a draw's records into one temporary, "
                             "each record's 3(n-2) triangle indices from its own first index or first vertex, so records closer than "
                             "that write over each other's): ";
    const std::string want1 = head + "1.0 a frame (0.5 indexed, 0.5 with a count); of more than one record 0.5 a frame (1.5 records a "
                                     "frame, 3 at most), 0.5 of them reading the draw index; 2 so far, 1 of more than one record";
    CHECK(lines.size() == 1 && lines[0] == want1, "the report: %s", lines.empty() ? "(none)" : lines[0].c_str());
    lines.clear();
    draw_fan_indirect_report("at present 120", 2.0);
    const std::string want2 = head + "0.0 a frame (0.0 indexed, 0.0 with a count); of more than one record 0.0 a frame (0.0 records a "
                                     "frame, 3 at most), 0.0 of them reading the draw index; 2 so far, 1 of more than one record";
    CHECK(lines.size() == 1 && lines[0] == want2, "the second report (nothing since): %s", lines.empty() ? "(none)" : lines[0].c_str());

    // ---- every draw on four drivers ----
    const VkDriverId drivers[] = {VK_DRIVER_ID_MOLTENVK, VK_DRIVER_ID_NVIDIA_PROPRIETARY, VK_DRIVER_ID_MESA_RADV, VK_DRIVER_ID_MESA_LLVMPIPE};
    const int maxes[] = {-3, 0, 1, 2, 3, 7, 1000};
    int64_t draws = 0;
    for (VkDriverId driver : drivers) {
        dev.driver_id = driver;
        lines.clear();
        for (int topo = 0; topo <= 10; topo++)
            for (int ind = 0; ind < 2; ind++)
                for (int max : maxes)
                    for (int indexed = 0; indexed < 2; indexed++)
                        for (int cnt = 0; cnt < 2; cnt++)
                            for (int r = 0; r < 3; r++) {
                                DrawArgs d;
                                d.indirect = ind ? 0x4000 + 64 * (uint64_t)draws : 0;
                                d.max = max, d.indexed = indexed, d.count_addr = cnt ? 0x9000 : 0, d.stride = indexed ? 20 : 16;
                                d.count = 3 + r;
                                const Program& p = r == 0 ? plain : r == 1 ? reading : reading_vs;
                                fan_indirect_note(p, (VkPrimitiveTopology)topo, d), expect(driver, topo, d, r != 0);
                                draws++;
                            }
        same_as_model(driver == VK_DRIVER_ID_MOLTENVK ? "MoltenVK's draws" : "another driver's draws");
        draw_fan_indirect_report("at present 240", 120.0);
        CHECK((driver == VK_DRIVER_ID_MOLTENVK) == (lines.size() == 1), "driver %d: %zu lines (one on MoltenVK, none elsewhere)",
              (int)driver, lines.size());
    }

    // ---- eight threads at once on MoltenVK ----
    dev.driver_id = VK_DRIVER_ID_MOLTENVK;
    std::vector<std::thread> threads;
    for (int k = 0; k < 8; k++)
        threads.emplace_back([k, &plain, &reading] {
            for (int i = 0; i < 20000; i++) {
                DrawArgs d;
                d.indirect = 0x8000, d.max = (i * 7 + k * 13) % 4096 - 1, d.indexed = i & 1, d.count_addr = (i & 2) ? 0x10 : 0;
                fan_indirect_note(i % 3 ? plain : reading, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_FAN, d);
            }
        });
    for (auto& t : threads) t.join();
    for (int k = 0; k < 8; k++)
        for (int i = 0; i < 20000; i++) {
            DrawArgs d;
            d.indirect = 0x8000, d.max = (i * 7 + k * 13) % 4096 - 1, d.indexed = i & 1, d.count_addr = (i & 2) ? 0x10 : 0;
            expect(VK_DRIVER_ID_MOLTENVK, 5, d, !(i % 3));
        }
    same_as_model("eight threads");

    std::printf("%d draws on four drivers; %d checks, %d failures\n", (int)draws, checks, failures);
    if (failures) return 1;
    std::printf("ALL PASS\n");
    return 0;
}
