// The ray tracing scene's persistent instance store (rt_inst_policy.h has its logic; docs/ray-tracing.md, Persistent instances).
// RX_VK_RT_PERSIST=0 (default) the top level is made as before from every instance every frame; 1 the models the camera drew once and
// the static shadow map's casters keep a slot in the instance buffer and in the tables indexed by instance number, written when they
// change; check: the store is used and each frame compared with what the old rules say it should hold, mismatches logged in full.
// Ours, not #727's: vk_rt_scene.cpp has marked hook lines only.
#pragma once

#include "vk_rt.h"

#include "rt_inst_bound.h"
#include "rt_inst_policy.h"

namespace mkwvk::rt::inst {

enum class Mode { kOff, kOn, kCheck };
/// RX_VK_RT_PERSIST, read once
Mode mode();
Store& store();

/// The frame's decision, before anything else of the top level: `forced` names what keeps the store off this frame (a diagnostic that lists
/// instances by number), or is null. The store begins its frame (or is let go when it was on and is not now)
void frame_begin(uint64_t frame, const char* forced);
bool active();
bool checking();
/// Rows [0, stable()) of the instance array and of the tables are the store's, the frame's placed instances come after; 0: no store this frame
uint32_t stable();
/// The rows of the frame before that the tables keep (the store's rows then: the ones since are new, and are zero)
uint32_t kept_rows();
/// The store was let go this frame (it was on and is not, or it is on again): the slot numbers the scene kept in its notes mean nothing
bool was_reset();
/// The tables' rows to write this frame (the same for each table, taken from the store once): all, or these runs. Empty and not all: none
const std::vector<Run>& table_runs(bool* all);
/// The instance array's buffer was made new: every row is written
void buffer_made();
/// Slots of a kind let go, and said (why, how many, what is left)
void release_logged(Kind k, const char* why);
/// A gap in the frames (a loading screen): every row is written again, the remembered models are gone
void gap();
/// The store's rows and the frame's placed instances (`dyn`, after them) into the buffer, in the command buffer's order
void upload(VkCommandBuffer cmd, VkBuffer buffer, const VkAccelerationStructureInstanceKHR* dyn, uint32_t ndyn);
/// The frame is recorded: what was hidden by the camera's draws and no longer is shows again
void frame_end(uint32_t placed_fresh);
/// What a mismatch of the check is of, for the counts: a slot with no source, a slot whose bottom level is gone, a field that differs, a slot hidden or not wrongly,
/// a source the old rules place that has no slot; and what is not one: a source with no slot yet because the frame had no row left for it (it is made the next frame)
enum class Why { kOrphan, kBottom, kField, kHidden, kShown, kMissing, kRecord, kCount };
/// A mismatch of the check, told in full while the first ones last, counted
void mismatch(Why why, const char* text);
void check_deferred(uint32_t n);
void check_done(uint32_t compared);
/// The kept set's bound (RX_VK_RT_KEEP_BOUND): remembered models let go for being far, or old
void note_dormant(uint32_t sent, uint32_t woken, uint32_t aged);
/// The status line, every 600 presents
void report();

}   // namespace mkwvk::rt::inst
