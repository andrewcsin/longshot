// (longshot, FanIndirect: reports/2026-11-14-fan-indirect.md) Indirect triangle fans of more than one record on MoltenVK.
// Metal has no fans. MoltenVK 1.4.2 draws a fan pipeline's indirect draw (MVKCmdDraw.mm:731 → :676, and :1052) with one compute
// dispatch for all of the draw's records (:1184-1211), a thread a record (MVKCommandPipelineStateFactoryShaderSource.h:298-332,
// :227-263): thread i writes record i's triangles, 3(n−2) indices for its n, into ONE temporary index buffer shared by the records
// (:1128-1132, 128 Ki indices), starting at record i's own first index (an indexed draw), or at its first vertex (a plain draw,
// through identity indices a first dispatch writes there, :265-284); then record i is drawn from that position. The triangles
// take three times the room of the fan they come from, so two records whose first indices (first vertices) differ by less than the
// earlier one's 3(n−2) write over each other's indices from threads that run together, and a record is drawn from indices another
// record wrote (PV-01: raw_fan_ind, raw_fan_indi16, reports/2026-11-14-provoking-first.md). A record alone has the temporary to
// itself; two records with the same first index write the same indices. MoltenVK main 5189f8de is the same (MVKCmdDraw.mm:892,
// :1265, :1341-1345; the shader unchanged).
// This header holds what the CPU decides; vk_draw.cpp counts the draws (draw_fan_indirect_report, log-only) and
// tests/test_fan_indirect.py checks both.
#pragma once

#include <cstdint>

namespace fan_indirect {

/// VK_PRIMITIVE_TOPOLOGY_TRIANGLE_FAN (fixed by the specification; vk_draw.cpp checks it). On MoltenVK a fan always binds a pipeline
/// built as a fan (FanKey, fan_key.h), so the draw's own topology says which path MoltenVK takes
constexpr int kTriangleFan = 5;

/// The records an indirect draw reads, as draw() gives them to the driver: maxDrawCount, at least one (vk_draw.cpp's std::max(d.max, 1))
constexpr uint32_t records(int max_draw_count) { return max_draw_count > 1 ? (uint32_t)max_draw_count : 1u; }

/// Whether an indirect draw is one MoltenVK converts through that shared temporary: on MoltenVK, a fan
constexpr bool counted(bool moltenvk, bool indirect, int topology) { return moltenvk && indirect && topology == kTriangleFan; }

}   // namespace fan_indirect
