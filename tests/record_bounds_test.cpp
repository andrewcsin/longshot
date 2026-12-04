// gpu/vk/record_bounds.h: a draw's arguments and a texture's description bounded, and the layout built from the
// description (the renderer's own copy of host/nvn_layout.c), never taken from the host; run by tests/test_record_bounds.py.
#include <cstdio>   // (before the layout, whose hidden visibility would cover them)
#include <cstdlib>
#include "gpu/vk/nvn_layout.cpp"
#include "gpu/vk/record_bounds.h"
#include <cstdio>
#include <cstdlib>
#include <initializer_list>

#define CHECK(x) do { if (!(x)) { std::fprintf(stderr, "FAIL:%d %s\n", __LINE__, #x); std::exit(1); } } while (0)
using namespace mkwvk;

struct Args {   // (DrawArgs' fields the check reads, without Vulkan)
    int prim = 4, itype = 1, count = 3, first = 0, base_vertex = 0, base_instance = 0, instances = 1, max = 0, stride = 0;
    bool indexed = false, mesh = false;
    uint64_t indirect = 0, count_addr = 0;
};

static nvn_texdesc tex2d(uint32_t w, uint32_t h, uint32_t levels) {
    nvn_texdesc d{};
    d.target = 1, d.format = 0x25, d.width = w, d.height = h, d.depth = 1, d.levels = levels;   // (2D, RGBA8)
    return d;
}

int main() {
    Args a;
    CHECK(draw_args_check(a) == kDrawOk);
    a.count = -1;
    CHECK(draw_args_check(a) == kDrawCount);   // (as Vulkan's unsigned: ~4 billion vertices)
    a = Args{}, a.first = -5;
    CHECK(draw_args_check(a) == kDrawFirst);
    a.indexed = true;
    CHECK(draw_args_check(a) == kDrawOk);      // (an indexed draw's first is not its own: base_vertex may be negative)
    a.base_vertex = -100;
    CHECK(draw_args_check(a) == kDrawOk);
    a.itype = 3;
    CHECK(draw_args_check(a) == kDrawIndexType);
    a.itype = -1;
    CHECK(draw_args_check(a) == kDrawIndexType);
    a = Args{}, a.base_instance = -1;
    CHECK(draw_args_check(a) == kDrawInstance);
    a = Args{}, a.indirect = 0x1000, a.max = 4, a.stride = 16;
    CHECK(draw_args_check(a) == kDrawOk);
    a.count = -1;   // (an indirect draw's count is in its records)
    CHECK(draw_args_check(a) == kDrawOk);
    a.stride = 18;
    CHECK(draw_args_check(a) == kDrawIndirect);
    a.stride = -16;
    CHECK(draw_args_check(a) == kDrawIndirect);
    a.stride = 16, a.max = -1;
    CHECK(draw_args_check(a) == kDrawIndirect);
    a.max = 1, a.stride = 1 << 20;
    CHECK(draw_args_check(a) == kDrawIndirect);
    a = Args{}, a.mesh = true, a.count = -7;   // (a mesh draw's groups are bounded where they are used)
    CHECK(draw_args_check(a) == kDrawOk);

    // the layout: the same as the host's for a sane description; none for one past NVN's limits
    for (uint32_t w : {1u, 7u, 64u, 1000u, 4096u, 16384u})
        for (uint32_t levels : {1u, 3u, 15u}) {
            const nvn_texdesc d = tex2d(w, w / 2 + 1, levels);
            nvn_texlayout host{}, mine{};
            nvn_tex_layout(&d, &host);
            CHECK(tex_layout_of(d, mine));
            CHECK(mine.size == host.size && mine.layer_size == host.layer_size && mine.tileH == host.tileH &&
                  mine.tileD == host.tileD && mine.bpb == host.bpb);
        }
    nvn_texlayout L{};
    CHECK(!tex_layout_of(tex2d(1u << 20, 4, 1), L) && L.size == 0);       // (a side past NVN's)
    CHECK(!tex_layout_of(tex2d(64, 64, 1000000), L) && L.size == 0);      // (levels a loop would run for minutes over)
    CHECK(!tex_layout_of(tex2d(65536, 65536, 1), L) && L.size == 0);      // (16 GB: past 4 GB)
    nvn_texdesc arr = tex2d(16384, 16384, 1);
    arr.target = 4, arr.depth = 2048;                                     // (a 2D array of 2 TB)
    CHECK(!tex_layout_of(arr, L));
    nvn_texdesc ms = tex2d(64, 64, 1);
    ms.samples = 3;
    CHECK(!tex_desc_sane(ms));
    ms.samples = 4;
    CHECK(tex_desc_sane(ms));
    nvn_texdesc buf{};
    buf.target = 10, buf.format = 0x25, buf.width = 1u << 20, buf.levels = 99;   // (a buffer texture: one level, whatever levels says)
    CHECK(tex_layout_of(buf, L) && L.size == (1ull << 20) * 4);
    buf.width = 1u << 30;
    CHECK(!tex_layout_of(buf, L));
    // a compute program's workgroup and shared memory at the device's limits (an RX 9070 XT's 32 KB, 1024 invocations)
    {
        const uint32_t wmax[3] = {1024, 1024, 64};
        uint32_t local[3] = {64, 1, 1}, shared = 16384;
        CHECK(!compute_caps(local, shared, wmax, 1024, 32768) && local[0] == 64 && shared == 16384);   // (the game's: unchanged)
        uint32_t big[3] = {0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu}, huge = 0xFFFFFFFFu;
        CHECK(compute_caps(big, huge, wmax, 1024, 32768));
        CHECK(big[0] <= 1024 && big[1] <= 1024 && big[2] <= 64 && (uint64_t)big[0] * big[1] * big[2] <= 1024 && huge == 32768);
        uint32_t zero[3] = {0, 0, 0}, s0 = 0;
        compute_caps(zero, s0, wmax, 1024, 32768);
        CHECK(zero[0] == 1 && zero[1] == 1 && zero[2] == 1);
    }
    std::printf("ok record_bounds: draws' counts, strides and index types; textures' sides, levels, samples and size\n");
    return 0;
}
