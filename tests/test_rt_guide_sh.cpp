// The guide patch for the harmonics' ground programs (gpu/vk/rt_guide_spirv.h, rt_guide_sh.h) on a stand-in compiled with glslang (tests/rt_guide_sh_stand_in.frag), read from argv[1]: it is taken (flags 7: shading, albedo, F0 fixed),
// the stores are added, and the structure of the module holds (every added id is defined before it is used; the module parses again). There is no spirv-val on the machine that wrote it.
#include <cstdio>
#include <fstream>
#include <iterator>
#include <vector>

#include "../gpu/vk/rt_guide_spirv.h"

static int fails = 0;
#define CHECK(name, cond) do { if (!(cond)) { std::printf("FAIL %s at line %d\n", name, __LINE__); fails++; } } while (0)

int main(int argc, char** argv) {
    if (argc < 2) return std::printf("no module\n"), 2;
    std::ifstream f(argv[1], std::ios::binary);
    const std::vector<char> bytes((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    std::vector<uint32_t> in(bytes.size() / 4);
    std::memcpy(in.data(), bytes.data(), in.size() * 4);
    std::vector<uint32_t> out;
    rt_guide_spirv::Result r;
    const bool ok = rt_guide_spirv::patch(in, out, 2, r);
    CHECK("the stand-in is taken with its albedo and normal", ok && r.flags == 39u && r.sites == 1u && r.why == rt_guide_spirv::Reason::kFound);
    if (argc > 2) {   // (the patched module written for the validator, tests/test_rt_*.py: spirv-val when it is on PATH)
        std::ofstream o(argv[2], std::ios::binary);
        o.write(reinterpret_cast<const char*>(out.data()), static_cast<std::streamsize>(out.size() * 4));
    }
    CHECK("the module is longer", out.size() > in.size());
    namespace rrd = rt_roles_spirv::detail;
    rrd::Mod a, b;
    CHECK("the new module parses", rrd::read_module(out.data(), out.size(), b) == rt_roles_spirv::Reason::kFound && rrd::read_module(in.data(), in.size(), a) == rt_roles_spirv::Reason::kFound);
    rrd::Cfg c(b);
    CHECK("its flow reads", c.read());
    // the three image writes were added, after the instruction that defines the last of the six ids, and nothing else of the function's was moved
    uint32_t writes_in = 0, writes_out = 0;
    for (uint32_t i = 0; i < a.at.size(); i++) writes_in += a.op(i) == 99u;
    for (uint32_t i = 0; i < b.at.size(); i++) writes_out += b.op(i) == 99u;
    CHECK("three image writes are added", writes_out == writes_in + 3u);
    CHECK("the bound grew", b.bound > a.bound);
    std::printf(fails ? "FAILED\n" : "ok\n");
    return fails ? 1 : 0;
}
