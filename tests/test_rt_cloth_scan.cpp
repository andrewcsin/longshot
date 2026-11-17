// The cloth probe's SPIR-V scan (gpu/vk/rt_cloth_scan.h): a position moved by a sine of a uniform-fed value is found, with the uniform word, and a sine of an attribute alone, or no sine, is not. The modules are
// made here by hand (the scan does not look at types). tests/test_rt_cloth_scan.py builds and runs this. No Vulkan, no game.
#include "../gpu/vk/rt_cloth_scan.h"

#include <cstdio>
#include <vector>

#define CHECK(name, condition) do { if (!(condition)) { std::fprintf(stderr, "FAIL %s at line %d\n", name, __LINE__); return 1; } } while (0)

namespace cl = mkwvk::rt::cloth;

namespace {
struct Module {
    std::vector<uint32_t> w{0x07230203u, 0x00010500u, 0, 100, 0};
    void inst(uint32_t op, std::initializer_list<uint32_t> ops) {
        w.push_back((static_cast<uint32_t>(ops.size() + 1) << 16) | op);
        w.insert(w.end(), ops.begin(), ops.end());
    }
};
// ids: 1 GLSL.std.450, 4 float type, 5 uint type, 9 pointer type, 20 the position output, 21 the uniform block (binding 6), 22 an attribute, 30 and 31 constants 0 and 169
Module make(int kind) {   // 0 sin(uniform word) * attribute, 1 sin(attribute) * uniform, 2 no sine
    Module m;
    m.inst(11, {1, 0x4c534c47u, 0x74732e4cu, 0x3035342eu, 0});   // ("GLSL" ".std" ".450")
    m.inst(71, {20, 11, 0});
    m.inst(71, {21, 33, 6});
    m.inst(43, {5, 30, 0});
    m.inst(43, {5, 31, 169});
    m.inst(59, {9, 20, 3});
    m.inst(59, {9, 21, 2});
    m.inst(59, {9, 22, 1});
    m.inst(65, {4, 40, 21, 30, 31});
    m.inst(61, {4, 41, 40});
    m.inst(61, {4, 42, 22});
    if (kind == 0) m.inst(12, {4, 43, 1, 13, 41}), m.inst(133, {4, 44, 43, 42});
    else if (kind == 1) m.inst(12, {4, 43, 1, 14, 42}), m.inst(133, {4, 44, 43, 41});
    else m.inst(133, {4, 44, 41, 42});
    m.inst(62, {20, 44});
    return m;
}
}  // namespace

int main() {
    {
        const Module m = make(0);
        const cl::Scan s = cl::scan_vertex(m.w.data(), m.w.size());
        CHECK("a sine of a uniform word reaches the position", s.ok && s.sine_to_position && s.sine_terms == 1);
        CHECK("and names the word: binding 6, word 169", s.words.size() == 1 && s.words[0].first == 6 && s.words[0].second == 169);
    }
    {
        const Module m = make(1);
        const cl::Scan s = cl::scan_vertex(m.w.data(), m.w.size());
        CHECK("a cosine of an attribute is a term but not fed by a uniform", s.ok && !s.sine_to_position && s.sine_terms == 1 && s.words.empty());
    }
    {
        const Module m = make(2);
        const cl::Scan s = cl::scan_vertex(m.w.data(), m.w.size());
        CHECK("no sine", s.ok && !s.sine_to_position && s.sine_terms == 0);
    }
    {
        const Module m = make(0);
        std::vector<uint32_t> bad = m.w;
        bad[0] = 0;
        CHECK("not SPIR-V", !cl::scan_vertex(bad.data(), bad.size()).ok);
        std::vector<uint32_t> cut(m.w.begin(), m.w.begin() + 12);
        CHECK("a cut module is refused or has no position", !cl::scan_vertex(cut.data(), cut.size()).sine_to_position);
        Module no_position;
        no_position.inst(59, {9, 20, 3});
        CHECK("no position output", !cl::scan_vertex(no_position.w.data(), no_position.w.size()).ok);
    }
    {
        // a sine whose result is stored in a private variable and loaded again reaches the position through the variable
        Module m;
        m.inst(11, {1, 0x4c534c47u, 0, 0, 0});
        m.inst(71, {20, 11, 0});
        m.inst(71, {21, 33, 3});
        m.inst(43, {5, 30, 0});
        m.inst(43, {5, 31, 7});
        m.inst(59, {9, 20, 3});
        m.inst(59, {9, 21, 2});
        m.inst(59, {9, 23, 6});
        m.inst(65, {4, 40, 21, 30, 31});
        m.inst(61, {4, 41, 40});
        m.inst(12, {4, 43, 1, 13, 41});
        m.inst(62, {23, 43});
        m.inst(61, {4, 45, 23});
        m.inst(62, {20, 45});
        const cl::Scan s = cl::scan_vertex(m.w.data(), m.w.size());
        CHECK("through a variable", s.ok && s.sine_to_position && s.words.size() == 1 && s.words[0].first == 3 && s.words[0].second == 7);
    }
    std::puts("ok");
    return 0;
}
