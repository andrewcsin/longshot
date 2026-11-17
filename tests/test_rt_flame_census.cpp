// The flame census's lines (gpu/vk/rt_flame_census.h): rows by program with a cap, the counts of draws, the lines told. No game, no Vulkan.
#include "../gpu/vk/rt_flame_census.h"

#include <cstdio>
#include <string>

#define CHECK(name, condition) do { if (!(condition)) { std::fprintf(stderr, "FAIL %s at line %d\n", name, __LINE__); return 1; } } while (0)

namespace rc = mkwvk::rt_flame_census;

int main() {
    rc::Census c;
    CHECK("empty at first", c.empty());
    rc::Row* a = c.row(0xabc);
    CHECK("a row for a new program", a && a->program == 0xabc && c.rows().size() == 1);
    CHECK("the same program is the same row", c.row(0xabc) == a);
    rc::Census::add(*a, 24, 6, true, false);
    rc::Census::add(*a, 48, 9, false, true);
    CHECK("counts add and keep the maxima", a->draws == 2 && a->draws_indexed == 1 && a->draws_indirect == 1 && a->instances == 15 && a->instances_max == 9 && a->count_max == 48);
    for (uint64_t k = 1; k < rc::kProgramsMax; k++) c.row(0x1000 + k);
    CHECK("the programs are capped", c.rows().size() == rc::kProgramsMax && c.row(0xdead) == nullptr);
    a = c.row(0xabc);
    a->src = 2, a->dst = 2, a->depth_test = true, a->fragment = "unlit with textures", a->folded = true, a->rgb[0] = 8, a->rgb[1] = 3, a->rgb[2] = 0.5f, a->alpha = 1;
    a->placed = true, a->centre[1] = 2.5f, a->radius = 0.25f, a->vs_blocks = 3, a->vs_bytes[0] = 64, a->vs_bytes[1] = 8192, a->vs_bytes[2] = 4096, a->fs_blocks = 1, a->fs_bytes[0] = 256;
    a->record_stride = 272, a->table_stride = 16, a->map = "table ssbo2 -> records ssbo1";
    const std::string line = rc::format_row(*a, 600);
    const auto has = [&](const char* t) { return line.find(t) != std::string::npos; };
    CHECK("the line names the program and the rate", has("program 0000000000000abc") && has("2 draws in 600 frames") && has("1 indirect") && has("instances 15 in all and 9 at most"));
    CHECK("the state and the blocks", has("blend src 2 dst 2") && has("depth test 1 write 0") && has("vertex stage 3 (64,8192,4096 bytes)") && has("fragment stage 1 (256 bytes)"));
    CHECK("the layout, the colour and the place", has("record stride 272") && has("table ssbo2 -> records ssbo1") && has("folded colour (textures as 1) 8 3 0.5") && has("bounds at 0.00 2.50 0.00 radius 0.250"));
    CHECK("a record line carries the program and its number", rc::format_record(0xabc, 2, "instance 0").find("0000000000000abc: record 2: instance 0") != std::string::npos);
    c.clear();
    CHECK("cleared for the next interval", c.empty());
    std::puts("ok");
    return 0;
}
