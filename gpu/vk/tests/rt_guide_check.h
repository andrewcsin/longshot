// A structural check of a SPIR-V module, for the tests of rt_guide_spirv.h (there is no spirv-val on this PC): every id has one definition, every operand names a definition, and a value
// used in the entry function is defined in a block that dominates the use (or before it in the same block; a phi's operand: anywhere). It does not know types; the patch's own
// instructions are checked for those in the test by their words. Not a validator, a net for the one fault a patch of ours can make unnoticed: a value used where it is not defined.
#pragma once

#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "rt_roles_spirv.h"

namespace rt_guide_check {

/// "" when the module passes, else what is wrong
inline std::string check(const std::vector<uint32_t>& w) {
    namespace rd = rt_refl_spirv::detail;
    namespace rrd = rt_roles_spirv::detail;
    rrd::Mod m;
    if (rrd::read_module(w.data(), w.size(), m) != rt_roles_spirv::Reason::kFound) return "the module is not read";
    rrd::Cfg c(m);
    if (!c.read()) return "the entry function's blocks are not read";
    const uint32_t count = static_cast<uint32_t>(m.at.size());
    // 1. one definition each
    std::unordered_map<uint32_t, uint32_t> defs;
    for (uint32_t i = 0; i < count; i++) {
        const rd::Shape s = rd::shape_of(m.op(i));
        if (!s.known() || s.result <= 0) continue;
        const uint32_t id = m.a(i)[s.result];
        if (id == 0 || id >= m.bound) return "an id outside the bound (" + std::to_string(id) + ")";
        if (!defs.emplace(id, i).second) return "an id defined twice (" + std::to_string(id) + ")";
    }
    // 2. every operand has a definition, and is available where it is used
    const auto avail = [&](uint32_t d, uint32_t use) {
        const uint32_t bd = c.block_of[d], bu = c.block_of[use];
        if (bd == rt_roles_spirv::kNone || bu == rt_roles_spirv::kNone) return true;   // (a global, or the use is not in the entry function)
        if (bd == bu) return d < use;
        return c.dominates(bd, bu);
    };
    for (uint32_t i = 0; i < count; i++) {
        const uint32_t* a = m.a(i);
        const uint32_t code = m.op(i);
        std::string bad;
        rd::ids_of(a, [&](uint32_t k) {
            if (!bad.empty()) return;
            if (code == 12 && k == 3) return;   // (the extended instruction set's import: no shape of its own)
            const uint32_t id = a[k];
            const rd::Shape s = rd::shape_of(code);
            if (s.result > 0 && k == static_cast<uint32_t>(s.result)) return;   // (the instruction's own result)
            const int32_t d = m.def_of(id);   // (the module reader's table: it also takes the results of instructions the shape table does not know)
            if (d < 0) {
                bad = "an operand with no definition (id " + std::to_string(id) + ", instruction " + std::to_string(code) + ", word " + std::to_string(m.at[i]) + ", operand " + std::to_string(k) + ")";
                return;
            }
            const uint32_t di = static_cast<uint32_t>(d);
            if (code == rd::OpPhi) return;   // (a phi's operands are available at the end of their predecessors)
            if (c.block_of[di] != rt_roles_spirv::kNone && rd::shape_of(m.op(di)).result == 2 && !avail(di, i))
                bad = "a value used where its definition does not dominate (id " + std::to_string(id) + ", instruction " + std::to_string(code) + ")";
        });
        if (!bad.empty()) return bad;
    }
    return "";
}

}   // namespace rt_guide_check
