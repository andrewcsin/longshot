// (longshot, Widen8: widen8.h) The 8-bit indexed draws ahead of a pass in the replay's op stream: what LS widens before the pass begins.
// Only which ranges are widened follows from it, never what a draw binds: a draw binds widened indices only through widen8::Table::find,
// which checks the pass instance, the binding and the draws between. A draw the scan misses binds its 8-bit indices as before.
#pragma once

#include <cstdint>
#include <cstring>
#include <vector>

#include "../render/rx_nvn.h"
#include "widen8.h"

namespace widen8 {

/// From the op at p (the one beginning the pass) in [p, end) (end null: to NOP_END): every direct or indirect 8-bit indexed draw that is
/// not a quad draw (draw() makes a quad draw's indices 32-bit), as {ibuf, count} and {ibuf, 0, indirect}, at most `most` of them. It
/// stops where LS's pass ends or the GPU's timeline may write memory before a later draw: a barrier, a dispatch, a mesh draw (the
/// fallback's dispatches), a copy, a texture or buffer clear, an event's signal or wait, a render-target change, a colour or depth clear
/// after a draw (it ends the pass), the end. A part split (maybe_split) may end the pass sooner: the draws found past it are in another
/// pass instance, so they bind their 8-bit indices or the ranges widened again before their own pass, never these
inline void scan(const uint8_t* p, const uint8_t* end, size_t most, std::vector<Want>& out) {
    bool drew = false;
    while ((!end || p < end) && out.size() < most) {
        if (end && (uint64_t)(end - p) < sizeof(nvn_op_hdr)) return;   // (a header cut short by the end: nothing read past it)
        nvn_op_hdr h;
        std::memcpy(&h, p, sizeof h);
        if (h.size < sizeof h || (end && h.size > (uint64_t)(end - p))) return;
        const uint8_t* a = p + sizeof h;
        const uint32_t avail = h.size - (uint32_t)sizeof h;
        switch (h.op) {
        case NOP_END: case NOP_BARRIER: case NOP_DISPATCH: case NOP_DISPATCH_INDIRECT: case NOP_DRAW_MESH: case NOP_SIGNAL_EVENT:
        case NOP_WAIT_EVENT: case NOP_COPY_B2B: case NOP_COPY_B2T: case NOP_COPY_T2B: case NOP_COPY_T2T: case NOP_CLEAR_TEX:
        case NOP_CLEAR_BUF: case NOP_SET_RT:
            return;
        case NOP_CLEAR_COLOR: case NOP_CLEAR_DS:
            if (drew) return;
            break;
        case NOP_DRAW:
            drew = true;
            break;
        case NOP_DRAW_IDX: {
            if (avail < sizeof(nvn_p_draw_idx)) return;
            nvn_p_draw_idx d;
            std::memcpy(&d, a, sizeof d);
            if (d.itype == 0 && d.prim != NVN_DRAW_PRIMITIVE_QUADS && d.count > 0) out.push_back({d.ibuf, (uint64_t)d.count, false});
            drew = true;
            break;
        }
        case NOP_DRAW_INDIRECT: {
            if (avail < sizeof(nvn_p_draw_indirect)) return;
            nvn_p_draw_indirect d;
            std::memcpy(&d, a, sizeof d);
            if (d.indexed && d.itype == 0 && d.prim != NVN_DRAW_PRIMITIVE_QUADS) out.push_back({d.ibuf, 0, true});
            drew = true;
            break;
        }
        default:
            break;
        }
        p += h.size;
    }
}

} // namespace widen8
