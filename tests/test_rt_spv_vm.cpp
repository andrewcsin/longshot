// The vertex stage interpreter (gpu/vk/rt_spv_vm.h) on a small module built here: a stage that reads an attribute, a constant block word and a storage word, branches on a comparison, takes a phi, does float
// arithmetic with Fma and Sin, and writes a location and the position. No game, no Vulkan.
#include "../gpu/vk/rt_spv_vm.h"

#include <cmath>
#include <cstdio>
#include <vector>

#define CHECK(name, condition) do { if (!(condition)) { std::fprintf(stderr, "FAIL %s at line %d\n", name, __LINE__); return 1; } } while (0)

namespace vm = mkwvk::rt_spv_vm;

namespace {
struct Builder {
    std::vector<uint32_t> w{0x07230203u, 0x00010300u, 0u, 0u, 0u};
    uint32_t next = 1;
    uint32_t id() { return next++; }
    void op(uint32_t code, std::initializer_list<uint32_t> args) {
        w.push_back(static_cast<uint32_t>((args.size() + 1) << 16) | code);
        for (uint32_t a : args) w.push_back(a);
    }
    void name(uint32_t target, const char* s) {
        std::vector<uint32_t> text;
        uint32_t word = 0;
        int k = 0;
        for (const char* p = s;; p++) {
            word |= static_cast<uint32_t>(static_cast<unsigned char>(*p)) << (8 * k);
            if (++k == 4 || !*p) {
                text.push_back(word), word = 0, k = 0;
                if (!*p) break;
            }
        }
        if (text.back() >> 24 != 0 && s[0]) {   // (a string whose length is a multiple of 4 needs a terminating word)
        }
        w.push_back(static_cast<uint32_t>((text.size() + 2) << 16) | 5u);
        w.push_back(target);
        for (uint32_t t : text) w.push_back(t);
    }
    void finish() { w[3] = next; }
};
uint32_t fbits(float f) {
    uint32_t u;
    std::memcpy(&u, &f, 4);
    return u;
}
}  // namespace

int main() {
    Builder b;
    const uint32_t t_void = b.id(), t_fn = b.id(), t_f = b.id(), t_u = b.id(), t_v4 = b.id(), t_bool = b.id(), glsl = b.id();
    const uint32_t t_pin = b.id(), t_pout = b.id(), t_arr = b.id(), t_st = b.id(), t_pc = b.id(), t_rarr = b.id(), t_sst = b.id(), t_ps = b.id(), t_pcf = b.id(), t_psf = b.id();
    const uint32_t in_attr = b.id(), out_attr = b.id(), pos = b.id(), cblk = b.id(), sblk = b.id();
    const uint32_t c0 = b.id(), c1 = b.id(), c2 = b.id(), c3 = b.id(), c_half = b.id(), c_two = b.id(), c_sin = b.id(), c_big = b.id(), c_arr = b.id();
    const uint32_t fn = b.id(), l0 = b.id(), l1 = b.id(), l2 = b.id(), l3 = b.id(), entry = fn;
    b.op(17, {1});                                        // (Capability Shader)
    b.op(11, {glsl, 0x4c534c47u, 0x6474732eu, 0x3035342eu, 0u});   // (ExtInstImport "GLSL.std.450")
    b.op(14, {0, 1});                                     // (MemoryModel)
    b.op(15, {0, entry, 0x6e69616du, 0u, in_attr, out_attr, pos});   // (EntryPoint Vertex %fn "main" ...)
    b.name(cblk, "c13"), b.name(sblk, "ssbo1"), b.name(in_attr, "in_attr1"), b.name(out_attr, "out_attr5");
    b.op(71, {in_attr, 30, 1}), b.op(71, {out_attr, 30, 5}), b.op(71, {pos, 11, 0});   // (Decorate Location 1, Location 5, BuiltIn Position)
    b.op(19, {t_void}), b.op(33, {t_fn, t_void});
    b.op(22, {t_f, 32}), b.op(21, {t_u, 32, 0}), b.op(23, {t_v4, t_f, 4}), b.op(20, {t_bool});
    b.op(32, {t_pin, 1, t_v4}), b.op(32, {t_pout, 3, t_v4});
    b.op(43, {t_u, c_arr, 4});
    b.op(28, {t_arr, t_f, c_arr}), b.op(30, {t_st, t_arr}), b.op(32, {t_pc, 2, t_st}), b.op(32, {t_pcf, 2, t_f});
    b.op(29, {t_rarr, t_u}), b.op(30, {t_sst, t_rarr}), b.op(32, {t_ps, 12, t_sst}), b.op(32, {t_psf, 12, t_u});
    b.op(43, {t_u, c0, 0}), b.op(43, {t_u, c1, 1}), b.op(43, {t_u, c2, 2}), b.op(43, {t_u, c3, 3});
    b.op(43, {t_f, c_half, fbits(0.5f)}), b.op(43, {t_f, c_two, fbits(2.0f)}), b.op(43, {t_f, c_sin, fbits(1.0f)}), b.op(43, {t_f, c_big, fbits(10.0f)});
    b.op(59, {t_pin, in_attr, 1}), b.op(59, {t_pout, out_attr, 3}), b.op(59, {t_pout, pos, 3}), b.op(59, {t_pc, cblk, 2}), b.op(59, {t_ps, sblk, 12});
    b.op(54, {t_void, fn, 0, t_fn});
    b.op(248, {l0});
    const uint32_t v_in = b.id(), x = b.id(), a_c = b.id(), cw = b.id(), a_s = b.id(), sw = b.id(), cmp = b.id();
    b.op(61, {t_v4, v_in, in_attr});                       // (the attribute, a vec4)
    b.op(81, {t_f, x, v_in, 0});                           // (CompositeExtract x)
    b.op(65, {t_pcf, a_c, cblk, c0, c1});                  // (c13.f[1])
    b.op(61, {t_f, cw, a_c});
    b.op(65, {t_psf, a_s, sblk, c0, c2});                  // (ssbo1.u[2])
    b.op(61, {t_u, sw, a_s});
    b.op(190, {t_bool, cmp, x, c_two});                    // (x >= 2.0)
    b.op(247, {l3, 0});
    b.op(250, {cmp, l1, l2});
    b.op(248, {l1});
    const uint32_t fm = b.id();
    b.op(12, {t_f, fm, glsl, 50, x, c_two, cw});           // (Fma(x, 2, c13.f[1]))
    b.op(249, {l3});
    b.op(248, {l2});
    const uint32_t sn = b.id();
    b.op(12, {t_f, sn, glsl, 13, c_sin});                  // (Sin(1))
    b.op(249, {l3});
    b.op(248, {l3});
    const uint32_t ph = b.id(), sf = b.id(), res = b.id(), res2 = b.id();
    b.op(245, {t_f, ph, fm, l1, sn, l2});                  // (the phi)
    b.op(112, {t_f, sf, sw});                              // (ConvertUToF of the storage word)
    b.op(80, {t_v4, res, ph, sf, cw, x});                  // (CompositeConstruct)
    b.op(62, {out_attr, res});
    b.op(133, {t_f, res2, ph, c_half});
    b.op(80, {t_v4, b.id(), res2, res2, res2, c_big});
    const uint32_t last = b.next - 1;
    b.op(62, {pos, last});
    b.op(253, {});
    b.op(56, {});
    b.finish();
    vm::Vm machine(b.w);
    CHECK("the module is a vertex stage with an entry function", machine.ok());
    const auto run = [&](float attr_x, vm::Out& o) {
        vm::Env env;
        env.attr = [&](uint32_t loc, uint32_t out[4]) {
            if (loc != 1) return false;
            out[0] = fbits(attr_x), out[1] = 0, out[2] = 0, out[3] = 0;
            return true;
        };
        env.cbuf = [](uint32_t block, uint32_t word, uint32_t* bits) { return block == 13 && word == 1 ? (*bits = fbits(0.25f), true) : false; };
        env.storage = [](uint32_t ssbo, uint64_t byte, uint32_t width, uint32_t* out) { return ssbo == 1 && byte == 8 && width == 4 ? (out[0] = 7u, true) : false; };
        return machine.run(env, o);
    };
    vm::Out o;
    CHECK("x = 3 takes the first branch: Fma(3, 2, 0.25) = 6.25", run(3.0f, o) && o.location.count(5) && std::fabs(std::bit_cast<float>(o.location[5][0]) - 6.25f) < 1e-6f);
    CHECK("the storage word converted: 7, the block word 0.25, the attribute 3", std::fabs(std::bit_cast<float>(o.location[5][1]) - 7.0f) < 1e-6f && std::fabs(std::bit_cast<float>(o.location[5][2]) - 0.25f) < 1e-6f &&
                                                                                   std::fabs(std::bit_cast<float>(o.location[5][3]) - 3.0f) < 1e-6f);
    CHECK("the position: the phi times a half, and the constant 10", o.has_position && std::fabs(std::bit_cast<float>(o.position[0]) - 3.125f) < 1e-6f && std::fabs(std::bit_cast<float>(o.position[3]) - 10.0f) < 1e-6f);
    CHECK("x = 1 takes the other branch: Sin(1)", run(1.0f, o) && std::fabs(std::bit_cast<float>(o.location[5][0]) - std::sin(1.0f)) < 1e-6f);
    vm::Out missing;
    vm::Env empty;
    CHECK("a stage whose words are not readable stops with the reason", !machine.run(empty, missing) && missing.why.find("vertex attribute") != std::string::npos);
    std::puts("ok");
    return 0;
}
