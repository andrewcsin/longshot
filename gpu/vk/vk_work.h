// (longshot) Every Vulkan command that does GPU work, or orders it, counts in work_epoch, the recording thread's own count.
// full_barrier (vk_texture.cpp) leaves out a barrier recorded right after another one on the same command buffer with nothing in
// between: the second orders nothing the first did not. The count is the recording thread's own: work another thread records
// (a background upload) never makes this thread's barrier look needed. Include this header AFTER the file's other includes: it turns the calls below
// into a count and the call (a header included after it that names one of them with a '(' after it would be changed too). The
// waits for the GPU are counted too (gpu_wait_stats.h).
#pragma once

#include <atomic>
#include <cstdint>

#include "vk_loader.h"
#include "gpu_wait_stats.h"

namespace mkwvk {
extern thread_local uint64_t work_epoch;   // (vk_texture.cpp)
/// (vk_texture.cpp pass_start_barrier) work other than draw passes recorded since this thread's last full barrier: a dispatch, a
/// copy, a fill or update, a blit or resolve, a clear of a whole image, a query pool's results copied. Draws, the passes'
/// begins and ends, their attachments' clears and queries are the draw passes' own
extern thread_local bool other_work_since_barrier;
inline void note_work() { work_epoch++; }
inline void note_other_work() { work_epoch++, other_work_since_barrier = true; }
/// (vk_gprof.cpp, RX_VK_PASS_TIMING=3: diag) A command recorded outside every named span of the GPU profile is timed as a
/// span of its own, "glue: <command>", from its recording to the end of the statement: what the profile's spans leave out
/// (the time between them) by what was recorded there. Nothing when the level is lower: one load of a static
bool gprof_glue_on();
struct GprofGlue {
    VkCommandBuffer cmd;
    const char* label;
    bool on = false;
    GprofGlue(VkCommandBuffer c, const char* l);
    ~GprofGlue();
    GprofGlue(const GprofGlue&) = delete;
    GprofGlue& operator=(const GprofGlue&) = delete;
};
} // namespace mkwvk
#define MKWVK_CMD0_(a, ...) a
#define MKWVK_CMD0(...) MKWVK_CMD0_(__VA_ARGS__, 0)
#define MKWVK_GLUE(name, ...) ::mkwvk::GprofGlue(MKWVK_CMD0(__VA_ARGS__), name)

#define vkCmdPipelineBarrier2(...) (::mkwvk::note_work(), MKWVK_GLUE("vkCmdPipelineBarrier2", __VA_ARGS__), ::vkx::vkCmdPipelineBarrier2(__VA_ARGS__))
#define vkCmdBeginRendering(...) (::mkwvk::note_work(), MKWVK_GLUE("vkCmdBeginRendering", __VA_ARGS__), ::vkx::vkCmdBeginRendering(__VA_ARGS__))
#define vkCmdEndRendering(...) (::mkwvk::note_work(), MKWVK_GLUE("vkCmdEndRendering", __VA_ARGS__), ::vkx::vkCmdEndRendering(__VA_ARGS__))
#define vkCmdDraw(...) (::mkwvk::note_work(), ::vkx::vkCmdDraw(__VA_ARGS__))
#define vkCmdDrawIndexed(...) (::mkwvk::note_work(), ::vkx::vkCmdDrawIndexed(__VA_ARGS__))
#define vkCmdDrawIndirect(...) (::mkwvk::note_work(), ::vkx::vkCmdDrawIndirect(__VA_ARGS__))
#define vkCmdDrawIndexedIndirect(...) (::mkwvk::note_work(), ::vkx::vkCmdDrawIndexedIndirect(__VA_ARGS__))
#define vkCmdDrawIndirectCount(...) (::mkwvk::note_work(), ::vkx::vkCmdDrawIndirectCount(__VA_ARGS__))
#define vkCmdDrawIndexedIndirectCount(...) (::mkwvk::note_work(), ::vkx::vkCmdDrawIndexedIndirectCount(__VA_ARGS__))
#define vkCmdDrawMeshTasksEXT(...) (::mkwvk::note_work(), ::vkx::vkCmdDrawMeshTasksEXT(__VA_ARGS__))
#define vkCmdDrawMeshTasksIndirectEXT(...) (::mkwvk::note_work(), ::vkx::vkCmdDrawMeshTasksIndirectEXT(__VA_ARGS__))
#define vkCmdDrawMeshTasksIndirectCountEXT(...) (::mkwvk::note_work(), ::vkx::vkCmdDrawMeshTasksIndirectCountEXT(__VA_ARGS__))
#define vkCmdDispatch(...) (::mkwvk::note_other_work(), MKWVK_GLUE("vkCmdDispatch", __VA_ARGS__), ::vkx::vkCmdDispatch(__VA_ARGS__))
#define vkCmdDispatchIndirect(...) (::mkwvk::note_other_work(), MKWVK_GLUE("vkCmdDispatchIndirect", __VA_ARGS__), ::vkx::vkCmdDispatchIndirect(__VA_ARGS__))
#define vkCmdCopyBuffer(...) (::mkwvk::note_other_work(), MKWVK_GLUE("vkCmdCopyBuffer", __VA_ARGS__), ::vkx::vkCmdCopyBuffer(__VA_ARGS__))
#define vkCmdCopyBufferToImage(...) (::mkwvk::note_other_work(), MKWVK_GLUE("vkCmdCopyBufferToImage", __VA_ARGS__), ::vkx::vkCmdCopyBufferToImage(__VA_ARGS__))
#define vkCmdCopyImageToBuffer(...) (::mkwvk::note_other_work(), MKWVK_GLUE("vkCmdCopyImageToBuffer", __VA_ARGS__), ::vkx::vkCmdCopyImageToBuffer(__VA_ARGS__))
#define vkCmdCopyImage(...) (::mkwvk::note_other_work(), MKWVK_GLUE("vkCmdCopyImage", __VA_ARGS__), ::vkx::vkCmdCopyImage(__VA_ARGS__))
#define vkCmdBlitImage(...) (::mkwvk::note_other_work(), MKWVK_GLUE("vkCmdBlitImage", __VA_ARGS__), ::vkx::vkCmdBlitImage(__VA_ARGS__))
#define vkCmdResolveImage(...) (::mkwvk::note_other_work(), MKWVK_GLUE("vkCmdResolveImage", __VA_ARGS__), ::vkx::vkCmdResolveImage(__VA_ARGS__))
#define vkCmdClearColorImage(...) (::mkwvk::note_other_work(), MKWVK_GLUE("vkCmdClearColorImage", __VA_ARGS__), ::vkx::vkCmdClearColorImage(__VA_ARGS__))
#define vkCmdClearDepthStencilImage(...) (::mkwvk::note_other_work(), MKWVK_GLUE("vkCmdClearDepthStencilImage", __VA_ARGS__), ::vkx::vkCmdClearDepthStencilImage(__VA_ARGS__))
#define vkCmdClearAttachments(...) (::mkwvk::note_work(), MKWVK_GLUE("vkCmdClearAttachments", __VA_ARGS__), ::vkx::vkCmdClearAttachments(__VA_ARGS__))
#define vkCmdFillBuffer(...) (::mkwvk::note_other_work(), MKWVK_GLUE("vkCmdFillBuffer", __VA_ARGS__), ::vkx::vkCmdFillBuffer(__VA_ARGS__))
#define vkCmdUpdateBuffer(...) (::mkwvk::note_other_work(), MKWVK_GLUE("vkCmdUpdateBuffer", __VA_ARGS__), ::vkx::vkCmdUpdateBuffer(__VA_ARGS__))
#define vkCmdBeginQuery(...) (::mkwvk::note_work(), ::vkx::vkCmdBeginQuery(__VA_ARGS__))
#define vkCmdEndQuery(...) (::mkwvk::note_work(), ::vkx::vkCmdEndQuery(__VA_ARGS__))
#define vkCmdCopyQueryPoolResults(...) (::mkwvk::note_other_work(), MKWVK_GLUE("vkCmdCopyQueryPoolResults", __VA_ARGS__), ::vkx::vkCmdCopyQueryPoolResults(__VA_ARGS__))
#define vkCmdResetQueryPool(...) (MKWVK_GLUE("vkCmdResetQueryPool", __VA_ARGS__), ::vkx::vkCmdResetQueryPool(__VA_ARGS__))
#define vkCmdWriteBufferMarkerAMD(...) (MKWVK_GLUE("vkCmdWriteBufferMarkerAMD", __VA_ARGS__), ::vkx::vkCmdWriteBufferMarkerAMD(__VA_ARGS__))

// the waits for the GPU, counted (gpu_wait_stats.h)

// (diag, RX_VK_CALL_COUNT=1) The replay's Vulkan calls counted by kind (vk_replay.cpp logs them a frame and a draw): which calls a
// draw still makes once the repeats are skipped, the per-call cost being the driver's (about twice NVIDIA's on AMD's)
namespace mkwvk {
enum CallKind : int { CK_BindPipeline, CK_PushDescriptorSetKHR, CK_PushConstants, CK_BindDescriptorSets, CK_BindVertexBuffers2, CK_BindIndexBuffer, CK_SetViewportWithCount, CK_SetScissorWithCount, CK_SetViewport, CK_SetScissor, CK_SetBlendConstants, CK_SetStencilReference, CK_SetStencilCompareMask, CK_SetStencilWriteMask, CK_SetDepthBias, CK_SetDepthBiasEnable, CK_SetLineWidth, CK_SetDepthBoundsTestEnable, CK_SetCullMode, CK_SetFrontFace, CK_SetPrimitiveTopology, CK_SetPrimitiveRestartEnable, CK_SetDepthTestEnable, CK_SetDepthWriteEnable, CK_SetDepthCompareOp, CK_SetStencilTestEnable, CK_SetStencilOp, CK_SetRasterizerDiscardEnable, CK_SetDepthClampEnableEXT, CK_SetPolygonModeEXT, CK_SetColorBlendEnableEXT, CK_SetColorBlendEquationEXT, CK_SetColorWriteMaskEXT, CK_SetAlphaToCoverageEnableEXT, CK_SetCheckpointNV, kCallKinds };
extern const char* const call_kind_names[kCallKinds];
bool call_count_on();
extern std::atomic<uint64_t> call_counts[kCallKinds];
inline void call_count(int k) {
    if (call_count_on()) call_counts[k].fetch_add(1, std::memory_order_relaxed);
}
} // namespace mkwvk
#define vkCmdBindPipeline(...) (::mkwvk::call_count(::mkwvk::CK_BindPipeline), ::vkx::vkCmdBindPipeline(__VA_ARGS__))
#define vkCmdPushDescriptorSetKHR(...) (::mkwvk::call_count(::mkwvk::CK_PushDescriptorSetKHR), ::vkx::vkCmdPushDescriptorSetKHR(__VA_ARGS__))
#define vkCmdPushConstants(...) (::mkwvk::call_count(::mkwvk::CK_PushConstants), ::vkx::vkCmdPushConstants(__VA_ARGS__))
#define vkCmdBindDescriptorSets(...) (::mkwvk::call_count(::mkwvk::CK_BindDescriptorSets), ::vkx::vkCmdBindDescriptorSets(__VA_ARGS__))
#define vkCmdBindVertexBuffers2(...) (::mkwvk::call_count(::mkwvk::CK_BindVertexBuffers2), ::vkx::vkCmdBindVertexBuffers2(__VA_ARGS__))
#define vkCmdBindIndexBuffer(...) (::mkwvk::call_count(::mkwvk::CK_BindIndexBuffer), ::vkx::vkCmdBindIndexBuffer(__VA_ARGS__))
#define vkCmdSetViewportWithCount(...) (::mkwvk::call_count(::mkwvk::CK_SetViewportWithCount), ::vkx::vkCmdSetViewportWithCount(__VA_ARGS__))
#define vkCmdSetScissorWithCount(...) (::mkwvk::call_count(::mkwvk::CK_SetScissorWithCount), ::vkx::vkCmdSetScissorWithCount(__VA_ARGS__))
#define vkCmdSetViewport(...) (::mkwvk::call_count(::mkwvk::CK_SetViewport), ::vkx::vkCmdSetViewport(__VA_ARGS__))
#define vkCmdSetScissor(...) (::mkwvk::call_count(::mkwvk::CK_SetScissor), ::vkx::vkCmdSetScissor(__VA_ARGS__))
#define vkCmdSetBlendConstants(...) (::mkwvk::call_count(::mkwvk::CK_SetBlendConstants), ::vkx::vkCmdSetBlendConstants(__VA_ARGS__))
#define vkCmdSetStencilReference(...) (::mkwvk::call_count(::mkwvk::CK_SetStencilReference), ::vkx::vkCmdSetStencilReference(__VA_ARGS__))
#define vkCmdSetStencilCompareMask(...) (::mkwvk::call_count(::mkwvk::CK_SetStencilCompareMask), ::vkx::vkCmdSetStencilCompareMask(__VA_ARGS__))
#define vkCmdSetStencilWriteMask(...) (::mkwvk::call_count(::mkwvk::CK_SetStencilWriteMask), ::vkx::vkCmdSetStencilWriteMask(__VA_ARGS__))
#define vkCmdSetDepthBias(...) (::mkwvk::call_count(::mkwvk::CK_SetDepthBias), ::vkx::vkCmdSetDepthBias(__VA_ARGS__))
#define vkCmdSetDepthBiasEnable(...) (::mkwvk::call_count(::mkwvk::CK_SetDepthBiasEnable), ::vkx::vkCmdSetDepthBiasEnable(__VA_ARGS__))
#define vkCmdSetLineWidth(...) (::mkwvk::call_count(::mkwvk::CK_SetLineWidth), ::vkx::vkCmdSetLineWidth(__VA_ARGS__))
#define vkCmdSetDepthBoundsTestEnable(...) (::mkwvk::call_count(::mkwvk::CK_SetDepthBoundsTestEnable), ::vkx::vkCmdSetDepthBoundsTestEnable(__VA_ARGS__))
#define vkCmdSetCullMode(...) (::mkwvk::call_count(::mkwvk::CK_SetCullMode), ::vkx::vkCmdSetCullMode(__VA_ARGS__))
#define vkCmdSetFrontFace(...) (::mkwvk::call_count(::mkwvk::CK_SetFrontFace), ::vkx::vkCmdSetFrontFace(__VA_ARGS__))
#define vkCmdSetPrimitiveTopology(...) (::mkwvk::call_count(::mkwvk::CK_SetPrimitiveTopology), ::vkx::vkCmdSetPrimitiveTopology(__VA_ARGS__))
#define vkCmdSetPrimitiveRestartEnable(...) (::mkwvk::call_count(::mkwvk::CK_SetPrimitiveRestartEnable), ::vkx::vkCmdSetPrimitiveRestartEnable(__VA_ARGS__))
#define vkCmdSetDepthTestEnable(...) (::mkwvk::call_count(::mkwvk::CK_SetDepthTestEnable), ::vkx::vkCmdSetDepthTestEnable(__VA_ARGS__))
#define vkCmdSetDepthWriteEnable(...) (::mkwvk::call_count(::mkwvk::CK_SetDepthWriteEnable), ::vkx::vkCmdSetDepthWriteEnable(__VA_ARGS__))
#define vkCmdSetDepthCompareOp(...) (::mkwvk::call_count(::mkwvk::CK_SetDepthCompareOp), ::vkx::vkCmdSetDepthCompareOp(__VA_ARGS__))
#define vkCmdSetStencilTestEnable(...) (::mkwvk::call_count(::mkwvk::CK_SetStencilTestEnable), ::vkx::vkCmdSetStencilTestEnable(__VA_ARGS__))
#define vkCmdSetStencilOp(...) (::mkwvk::call_count(::mkwvk::CK_SetStencilOp), ::vkx::vkCmdSetStencilOp(__VA_ARGS__))
#define vkCmdSetRasterizerDiscardEnable(...) (::mkwvk::call_count(::mkwvk::CK_SetRasterizerDiscardEnable), ::vkx::vkCmdSetRasterizerDiscardEnable(__VA_ARGS__))
#define vkCmdSetDepthClampEnableEXT(...) (::mkwvk::call_count(::mkwvk::CK_SetDepthClampEnableEXT), ::vkx::vkCmdSetDepthClampEnableEXT(__VA_ARGS__))
#define vkCmdSetPolygonModeEXT(...) (::mkwvk::call_count(::mkwvk::CK_SetPolygonModeEXT), ::vkx::vkCmdSetPolygonModeEXT(__VA_ARGS__))
#define vkCmdSetColorBlendEnableEXT(...) (::mkwvk::call_count(::mkwvk::CK_SetColorBlendEnableEXT), ::vkx::vkCmdSetColorBlendEnableEXT(__VA_ARGS__))
#define vkCmdSetColorBlendEquationEXT(...) (::mkwvk::call_count(::mkwvk::CK_SetColorBlendEquationEXT), ::vkx::vkCmdSetColorBlendEquationEXT(__VA_ARGS__))
#define vkCmdSetColorWriteMaskEXT(...) (::mkwvk::call_count(::mkwvk::CK_SetColorWriteMaskEXT), ::vkx::vkCmdSetColorWriteMaskEXT(__VA_ARGS__))
#define vkCmdSetAlphaToCoverageEnableEXT(...) (::mkwvk::call_count(::mkwvk::CK_SetAlphaToCoverageEnableEXT), ::vkx::vkCmdSetAlphaToCoverageEnableEXT(__VA_ARGS__))
#define vkCmdSetCheckpointNV(...) (::mkwvk::call_count(::mkwvk::CK_SetCheckpointNV), MKWVK_GLUE("vkCmdSetCheckpointNV", __VA_ARGS__), ::vkx::vkCmdSetCheckpointNV(__VA_ARGS__))

#define vkQueueWaitIdle(...) (::mkwvk::gpu_wait_stats::idle(::vkx::vkQueueWaitIdle, __VA_ARGS__))
#define vkDeviceWaitIdle(...) (::mkwvk::gpu_wait_stats::idle(::vkx::vkDeviceWaitIdle, __VA_ARGS__))
#define vkWaitForFences(...) (::mkwvk::gpu_wait_stats::fences(::vkx::vkWaitForFences, __VA_ARGS__))
#define vkWaitSemaphores(...) (::mkwvk::gpu_wait_stats::timeline(::vkx::vkWaitSemaphores, __VA_ARGS__))
#define vkGetQueryPoolResults(...) (::mkwvk::gpu_wait_stats::queries(::vkx::vkGetQueryPoolResults, VK_QUERY_RESULT_WAIT_BIT, __VA_ARGS__))
