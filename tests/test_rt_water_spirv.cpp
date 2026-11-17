// The water patch (gpu/vk/rt_water_spirv.h) on a stand-in module compiled with glslang (tests/rt_water_stand_in.frag), read from the path in argv[1]: what it finds, and the structure of what it makes (there is no spirv-val on the
// machine that wrote the patch): every id the patch adds is defined before the first function, the inserted copy's type is the constant's type, the bound is raised past every new id, every instruction that is not a replaced load is
// the same words as before, and the module still parses.
#include <cstdio>
#include <fstream>
#include <iterator>

#include "../gpu/vk/rt_water_spirv.h"

using namespace mkwvk::rt_water_spirv;

static int fails = 0;
#define CHECK(name, cond) do { if (!(cond)) { std::printf("FAIL %s at line %d\n", name, __LINE__); fails++; } } while (0)

int main(int argc, char** argv) {
    if (argc < 2) return std::printf("no module\n"), 2;
    std::ifstream f(argv[1], std::ios::binary);
    const std::vector<char> bytes((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    std::vector<uint32_t> in(bytes.size() / 4);
    std::memcpy(in.data(), bytes.data(), in.size() * 4);
    CHECK("the stand-in is a SPIR-V module", in.size() > 20 && in[0] == 0x07230203u);

    std::vector<uint32_t> out;
    Report r;
    const bool ok = patch(in, out, &r, true);   // (the ambient made zero too: the structure of the whole patch)
    CHECK("the patch finds the stand-in's terms", ok && r.diffuse == 1 && r.lights == 1 && r.sun == 3 && r.ambient >= 3 && r.why.empty());
    if (argc > 2) {   // (the patched module written for the validator, tests/test_rt_*.py: spirv-val when it is on PATH)
        std::ofstream o(argv[2], std::ios::binary);
        o.write(reinterpret_cast<const char*>(out.data()), static_cast<std::streamsize>(out.size() * 4));
    }
    {   // the default: the baked ambient's loads are kept (the game weighs its traced reflection by the ambient's luminance), the other three terms are made zero as before
        std::vector<uint32_t> keep;
        Report rk;
        const bool okk = patch(in, keep, &rk);
        CHECK("the default patch makes the other three terms zero and none of the ambient", okk && rk.diffuse == r.diffuse && rk.lights == r.lights && rk.sun == r.sun && rk.ambient == 0 && keep.size() <= out.size());
    }
    CHECK("a patched module is longer or as long", out.size() >= in.size());

    const detail::Module a(in), b(out);
    CHECK("both parse", a.ok && b.ok);
    CHECK("the bound is raised by exactly the new ids", b.bound >= a.bound && out[3] == b.bound);
    // every id defined in the output is under its bound, and the new ones are in the global section (before the first function)
    size_t first_function = b.insts.size();
    for (size_t k = 0; k < b.insts.size(); k++)
        if (b.insts[k].op == detail::kOpFunction) {
            first_function = k;
            break;
        }
    bool ids_ok = true, globals_ok = true;
    for (const auto& [id, at] : b.def) {
        ids_ok = ids_ok && id < b.bound && id != 0;
        if (id >= a.bound) globals_ok = globals_ok && at < first_function;   // (a new id is a constant before the first function)
    }
    CHECK("every id is under the bound", ids_ok);
    CHECK("the new ids are defined before the first function", globals_ok);
    // the instructions: the same but for the replaced loads and the inserted constants
    size_t replaced = 0;
    std::vector<size_t> keep;   // (the output's instructions but the constants the patch inserted)
    for (size_t j = 0; j < b.insts.size(); j++) {
        const detail::Inst& y = b.insts[j];
        const bool inserted = j < first_function && (y.op == detail::kOpConstant || y.op == detail::kOpConstantComposite) && b.w[y.at + 2] >= a.bound;
        if (!inserted) keep.push_back(j);
    }
    CHECK("the output has every instruction and only those and the new constants", keep.size() == a.insts.size());
    for (size_t k = 0; k < a.insts.size() && k < keep.size(); k++) {
        const detail::Inst& x = a.insts[k];
        const detail::Inst& y = b.insts[keep[k]];
        if (x.op == detail::kOpLoad && y.op == detail::kOpCopyObject) {
            replaced++;
            CHECK("a replaced load keeps its type and its result", x.n >= 4 && y.n == 4 && a.w[x.at + 1] == b.w[y.at + 1] && a.w[x.at + 2] == b.w[y.at + 2]);
            const detail::Inst* zero = b.get(b.w[y.at + 3]);
            CHECK("the copy's operand is a constant of the load's type", zero && (zero->op == detail::kOpConstant || zero->op == detail::kOpConstantComposite) && b.w[zero->at + 1] == b.w[y.at + 1]);
            CHECK("the zero is defined before the first function", zero && static_cast<size_t>(zero - b.insts.data()) < first_function);
        } else {
            bool same = x.op == y.op && x.n == y.n;
            for (uint32_t w = 0; same && w < x.n; w++) same = a.w[x.at + w] == b.w[y.at + w];
            if (!same) {
                CHECK("an instruction that is not a replaced load is unchanged", false);
                break;
            }
        }
    }
    CHECK("the replaced loads are the ones counted", replaced == static_cast<size_t>(r.total()));
    // the loads the patch left: the tint's, which is not a light term
    size_t loads_in = 0, loads_out = 0;
    for (const detail::Inst& i : a.insts) loads_in += i.op == detail::kOpLoad;
    for (const detail::Inst& i : b.insts) loads_out += i.op == detail::kOpLoad;
    CHECK("loads were taken out and not all of them", loads_out < loads_in && loads_out > 0);

    // a second pass finds nothing: the terms are gone
    std::vector<uint32_t> again;
    Report r2;
    CHECK("a patched module is not patched again", !patch(out, again, &r2) && again.empty() && !r2.why.empty());
    // a module that is not a SPIR-V module, and one with none of the names
    std::vector<uint32_t> junk(30, 7u), nothing;
    CHECK("a module that does not parse is refused", !patch(junk, nothing, nullptr) && nothing.empty());
    CHECK("the keys of the three water programs", is_water_key(0x51b56e5cab37da1full) && is_water_key(0x77882e71868293d1ull) && is_water_key(0x6aec94b96e0e8953ull) && !is_water_key(0x1234ull));
    if (!fails) std::printf("ok\n");
    return fails ? 1 : 0;
}
