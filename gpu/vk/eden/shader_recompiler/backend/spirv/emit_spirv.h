// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

// SPDX-FileCopyrightText: Copyright 2021 yuzu Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <vector>

#include "common/common_types.h"
#include "shader_recompiler/backend/bindings.h"
#include "shader_recompiler/frontend/ir/program.h"
#include "shader_recompiler/profile.h"
#include "shader_recompiler/runtime_info.h"

namespace Shader::Backend::SPIRV {

constexpr u32 NUM_TEXTURE_SCALING_WORDS = 4;
constexpr u32 NUM_IMAGE_SCALING_WORDS = 2;
constexpr u32 NUM_TEXTURE_AND_IMAGE_SCALING_WORDS =
    NUM_TEXTURE_SCALING_WORDS + NUM_IMAGE_SCALING_WORDS;

struct RescalingLayout {
    alignas(16) std::array<u32, NUM_TEXTURE_SCALING_WORDS> rescaling_textures;
    alignas(16) std::array<u32, NUM_IMAGE_SCALING_WORDS> rescaling_images;
    u32 down_factor;
};
struct RenderAreaLayout {
    std::array<f32, 4> render_area;
};
constexpr u32 RESCALING_LAYOUT_WORDS_OFFSET = offsetof(RescalingLayout, rescaling_textures);
constexpr u32 RESCALING_LAYOUT_DOWN_FACTOR_OFFSET = offsetof(RescalingLayout, down_factor);
constexpr u32 RENDERAREA_LAYOUT_OFFSET = offsetof(RenderAreaLayout, render_area);
// (longshot) guest memory's page table, a u64 device address pushed to every compute program that reads global memory, after the blocks
// above. It was a constant in the SPIR-V, and the address changes from run to run: the drivers' pipeline caches never hit
constexpr u32 GUEST_PAGES_PUSH_OFFSET = sizeof(RescalingLayout) + sizeof(RenderAreaLayout);
// (longshot) a task program's first workgroup: NVN draws tasks [first, first + count), Vulkan from 0. The address of the draw's first
// (a u32, 16 bytes per draw of an indirect draw, read at + DrawIndex * 16) is pushed here
constexpr u32 MESH_FIRST_PUSH_OFFSET = GUEST_PAGES_PUSH_OFFSET + 8;
// (longshot, MeshCountDraws) a fallback task or mesh stage's draw index (a GLCompute stage has no DrawIndex): a u32 in the 4 bytes
// after the fallback's first, in the same 8-byte slot (a fallback task program's first is a u32), so no offset after it moves.
// vk_draw.cpp pushes 0 for a single draw and i for record i of a count draw; only stages that load DrawID declare it
constexpr u32 MESH_DRAW_ID_PUSH_OFFSET = MESH_FIRST_PUSH_OFFSET + 4;
// (longshot) the mesh shader fallback's buffers, after it: the task payloads and the vertex records (u64 device addresses).
// Paths without the fallback never push them.
constexpr u32 MESH_FALLBACK_PUSH_OFFSET = MESH_FIRST_PUSH_OFFSET + 8;
constexpr u32 MESH_FALLBACK_PAYLOAD_PUSH_OFFSET = MESH_FALLBACK_PUSH_OFFSET;
constexpr u32 MESH_FALLBACK_RECORDS_PUSH_OFFSET = MESH_FALLBACK_PUSH_OFFSET + 8;
constexpr u32 MESH_FALLBACK_INDIRECT_INPUT_PUSH_OFFSET = MESH_FALLBACK_PUSH_OFFSET + 16;
constexpr u32 MESH_FALLBACK_PUSH_END = MESH_FALLBACK_PUSH_OFFSET + 24;
// (longshot, C0) the presence words (reports/2026-11-14-null-descriptors-design.md 3.8): u32 presence[Program::presence_words] after
// the blocks above, stride 4, one bit per descriptor element of the uniform-texel, storage-texel, sampled-image and storage-image
// descriptors, numbered as backend/bindings.h (Bindings::presence) says; a set bit: the element is bound to a real resource, a clear
// one: to a null dummy (size and LOD queries read 0, texel and storage-image accesses read 0 and drop writes). Emitted, pushed and
// read only with Profile::emulate_null_descriptors (Apple): a stage declares the member only if it reads a bit, sized to cover its
// own highest bit. Without it nothing here exists: no member, no push range growth, the same SPIR-V
constexpr u32 PRESENCE_PUSH_OFFSET = MESH_FALLBACK_PUSH_END;
static_assert(PRESENCE_PUSH_OFFSET == 88, "the presence words' offset is the consumers' contract (vk_draw.cpp kPushSize, push_constants)");
// (longshot) the fallback's mesh workgroups a draw can run: each a slot, a word of the payload buffer saying whether its task
// started it; then each task workgroup's payload. It was 1024, a record block each, and Ocarina's floor grass (433 tasks of
// 32 slots) lost 13 of 14 meshlets. At 16384, Hyrule Field's far trees (3cb76827/4f0c0b40: 721 tasks of 32) lost the tasks
// past 512, a different set each frame as the culling's list order changes: they flickered. 65535: Vulkan's least
// maxComputeWorkGroupCount, which the mesh dispatch can reach; the payload buffer is ~6.5 MB a recording thread at 800 words.
constexpr u32 MESH_FALLBACK_CAPACITY = 65535;
// (longshot) the records buffer: a VkDrawIndirectCommand the vertex stage's draw reads (its vertex count the records written),
// the allocator's word, then the records. A mesh workgroup takes records for its primitives' corners only, so a draw covers
// what was drawn, not every slot's maximum
constexpr u32 MESH_FALLBACK_DRAW_WORD = 0;        // (vertexCount; instanceCount at word 1, set to 1 by the host)
constexpr u32 MESH_FALLBACK_ALLOC_WORD = 4;       // (records taken, past the end too: those that do not fit are not drawn)
// (a VkDispatchIndirectCommand for the mesh workgroups a task program started (y and z 1, set by the host): each started task
// thread takes an index of it and writes its slot there in the payload buffer's map, so the mesh dispatch runs only those. With
// a count from the GPU (DrawMeshTasksIndirect, the floor grass) the host knew none, and dispatched no mesh workgroup)
constexpr u32 MESH_FALLBACK_DISPATCH_WORD = 5;
// (longshot, MeshCountDraws) the census: words 8 and 9 hold the device address of the drawn program's census row (a u64, low
// word first; 0: none), set by the host with the rest of the header at each draw. A fallback stage that cuts something (a
// task's mesh workgroups past task_cap, a slot past MESH_FALLBACK_CAPACITY, records past the area) adds what it cut to a word of
// that row; vk_draw.cpp sums the rows for its report (draw_mesh_report). Nothing is read there unless something was cut
constexpr u32 MESH_FALLBACK_CENSUS_WORD = 8;
// (longshot, MeshCountDraws) the records area's words past the header, set by the host at each draw: the area grows on demand
// (vk_draw.cpp fallback_buffers_of, mesh_area.h), so a mesh workgroup's fit is this over its record's words, not a constant
constexpr u32 MESH_FALLBACK_AREA_WORD = 10;
constexpr u32 MESH_FALLBACK_HEADER_WORDS = 16;
// (the census row's words, MESH_CENSUS_ROW_WORDS of them)
constexpr u32 MESH_CENSUS_CAPPED_MESHLETS = 0;   // mesh workgroups task workgroups asked for past task_cap: sum of count - cap
constexpr u32 MESH_CENSUS_CAPPED_TASKS = 1;      // task workgroups whose count was past task_cap
constexpr u32 MESH_CENSUS_MOST_MESHLETS = 2;     // the largest such count (an atomic max)
constexpr u32 MESH_CENSUS_TASKS_PAST = 3;        // task workgroups with meshlets whose first slot lies past the capacity
constexpr u32 MESH_CENSUS_SLOTS_PAST = 4;        // meshlets a task started that were refused: their slot past the capacity
constexpr u32 MESH_CENSUS_MESH_PAST = 5;         // mesh workgroups of a mesh-only program past the capacity, with primitives
constexpr u32 MESH_CENSUS_RECORDS_PAST = 6;      // records past the area: the sum of each workgroup's that did not fit
constexpr u32 MESH_CENSUS_GROUPS_UNFIT = 7;      // mesh workgroups whose records did not fit
constexpr u32 MESH_CENSUS_RECORDS_NEED = 8;      // the most words of area a draw took (its allocator's end at a workgroup that did not
                                                 // fit, times its record's words; 0xFFFFFFFF past that): the area grows to it
constexpr u32 MESH_CENSUS_ROW_WORDS = 16;
constexpr u32 MESH_FALLBACK_RECORD_WORDS = 16u << 20;   // (the first area: 64 MB, ~47k grass primitives of 31 words are 17 MB)

[[nodiscard]] std::vector<u32> EmitSPIRV(const Profile& profile, const RuntimeInfo& runtime_info, IR::Program& program, Bindings& bindings);
[[nodiscard]] inline std::vector<u32> EmitSPIRV(const Profile& profile, IR::Program& program) {
    Bindings binding;
    return EmitSPIRV(profile, {}, program, binding);
}

} // namespace Shader::Backend::SPIRV
