// The real conversion and fallback_record, cut from vk_draw.cpp by test_mesh_conv.py.
// Vulkan, allocation and pipeline setup are stand-ins; copies and indirect dispatches are observed.
#include <algorithm>
#include <atomic>
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <optional>
#include <vector>
#include "gpu/vk/mesh_conv.h"

using VkCommandBuffer = void*;
using VkBuffer = uint64_t;
using VkDeviceSize = uint64_t;
using VkDeviceAddress = uint64_t;
constexpr VkBuffer VK_NULL_HANDLE = 0;
constexpr int VK_STRUCTURE_TYPE_MEMORY_BARRIER_2 = 1, VK_STRUCTURE_TYPE_DEPENDENCY_INFO = 2;
constexpr int VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT = 1, VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT = 2;
constexpr int VK_PIPELINE_STAGE_2_DRAW_INDIRECT_BIT = 4, VK_ACCESS_2_MEMORY_WRITE_BIT = 1;
constexpr int VK_ACCESS_2_TRANSFER_READ_BIT = 2, VK_ACCESS_2_TRANSFER_WRITE_BIT = 4, VK_ACCESS_2_INDIRECT_COMMAND_READ_BIT = 8;
constexpr int VK_PIPELINE_BIND_POINT_COMPUTE = 1, VK_SHADER_STAGE_COMPUTE_BIT = 1;
struct VkMemoryBarrier2 { int type; int srcStageMask = 0, srcAccessMask = 0, dstStageMask = 0, dstAccessMask = 0; };
struct VkDependencyInfo { int type; int memoryBarrierCount = 0; VkMemoryBarrier2* pMemoryBarriers = nullptr; };
struct VkBufferCopy { uint64_t srcOffset, dstOffset, size; };
struct DrawArgs {
    bool mesh = true;
    uint64_t indirect = 1, count_addr = 0;
    int max = 2, stride = 8, groups[3] = {};
    uint32_t first_task = 0;
    const void* op = nullptr;
};
struct BufferRef { VkBuffer buffer = 0; uint64_t offset = 0; explicit operator bool() const { return buffer != 0; } };
struct Program { bool fallback_task = false; uint32_t fallback_task_threads = 1; uint64_t key = 0;
    struct Stage { int vk_stage; }; std::vector<Stage> stages{{VK_SHADER_STAGE_COMPUTE_BIT}};
    std::vector<int> fallback_compute{1}; std::atomic<int> compute_state{2}; };
struct FallbackBuffers { VkBuffer records = 3; uint64_t payload_address = 0, records_address = 3, records_bytes = 0;
    uint64_t area_words = 0; bool warp_counters_cleared = false; };
namespace Shader::Backend::SPIRV {
constexpr uint32_t MESH_FALLBACK_CAPACITY = 64, MESH_FALLBACK_DISPATCH_WORD = 5, MESH_FALLBACK_HEADER_WORDS = 16;
constexpr uint32_t MESH_FALLBACK_CENSUS_WORD = 8, MESH_FALLBACK_AREA_WORD = 10;
constexpr uint64_t MESH_FALLBACK_POOL_OFFSET = 100, MESH_FALLBACK_POOL_BYTES = 100, MESH_FALLBACK_POOL_HEADER_BYTES = 4;
constexpr uint64_t WARP_COUNTER_BYTES = 4;
bool MeshFallbackCounters() { return false; }
uint64_t MeshFallbackRecordsBytes() { return 128; }
}
struct { bool mesh_shader = false; } dev;
constexpr uint64_t kMeshRing = 4ull << 20;
VkBuffer mesh_ring = 2, mesh_conv_buf = 0, fallback_draw_records = 0;
uint64_t mesh_conv_off = 0, fallback_indirect_input = 0, fallback_payload_address = 0, fallback_records_address = 0;
int mesh_mode = 2;
std::atomic<bool> mesh_ring_filled{true};
std::atomic<uint64_t> mesh_ring_pos{0};
mesh_conv::Batch mesh_batch;
enum { kMcOne, kMcBatched, kMcStale, kMcFallback, kMcNoMesh, kMcCount };
std::atomic<int64_t> st_mc[kMcCount];
bool mesh_args_rewrite() { return false; }
uint32_t mesh_count_word() { return 0; }
BufferRef gpu_buffer_bind(uint64_t, uint64_t, bool) { return {1, 16}; }
bool mesh_ring_slot(uint32_t, uint64_t* off, uint64_t* start) { *off = 48; *start = 48; return true; }
void end_pass(VkCommandBuffer) {}

namespace perf_lines {
enum class PassEnd : uint8_t { Unnamed, MeshArgs, MeshFallback };
inline void why(PassEnd) {}
}

struct SpanPiece { VkBuffer buffer = VK_NULL_HANDLE; uint64_t offset = 0, size = 0; };
struct SpanRef {
    uint32_t count = 0;
    SpanPiece pieces[4];
    const SpanPiece& at(uint32_t i) const { return pieces[i]; }
};
bool gpu_span_any() { return false; }
SpanRef gpu_span_bind(uint64_t, uint64_t, bool) { return {}; }
namespace span_xfer {
template <class S, class F>
inline bool split(const S& s, uint64_t at, uint64_t n, F&& each) {
    if (!n) return false;
    uint64_t total = 0;
    for (uint32_t i = 0; i < s.count; i++) total += s.at(i).size;
    if (at > total || n > total - at) return false;
    uint64_t lo = 0, from = 0;
    for (uint32_t i = 0; i < s.count && from < n; i++) {
        const auto& q = s.at(i);
        const uint64_t hi = lo + q.size;
        const uint64_t a = at + from;
        if (a < hi) {
            const uint64_t k = (hi - a < n - from) ? hi - a : n - from;
            each(i, q, q.offset + (a - lo), from, k);
            from += k;
        }
        lo = hi;
    }
    return true;
}
}
struct SegArenaRef {
    VkBuffer buffer = VK_NULL_HANDLE; uint64_t offset = 0, size = 0; VkDeviceAddress address = 0;
    explicit operator bool() const { return buffer != VK_NULL_HANDLE; }
};
SegArenaRef seg_arena_take(uint64_t, uint64_t) { return {}; }
void seg_xfer_refused(const char*, uint64_t, uint64_t, const char*) {}
void seg_gather(VkCommandBuffer, const SpanRef&, const SegArenaRef&, uint64_t) {}
struct FallbackRotation {
    VkBuffer list = VK_NULL_HANDLE; uint64_t corners = 0; const char* kept = nullptr;
    uint64_t area = 0, records = 0;
    FallbackRotation() = default;
    explicit FallbackRotation(uint64_t area_words) : area(area_words), records(area_words) {}
};
thread_local FallbackRotation fallback_rotation;
FallbackRotation provoking_fallback(const Program&, const DrawArgs&, const FallbackBuffers& f) {
    return FallbackRotation(f.area_words);
}
thread_local FallbackBuffers* mesh_batch_slot = nullptr;
bool mesh_batch_holds(VkCommandBuffer) { return false; }
bool mesh_batch_owed = false;
enum MeshLost : int {
    kLostRecords, kLostRewrite, kLostDescriptors, kLostBuffers, kLostCompiling, kLostRefused, kLostArena, kLostConverted, kLostBind,
    kLostHeld, kMeshLostReasons
};
struct MeshTally { std::atomic<int64_t> groups_past{0}; std::atomic<int64_t> lost[kMeshLostReasons]{}; };
MeshTally mesh_tally;
void mesh_lost(MeshLost why) { mesh_tally.lost[why]++; }
uint64_t mesh_convert_bytes(const DrawArgs& d) {
    if (mesh_args_rewrite() || !d.mesh || !d.indirect) return 0;
    const uint32_t word = mesh_count_word();
    const uint32_t n = (uint32_t)std::clamp(d.max, 1, (int)mesh_conv::kMaxRecords);
    const uint32_t stride = d.stride > 0 ? (uint32_t)d.stride : 8;
    return (uint64_t)(n - 1) * stride + 4 * (word + 1);
}
uint64_t mesh_census_row(const Program&) { return 0; }
void cmd_update_buffer(VkCommandBuffer, VkBuffer, uint64_t, uint64_t, const void*) {}
void private_memory_bound(int, const Program&, bool, int = -1) {}
bool fallback_record_count(VkCommandBuffer, Program&, const DrawArgs&, FallbackBuffers&, const FallbackRotation&) { return false; }
uint32_t fallback_draw_id = 0;
uint64_t fallback_draw_offset = 0;
uint32_t fallback_draw_count = 1;
struct GprofSpan { GprofSpan(VkCommandBuffer, const char*) {} };
#define PROF_EXACT() ((void)0)
void full_barrier(VkCommandBuffer, const char* = nullptr) {}
void vkCmdPipelineBarrier2(VkCommandBuffer, const VkDependencyInfo*) {}
void vkCmdFillBuffer(VkCommandBuffer, VkBuffer, uint64_t, uint64_t, uint32_t) {}
std::vector<VkBufferCopy> copies;
VkBuffer copy_src = 0, copy_dst = 0, dispatch_buf = 0;
uint64_t dispatch_off = 0;
void vkCmdCopyBuffer(VkCommandBuffer, VkBuffer src, VkBuffer dst, uint32_t n, const VkBufferCopy* regions) {
    copy_src = src; copy_dst = dst; copies.assign(regions, regions + n);
}
void vkCmdDispatchIndirect(VkCommandBuffer, VkBuffer b, uint64_t off) { dispatch_buf = b; dispatch_off = off; }
void vkCmdDispatch(VkCommandBuffer, uint32_t, uint32_t, uint32_t) {}
void vkCmdBindPipeline(VkCommandBuffer, int, int) {}
struct { Program* prog = nullptr; } descriptors;
auto& dw() { return descriptors; }
FallbackBuffers buffers;
bool fallback_buffers_of(Program&, FallbackBuffers*& f) { f = &buffers; return true; }
bool fallback_pipelines_ready(Program&) { return true; }
uint64_t fallback_buffer_address(VkBuffer b) { return b; }
bool gprof_on() { return false; }
bool bind_descriptors(VkCommandBuffer, int, Program&) { return true; }
void push_constants(VkCommandBuffer, Program&, void*, uint32_t) {}
void fallback_warp_counters(VkCommandBuffer, const FallbackBuffers&) {}
template<class... T> void logf(const char*, T...) {}
enum LogLevel : int { log_error, log_warn, log_info, log_debug, log_trace };   // (vk_internal.h's)
template<class... T> void logf_at(int, const char*, T...) {}

#include "mesh_conv_real.inc"

int main() {
    VkCommandBuffer cmd = reinterpret_cast<VkCommandBuffer>(1);
    DrawArgs d;
    Program p;
    descriptors.prog = &p;
    assert(mesh_indirect_convert(cmd, d));
    assert(copy_src == 1 && copy_dst == mesh_ring && copies.size() == 2);
    assert(copies[0].srcOffset == 16 && copies[0].dstOffset == 48 && copies[0].size == 4);
    assert(copies[1].srcOffset == 24 && copies[1].dstOffset == 60 && copies[1].size == 4);
    assert(mesh_conv_buf == mesh_ring && mesh_conv_off == 48);
    assert(fallback_record(cmd, p, d));
    assert(dispatch_buf == mesh_ring && dispatch_off == 48);
}
