// SegBind's gathers (gpu/vk/vk_draw.cpp), cut out of the source by tests/test_seg_gathers.py and compiled with a made-up device, a
// command recorder and SegMem's interface stubbed over an injected segmented domain (span_segments::pieces, the real planner
// header). No Vulkan device, no game. The cuts: the recording resources and the arena (RecordingRes, seg_arena_take, seg_gather,
// draw_begin_recording's reset and give-back), the build's gather list (SegBuild, seg_copy_regions, seg_lost), the size helpers
// (indirect_bytes .. index_extent, vertex_gather_bytes), the bound-state caches and bind_index, and from draw(): the mesh-args
// rewrite, the pre-pass gathers, the vertex streams and the indirect/indexed binds; from dispatch(): end_pass to its descriptors'
// clock (the grid gather) and the indirect grid's binding. build_descriptors is a stand-in that leaves what SegBind's build leaves
// for the pre-pass point (a uniform buffer across a cut queued for a gather, or a refusal).
//
//     seg_gathers_test cases     every SegBind gather check, JSON lines for seg-gathers.json
//     seg_gathers_test dump      the common path (no domain): every command the cut code records, for comparison with B2's cut
#define VK_NO_PROTOTYPES
#include <vulkan/vulkan_core.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cinttypes>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <exception>
#include <map>
#include <set>
#include <span>
#include <string>
#include <unordered_map>
#include <vector>

#include "span_segments.h"
#include "count_draws.h"   // (CountDraws: record_bytes, as the cut indirect binds name it)
#include "drawid_direct.h"   // (DrawIdDirect: the direct draws' records, as the cut binds name them)
#include "fan_indirect.h"   // (FanIndirect: the way, as the cut pre-pass and indirect binds name it)
#include "perf_lines.h"    // (PerfInstr: the cut pass ends say their reason, perf_lines::why; a no-op with RX_VK_PERF_LINES off)

#define FINE_SCOPE(...) ((void)0)
#define FINE_N(...) ((void)0)
#define TLS_OBJECT(name, ...)                       \
    inline __VA_ARGS__& name() {                    \
        static thread_local __VA_ARGS__ value{};    \
        return value;                               \
    }

namespace mkwvk {
using VmaAllocation = void*;
constexpr int kNvnStages = 8;
enum { NVN_DRAW_PRIMITIVE_QUADS = 7 };
@BUFFERREF@;
@SPANPIECE@;
@SPANREF@;
@SPANLAYOUT@;
@SEGARENAREF@;
@DRAWARGS@;

struct Device {
    VkDevice device = VK_NULL_HANDLE;
    VkPhysicalDeviceProperties props{};
    VkPhysicalDeviceVulkan12Features vk12{};
    bool index_uint8 = true, null_descriptor = false, index8_size = false;
} dev;
struct Program { uint64_t key = 0x5E6A000000000001ull; bool fallback = false; };
struct VBuf { uint64_t address = 0, size = 0; };
struct VStream { uint32_t stride = 0; };
struct NvnState { VBuf vbuf[16]; VStream vstream[16]; };

// ---- logs, switches ----
std::vector<std::string> logs;
enum LogLevel : int { log_error, log_warn, log_info, log_debug, log_trace };
void logv(const char* fmt, va_list ap) {
    char line[1024];
    vsnprintf(line, sizeof line, fmt, ap);
    logs.push_back(line);
}
void logf(const char* fmt, ...) { va_list ap; va_start(ap, fmt); logv(fmt, ap); va_end(ap); }
void logf_at(LogLevel, const char* fmt, ...) { va_list ap; va_start(ap, fmt); logv(fmt, ap); va_end(ap); }
bool env_on(const char* name) { const char* v = getenv(name); return v && *v && strcmp(v, "0") != 0; }
bool logged(const char* part) {
    for (const std::string& l : logs) if (l.find(part) != std::string::npos) return true;
    return false;
}

// ---- the command recorder ----
struct Cmd { std::string op; VkBuffer a = VK_NULL_HANDLE, b = VK_NULL_HANDLE; uint64_t x = 0, y = 0, z = 0, w = 0; };
std::vector<Cmd> cmds;
bool pass_open = false;
int copies_in_pass = 0;
const VkCommandBuffer CMD = (VkCommandBuffer)(uintptr_t)0xC0DE;
void end_pass(VkCommandBuffer) {
    if (pass_open) cmds.push_back({"end_pass"});
    pass_open = false;
}
void begin_pass(VkCommandBuffer) { pass_open = true, cmds.push_back({"begin_pass"}); }
std::vector<std::string> barrier_whys;
void full_barrier(VkCommandBuffer, const char* why = "barrier (other)") {
    barrier_whys.push_back(why);
    cmds.push_back({std::string("barrier:") + why});
}
void vkCmdCopyBuffer(VkCommandBuffer, VkBuffer src, VkBuffer dst, uint32_t n, const VkBufferCopy* r) {
    if (pass_open) copies_in_pass++;
    for (uint32_t i = 0; i < n; i++) cmds.push_back({"copy", src, dst, r[i].srcOffset, r[i].dstOffset, r[i].size, n});
}
VkBuffer zero_buffer = (VkBuffer)(uintptr_t)0x2E80;
VmaAllocation zero_alloc = nullptr;
void vkCmdBindVertexBuffers2(VkCommandBuffer, uint32_t, uint32_t n, const VkBuffer* b, const VkDeviceSize* o, const VkDeviceSize* z,
                             const VkDeviceSize* s) {
    for (uint32_t i = 0; i < n; i++)
        if (b[i] != zero_buffer) cmds.push_back({"vb", b[i], VK_NULL_HANDLE, i, o[i], z[i], s[i]});
}
void vkCmdBindIndexBuffer(VkCommandBuffer, VkBuffer b, VkDeviceSize o, VkIndexType t) { cmds.push_back({"ib", b, VK_NULL_HANDLE, o, (uint64_t)t}); }
void vkCmdBindIndexBuffer2KHR(VkCommandBuffer, VkBuffer b, VkDeviceSize o, VkDeviceSize z, VkIndexType t) {
    cmds.push_back({"ib2", b, VK_NULL_HANDLE, o, (uint64_t)t, z});
}
void vkCmdDraw(VkCommandBuffer, uint32_t n, uint32_t i, uint32_t f, uint32_t) { cmds.push_back({"draw", VK_NULL_HANDLE, VK_NULL_HANDLE, n, i, f}); }
void vkCmdDrawIndexed(VkCommandBuffer, uint32_t n, uint32_t i, uint32_t, int32_t, uint32_t) { cmds.push_back({"draw_indexed", VK_NULL_HANDLE, VK_NULL_HANDLE, n, i}); }
void vkCmdDrawIndirect(VkCommandBuffer, VkBuffer b, VkDeviceSize o, uint32_t n, uint32_t s) { cmds.push_back({"draw_indirect", b, VK_NULL_HANDLE, o, n, s}); }
void vkCmdDrawIndexedIndirect(VkCommandBuffer, VkBuffer b, VkDeviceSize o, uint32_t n, uint32_t s) { cmds.push_back({"draw_indexed_indirect", b, VK_NULL_HANDLE, o, n, s}); }
void vkCmdDrawIndirectCount(VkCommandBuffer, VkBuffer b, VkDeviceSize o, VkBuffer c, VkDeviceSize co, uint32_t n, uint32_t s) {
    cmds.push_back({"draw_indirect_count", b, c, o, co, n, s});
}
void vkCmdDrawIndexedIndirectCount(VkCommandBuffer, VkBuffer b, VkDeviceSize o, VkBuffer c, VkDeviceSize co, uint32_t n, uint32_t s) {
    cmds.push_back({"draw_indexed_indirect_count", b, c, o, co, n, s});
}

// ---- guest memory: the domain the planner cut (pool past it), and a pool outside any domain ----
struct Domain { uint64_t lo, hi; std::vector<uint64_t> cuts; uint64_t pool_end; };
std::vector<Domain> domains;
constexpr uint64_t Q = 0x300000000ull, QSIZE = 4ull << 20;   // (a pool outside every domain: one memory)
const VkBuffer QBUF = (VkBuffer)(uintptr_t)0x9000;
std::set<std::pair<int, int>> not_imported;
bool span_any = false;
uint64_t bind_stamp = 41;
int span_pieces_calls = 0, span_layout_calls = 0, span_bind_calls = 0;
VkBuffer seg_buffer(int d, int s) { return (VkBuffer)(uintptr_t)(0x5E60 + 0x100 * d + s); }
const Domain* domain_of(uint64_t lo, uint64_t hi, int* index) {
    for (size_t i = 0; i < domains.size(); i++)
        if (lo >= domains[i].lo && hi <= domains[i].hi) return *index = (int)i, &domains[i];
    return nullptr;
}
int segment_of(const Domain& d, uint64_t a) { return (int)(std::upper_bound(d.cuts.begin(), d.cuts.end(), a) - d.cuts.begin()); }
uint64_t segment_lo(const Domain& d, int s) { return s ? d.cuts[s - 1] : d.lo; }
BufferRef gpu_buffer_bind(uint64_t gpu, uint64_t size, bool) {
    if (!size) return {};
    if (gpu >= Q && gpu + size <= Q + QSIZE) return {QBUF, gpu - Q, size, 0};
    int di;
    const Domain* d = domain_of(gpu, gpu + size, &di);
    if (!d) return {};
    const int s = segment_of(*d, gpu), e = segment_of(*d, gpu + size - 1);
    if (s != e || not_imported.count({di, s})) return {};   // (vk_memory.cpp seg_straddles: refused)
    return {seg_buffer(di, s), gpu - segment_lo(*d, s), size, 0};
}
SpanRef gpu_span_bind(uint64_t gpu, uint64_t size, bool written) {
    span_bind_calls++;
    SpanRef r;
    r.guest = gpu, r.size = size;
    int di;
    const Domain* d = domain_of(gpu, gpu + size, &di);
    if (!d) {
        if (const BufferRef b = gpu_buffer_bind(gpu, size, written)) r.push({b.buffer, b.offset, size, b.address, gpu});
        return r;
    }
    bool ok = true;
    span_segments::pieces(d->lo, d->hi, std::span<const uint64_t>(d->cuts), gpu, gpu + size, [&](const span_segments::Piece& p) {
        const int s = segment_of(*d, p.lo);
        if (not_imported.count({di, s})) ok = false;
        r.push({seg_buffer(di, s), p.lo - segment_lo(*d, s), p.hi - p.lo, 0, p.lo});
    });
    if (!ok) r.clear();
    return r;
}
uint32_t gpu_span_pieces(uint64_t gpu, uint64_t size) {
    span_pieces_calls++;
    int di;
    const Domain* d = domain_of(gpu, gpu + size, &di);
    if (!d) return 1;
    const auto a = std::upper_bound(d->cuts.begin(), d->cuts.end(), gpu);
    const auto b = std::lower_bound(a, d->cuts.end(), gpu + size);
    return 1 + (uint32_t)(b - a);
}
bool gpu_span_layout(uint64_t gpu, uint64_t size, SpanLayout* out) {
    span_layout_calls++;
    int di;
    const Domain* d = domain_of(gpu, gpu + size, &di);
    if (!d) return false;
    out->lo = d->lo, out->hi = d->hi, out->cut_gen = 1, out->bind_stamp = bind_stamp, out->cuts = d->cuts;
    return true;
}
bool gpu_span_any() { return span_any; }
uint64_t gpu_bind_stamp() { return bind_stamp; }
uint64_t gpu_pool_end(uint64_t gpu) {
    if (gpu >= Q && gpu < Q + QSIZE) return Q + QSIZE;
    for (const Domain& d : domains)
        if (gpu >= d.lo && gpu < d.pool_end) return d.pool_end;
    return 0;
}

// ---- device buffers (the arena's), descriptor pools and the rest draw_begin_recording touches ----
std::vector<std::pair<VkBuffer, uint64_t>> device_buffers;   // (made: handle, size)
int device_buffers_destroyed = 0;
bool device_buffers_fail = false;
bool create_device_buffer(uint64_t size, VkBufferUsageFlags usage, VkBuffer& buffer, VmaAllocation& alloc, bool = false) {
    if (device_buffers_fail) return false;
    if (!(usage & VK_BUFFER_USAGE_TRANSFER_DST_BIT) || !(usage & VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT)) return false;
    buffer = (VkBuffer)(uintptr_t)(0xA4E000 + device_buffers.size()), alloc = (VmaAllocation)(uintptr_t)(0xA110C + device_buffers.size());
    device_buffers.push_back({buffer, size});
    return true;
}
void destroy_buffer(VkBuffer, VmaAllocation) { device_buffers_destroyed++; }
bool is_arena(VkBuffer b) { return (uintptr_t)b >= 0xA4E000 && (uintptr_t)b < 0xA4F000; }
VkDeviceAddress vkGetBufferDeviceAddress(VkDevice, const VkBufferDeviceAddressInfo* i) { return 0xDA0000000000ull + ((uint64_t)(uintptr_t)i->buffer << 24); }
bool create_buffer(uint64_t, VkBufferUsageFlags, bool, VkBuffer&, VmaAllocation&, void**, bool = false) { return false; }
VkResult vkResetDescriptorPool(VkDevice, VkDescriptorPool, VkDescriptorPoolResetFlags) { return VK_SUCCESS; }
void vkDestroyDescriptorPool(VkDevice, VkDescriptorPool, const VkAllocationCallbacks*) {}
struct ParLock { explicit ParLock(bool = true) {} };
namespace rec {   // (vk_recorder.h's RX_VK_RECORDER_OWN mark in draw_begin_recording, main's #162: a scope, as the real one)
struct OwnSlot { OwnSlot() {} ~OwnSlot() {} };
}   // namespace rec

@RECORDING_RES@;
std::deque<RecordingRes> res;
thread_local RecordingRes* cur = nullptr;
VkDescriptorPool make_pool() { return (VkDescriptorPool)(uintptr_t)0x9001; }
uint8_t stream_bytes[1 << 20];
const uint64_t kStream = 1 << 20;
std::atomic<uint64_t> stream_peak{0}, stream_extra{0}, stream_grown{0};
bool stream_insert(RecordingRes& r, size_t index, uint64_t bytes) {
    r.streams.insert(r.streams.begin() + (ptrdiff_t)index, RecordingRes::Stream{(VkBuffer)(uintptr_t)0x57EA, nullptr, stream_bytes, bytes});
    return true;
}
thread_local VkCommandBuffer rec_cmd = VK_NULL_HANDLE;
thread_local uint64_t rec_value = 0, targets_serial = 0;
struct Pass { int draws = 0; };
Pass& pass() { static thread_local Pass p; return p; }
bool work_since_barrier = false, last_dyn_valid = false, last_desc_valid = false;
// (Widen8: draw()'s 8-bit binds ask widen8_range where to bind 16-bit indices; nowhere here, as on every driver but MoltenVK: the 8-bit
// bind as before)
struct {
    VkBool32 restart = VK_FALSE;
} last_dyn;
struct W8Bind {
    VkBuffer buffer = VK_NULL_HANDLE;
    uint64_t offset = 0;
    explicit operator bool() const { return buffer != VK_NULL_HANDLE; }
};
W8Bind widen8_range(VkCommandBuffer, const DrawArgs&, const BufferRef&, bool) { return {}; }
VkPipeline last_pipeline = VK_NULL_HANDLE;
void descriptors_disturbed() {}
void mesh_batch_recording_begun(RecordingRes&) {}   // (MeshBatch: the slot's secondary command buffers back to their pool)
std::unordered_map<int, int>& handle_hits() { static thread_local std::unordered_map<int, int> h; return h; }
struct BankCache { uint64_t at = 0; };
std::array<std::array<BankCache, kNvnStages>, 2>& bank_cache() { static thread_local std::array<std::array<BankCache, kNvnStages>, 2> b; return b; }
void make_dummies() {}
void null_storage_make() {}
void make_stand_ins() {}

namespace {
@ARENA@
}

@VERTEX_STATE@

@BEGIN@

// ---- the mesh-args ring and the converted mesh records (vk_draw.cpp; L2's convert never runs here) ----
constexpr uint32_t kMeshArgs = 1u << 18;
VkBuffer mesh_args_buffer = (VkBuffer)(uintptr_t)0x3E5A;
uint32_t mesh_words_store[64];
uint32_t* mesh_args_words = mesh_words_store;
bool mesh_args_ready() { return true; }
uint32_t mesh_args_next = 1;
uint32_t mesh_args_take(uint32_t n) { const uint32_t at = mesh_args_next; mesh_args_next += n; return at; }
thread_local VkBuffer mesh_conv_buf = VK_NULL_HANDLE;

@SIZES@

@SEG_BUILD@

@VERTEX_REUSE@

@BIND_INDEX@

@FALLBACKS@

// ---- the operations: draw() and dispatch() as far as the gathers go, around the source's own lines ----
#define SKIP_HERE()          \
    do {                     \
        skipped++;           \
        return false;        \
    } while (0)
#define SKIP_DISPATCH(key, why) SKIP_HERE()   // (dispatch()'s skips name their program and reason: RX_VK_SKIP_LOG, not here)
int skipped = 0;
int64_t st_draws = 0;
struct OccGuard { void issue() {} };
#define census_restart(...) ((void)0)   // (ModeCensus's restart count, log-only: not what the gathers bind)
bool mesh_rewrite_on = false;
struct BuildPlan { bool lost = false; uint64_t uniform_gpu = 0, uniform_n = 0; } build_plan;
uint64_t ubo_align() { return std::max<uint64_t>(dev.props.limits.minUniformBufferOffsetAlignment, 16); }
/// What SegBind's build_descriptors leaves for the operation (uniform_range's straddle branch, a refused piece array): the stand-in
void build_descriptors(const NvnState&, const Program& p) {
    seg_build().reset();
    if (build_plan.uniform_n && gpu_span_any() && !gpu_buffer_bind(build_plan.uniform_gpu, build_plan.uniform_n, false)) {
        const SpanRef sp = gpu_span_bind(build_plan.uniform_gpu, build_plan.uniform_n, false);
        const SegArenaRef a = sp.count > 1 ? seg_arena_take(build_plan.uniform_n, ubo_align()) : SegArenaRef{};
        if (!a) {
            seg_lost("a uniform buffer across a segment's cut found no arena room", 0, build_plan.uniform_gpu, build_plan.uniform_n);
        } else {
            seg_build().pending.push_back({sp, a});
            seg_build().gathered = true;
        }
    }
    if (build_plan.lost) seg_lost("a planted refusal", p.key, 0, 0);
}
// (CountDraws, vk_draw.cpp count_rewrite: a count draw on a device without drawIndirectCount. The fixture's device has it unless a
// case says not; the stand-in records what the rewrite is given, as draw() binds it, and hands back maxDrawCount records of the arena)
bool count_rewrite_want = false;
bool count_rewrite_on() { return count_rewrite_want; }
bool count_rewrite(VkCommandBuffer, const DrawArgs& d, const BufferRef& args, const BufferRef& cnt, VkPrimitiveTopology, BufferRef& out) {
    cmds.push_back({"count_rewrite", args.buffer, cnt.buffer, args.offset, cnt.offset, (uint64_t)std::max(d.max, 1)});
    const SegArenaRef a = seg_arena_take((uint64_t)std::max(d.max, 1) * count_draws::record_bytes(d.indexed), 16);
    if (!a) return false;
    out = BufferRef{a.buffer, a.offset, a.size, a.address};
    return true;
}
// (DrawIdDirect, vk_draw.cpp drawid_indirect: on MoltenVK a direct draw of a program that reads the draw index is drawn as one
// indirect record from the stream. The fixture's device is not MoltenVK: the cut binds make the direct call from the record's words)
bool drawid_indirect(VkCommandBuffer, const Program&, VkPrimitiveTopology, const drawid_direct::Record&) { return false; }
// (IndirectQuads, vk_draw.cpp quad_rewrite: an indirect quad draw's records rewritten on the GPU; the stand-in records what it is
// given, as draw() binds it: the records, the index extent and its bytes, the count, and hands back maxDrawCount records of the arena)
struct QuadDraw {
    BufferRef records;
    VkBuffer index = VK_NULL_HANDLE;
    VkIndexType type = VK_INDEX_TYPE_UINT32;
};
bool quad_rewrite(VkCommandBuffer, const NvnState&, const Program&, const DrawArgs& d, const BufferRef& args, const BufferRef& cnt,
                  const BufferRef& ib, QuadDraw& out) {
    cmds.push_back({"quad_rewrite", args.buffer, ib.buffer, args.offset, ib.offset, ib.size, (uint64_t)(uintptr_t)cnt.buffer});
    cmds.push_back({"quad_count", cnt.buffer, VK_NULL_HANDLE, cnt.offset});
    const SegArenaRef a = seg_arena_take((uint64_t)std::max(d.max, 1) * 20, 16);
    if (!a) return false;
    out.records = BufferRef{a.buffer, a.offset, a.size, a.address};
    return true;
}
// (ProvokingFirst, vk_draw.cpp provoking_list/provoking_room/provoking_write: on a device without provokingVertexLast a direct triangle
// draw depending on the provoking vertex is drawn as a triangle list written into the room taken for it in the stream. The fixture's
// device has it: no draw is one)
struct ProvokingList { bool made = false; };
struct ProvokingRoom {
    VkBuffer buffer = VK_NULL_HANDLE;
    uint64_t at = 0;
    uint8_t* mapped = nullptr;
    explicit operator bool() const { return buffer != VK_NULL_HANDLE; }
};
uint32_t provoking_write(const NvnState&, const DrawArgs&, VkPrimitiveTopology, const ProvokingList&, const ProvokingRoom&) { std::abort(); }
// (FanIndirect, vk_draw.cpp fan_indirect_way, fan_indirect_split: on MoltenVK an indirect fan of more than one record is drawn a call a
// record. The fixture's device is not MoltenVK and its draws are triangle lists: the way is the driver's, and nothing is split)
fan_indirect::Way fan_indirect_way(const Program&, VkPrimitiveTopology, const DrawArgs&) { return fan_indirect::Way::Driver; }
void fan_indirect_split(VkCommandBuffer, bool, const BufferRef&, uint32_t, int) { std::abort(); }
bool fixture_draw(NvnState& s, const DrawArgs& d, Program& p, bool same_desc) {
    VkCommandBuffer cmd = CMD;
    Pass& ps = pass();
    if (!same_desc) {   // (draw(): the build, and a lost build left out)
        build_descriptors(s, p);
        if (seg_build().lost) SKIP_HERE();
    }
    pass_open = true;   // (the targets' pass, open from the draw before)
    BufferRef mesh_args{};
    uint32_t mesh_args_at = 0;
    const bool mesh_rewrite = mesh_rewrite_on;
    const VkPrimitiveTopology topo = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;   // (CountDraws: what count_rewrite is told)
    const ProvokingList pv{};     // (ProvokingFirst: no list here, above)
    const ProvokingRoom room{};   // (nor room for one)
    const VkPrimitiveTopology game_topo = topo;
    @MESH_REWRITE@
    @PREPASS@
    begin_pass(cmd);
    if (d.mesh) {   // (the mesh draw itself, not cut: what it reads its records from)
        cmds.push_back({"mesh_args", mesh_args.buffer, VK_NULL_HANDLE, mesh_args.offset, mesh_args.size});
        st_draws++, ps.draws++;
        return true;
    }
    @VERTEX@
    const VkIndexType itype = d.itype == 0 ? VK_INDEX_TYPE_UINT8_EXT : d.itype == 1 ? VK_INDEX_TYPE_UINT16 : VK_INDEX_TYPE_UINT32;
    OccGuard occ;
    @BINDS@
    st_draws++, ps.draws++;
    return true;
}
thread_local bool grid_patch_want = false;
thread_local uint64_t grid_patch_at = UINT64_MAX;
bool fixture_dispatch(NvnState& s, Program& p, uint64_t indirect) {
    VkCommandBuffer cmd = CMD;
    pass_open = true;
    @DISPATCH@
    if (indirect) {
        @DISPATCH_ARGS@
        cmds.push_back({"dispatch_indirect", args.buffer, VK_NULL_HANDLE, args.offset});
    } else {
        cmds.push_back({"dispatch"});
    }
    return true;
}
}  // namespace mkwvk

using namespace mkwvk;
int failures = 0, checks = 0;
void check(bool ok, const std::string& label) {
    checks++;
    if (!ok) failures++, std::printf("FAIL %s\n", label.c_str());
}
constexpr uint64_t K = 1024, D = 0x200000000ull;
std::string name_of(VkBuffer b) {
    for (int s = 0; s < 4; s++)
        if (b == seg_buffer(0, s)) return "seg" + std::to_string(s);
    if (b == QBUF) return "pool";
    if (b == zero_buffer) return "zero";
    if (b == mesh_args_buffer) return "mesh_args";
    if (is_arena(b)) return "arena" + std::to_string((uintptr_t)b - 0xA4E000);
    return b ? "other" : "null";
}
int segment_index(VkBuffer b) {
    for (int s = 0; s < 4; s++)
        if (b == seg_buffer(0, s)) return s;
    return -1;
}
uint64_t recording_value = 0;
void reset_world() {
    domains = {{D, D + 256 * K, {D + 64 * K, D + 128 * K, D + 192 * K}, D + 1024 * K}};
    not_imported.clear();
    span_any = true, device_buffers_fail = false, mesh_rewrite_on = false, build_plan = {};
}
void fresh(int slot = 0) {   // (a recording begins: the slot's arena from its start)
    draw_begin_recording(slot, CMD, ++recording_value);
    cmds.clear(), logs.clear(), barrier_whys.clear(), copies_in_pass = 0, skipped = 0, pass_open = false;
}
std::vector<Cmd> of(const char* op) {
    std::vector<Cmd> out;
    for (const Cmd& c : cmds) if (c.op == op) out.push_back(c);
    return out;
}
struct Piece { int segment; uint64_t offset, size; };
std::vector<Piece> arena_pieces(VkBuffer arena, uint64_t at, uint64_t bytes) {   // (the copies landing in [at, at + bytes) of arena)
    std::vector<Piece> out;
    uint64_t next = at;
    for (const Cmd& c : cmds)
        if (c.op == "copy" && c.b == arena && c.y >= at && c.y < at + bytes) {
            if (c.y != next) out.push_back({-99, c.y, c.z});   // (a hole or an overlap: never a match)
            out.push_back({segment_index(c.a), c.x, c.z}), next = c.y + c.z;
        }
    if (next != at + bytes) out.push_back({-98, next, 0});
    return out;
}
bool pieces_are(const std::vector<Piece>& got, std::vector<Piece> want) {
    if (got.size() != want.size()) return false;
    for (size_t i = 0; i < got.size(); i++)
        if (got[i].segment != want[i].segment || got[i].offset != want[i].offset || got[i].size != want[i].size) return false;
    return true;
}
/// The gathers recorded outside any pass: end_pass (when one was open), the barrier before, the copies into the arena, the barrier
/// after, then the reader (begin_pass for a draw, the dispatch for a dispatch); no copy into the arena anywhere else
bool ordered(const char* reader) {
    int first = -1, last = -1;
    for (int i = 0; i < (int)cmds.size(); i++)
        if (cmds[i].op == "copy" && is_arena(cmds[i].b)) last = i, first = first < 0 ? i : first;
    if (first < 1 || copies_in_pass) return false;
    for (int i = first; i <= last; i++)
        if (cmds[i].op != "copy" || !is_arena(cmds[i].b)) return false;
    if (cmds[first - 1].op != "barrier:barrier (before segment gathers)") return false;
    if (first >= 2 && cmds[first - 2].op != "end_pass") return false;
    if (last + 2 >= (int)cmds.size() || cmds[last + 1].op != "barrier:barrier (after segment gathers)") return false;
    return cmds[last + 2].op == reader;
}
bool no_arena_kept() {   // (never in kept_vb, vertex_set or last_ib)
    for (const KeptVertex& k : kept_vb) if (is_arena(k.ref.buffer)) return false;
    if (vertex_set.on) {
        for (int i = 0; i < 16; i++) if (vertex_set.addr[i] && !vertex_set.size[i]) return false;
    }
    return !(last_ib.on && is_arena((VkBuffer)(uintptr_t)last_ib.buffer));
}
std::string piece_json(const std::vector<Piece>& ps) {
    std::string out = "[";
    for (size_t i = 0; i < ps.size(); i++) {
        const uint64_t lo = ps[i].segment > 0 ? domains[0].cuts[ps[i].segment - 1] - D : 0;
        char row[160];
        snprintf(row, sizeof row, "%s{\"segment\":%d,\"offset\":%" PRIu64 ",\"size\":%" PRIu64 ",\"guest\":%" PRIu64 "}", i ? "," : "",
                 ps[i].segment, ps[i].offset, ps[i].size, lo + ps[i].offset);
        out += row;
    }
    return out + "]";
}
void json_gather(const char* name, const char* kind, uint64_t guest, uint64_t bytes, uint64_t align, VkBuffer arena, uint64_t at,
                 const std::string& draw) {
    std::printf("JSON {\"case\":\"%s\",\"kind\":\"%s\",\"guest\":%" PRIu64 ",\"bytes\":%" PRIu64 ",\"align\":%" PRIu64
                ",\"in_place\":false,\"arena\":{\"buffer\":\"%s\",\"offset\":%" PRIu64 ",\"size\":%" PRIu64 "},\"pieces\":%s,\"draw\":{%s}}\n",
                name, kind, guest - D, bytes, align, name_of(arena).c_str(), at, bytes,
                piece_json(arena_pieces(arena, at, bytes)).c_str(), draw.c_str());
}
const Cmd* find(const char* op) {
    for (const Cmd& c : cmds) if (c.op == op) return &c;
    return nullptr;
}
const Cmd* vb_at(uint64_t slot) {
    const Cmd* out = nullptr;
    for (const Cmd& c : cmds) if (c.op == "vb" && c.x == slot) out = &c;
    return out;
}

void cases() {
    dev.props.limits.minUniformBufferOffsetAlignment = 256;
    dev.vk12.bufferDeviceAddress = VK_TRUE;
    reset_world();
    Program prog;
    char draw[256];

    // ---- 1. a vertex stream across the 64 KiB cut: [60K, 68K), gathered whole into the arena, bound there ----
    fresh();
    NvnState s{};
    s.vbuf[0] = {D + 60 * K, 8 * K}, s.vstream[0].stride = 32;
    DrawArgs d{};
    d.count = 256;
    check(fixture_draw(s, d, prog, false), "vertex_sized: drawn");
    const Cmd* v = vb_at(0);
    check(v && is_arena(v->a) && v->y % 16 == 0 && v->z == 8 * K && v->w == 32, "vertex_sized: stream 0 bound in the arena (16-aligned, 8 KiB, stride 32)");
    check(v && pieces_are(arena_pieces(v->a, v->y, 8 * K), {{0, 60 * K, 4 * K}, {1, 0, 4 * K}}), "vertex_sized: pieces [60K,64K) of segment 0, [64K,68K) of segment 1");
    check(ordered("begin_pass"), "vertex_sized: end_pass, barrier, copies, barrier, begin_pass");
    check(find("draw") && find("draw")->x == 256, "vertex_sized: the draw");
    check(!vertex_set.on && no_arena_kept(), "vertex_sized: the gathered stream kept nowhere (vertex_set off, kept_vb clean)");
    if (v) snprintf(draw, sizeof draw, "\"stream\":0,\"size\":%u,\"vertex_stride\":32,\"count\":256", 8 * 1024), json_gather("vertex_sized", "vertex", D + 60 * K, 8 * K, 16, v->a, v->y, draw);
    const uint64_t first_at = v ? v->y : 0;
    cmds.clear(), barrier_whys.clear();
    check(fixture_draw(s, d, prog, true), "vertex_sized again: drawn (descriptors reused)");
    v = vb_at(0);
    check(v && is_arena(v->a) && v->y != first_at && of("copy").size() == 2, "vertex_sized again: gathered again, never the earlier arena bytes");

    // ---- 2. a stream bound whole (size 0) from 60K: to its pool's end, clipped to the domain (196 KiB) ----
    fresh();
    s = NvnState{};
    s.vbuf[1] = {D + 60 * K, 0}, s.vstream[1].stride = 16;
    check(fixture_draw(s, d, prog, false), "vertex_whole: drawn");
    v = vb_at(1);
    check(v && is_arena(v->a) && v->z == 196 * K && v->w == 16, "vertex_whole: bound in the arena, 196 KiB (pool end clipped to the domain)");
    check(v && pieces_are(arena_pieces(v->a, v->y, 196 * K), {{0, 60 * K, 4 * K}, {1, 0, 64 * K}, {2, 0, 64 * K}, {3, 0, 64 * K}}),
          "vertex_whole: four pieces to the domain's end");
    check(ordered("begin_pass") && no_arena_kept(), "vertex_whole: ordered, kept nowhere");
    if (v) snprintf(draw, sizeof draw, "\"stream\":1,\"size\":0,\"vertex_stride\":16,\"count\":256,\"pool_end\":%u", 1024 * 1024), json_gather("vertex_whole", "vertex", D + 60 * K, 196 * K, 16, v->a, v->y, draw);

    // ---- 3. streams inside one segment each (a sized one, a whole one ending in the last): no gather, no pass break ----
    fresh();
    s = NvnState{};
    s.vbuf[0] = {D + 4 * K, 4 * K}, s.vstream[0].stride = 16;
    s.vbuf[1] = {D + 200 * K, 0}, s.vstream[1].stride = 8;
    check(fixture_draw(s, d, prog, false), "vertex_inside: drawn");
    check(of("copy").empty() && barrier_whys.empty() && !find("end_pass"), "vertex_inside: no gather, no barrier, no pass break");
    v = vb_at(0);
    const Cmd* v1 = vb_at(1);
    check(v && v->a == seg_buffer(0, 0) && v->y == 4 * K && v1 && v1->a == seg_buffer(0, 3) && v1->y == 8 * K && v1->z == VK_WHOLE_SIZE,
          "vertex_inside: bound in their segments as before");
    check(vertex_set.on, "vertex_inside: the stream set kept as before");

    // ---- 4. direct indices across the 128 KiB cut: count x unit, gathered, bound at an aligned arena offset ----
    fresh();
    d = DrawArgs{};
    d.indexed = true, d.itype = 2, d.count = 1024, d.ibuf = D + 126 * K;
    check(fixture_draw(s, d, prog, false), "index_direct: drawn");
    const Cmd* ib = find("ib");
    check(ib && is_arena(ib->a) && ib->x % 4 == 0 && ib->y == VK_INDEX_TYPE_UINT32, "index_direct: bound in the arena, 4-aligned, uint32");
    check(ib && pieces_are(arena_pieces(ib->a, ib->x, 4096), {{1, 62 * K, 2 * K}, {2, 0, 2 * K}}), "index_direct: 1024 x 4 bytes in two pieces");
    check(find("draw_indexed") && find("draw_indexed")->x == 1024 && ordered("begin_pass"), "index_direct: ordered, drawn");
    check(!last_ib.on && no_arena_kept(), "index_direct: the gathered indices never kept as the bound index buffer");
    if (ib) json_gather("index_direct", "index", D + 126 * K, 4096, 4, ib->a, ib->x, "\"itype\":2,\"count\":1024,\"first\":0");

    // ---- 5. 16-bit indices across a cut after an odd take: aligned to the unit ----
    fresh();
    (void)seg_arena_take(3, 1);
    d = DrawArgs{};
    d.indexed = true, d.itype = 1, d.count = 3, d.ibuf = D + 128 * K - 2;
    check(fixture_draw(s, d, prog, false), "index_u16: drawn");
    ib = find("ib");
    check(ib && is_arena(ib->a) && ib->x % 2 == 0 && ib->x >= 3 && ib->y == VK_INDEX_TYPE_UINT16, "index_u16: 2-aligned after a 3-byte take");
    check(ib && pieces_are(arena_pieces(ib->a, ib->x, 6), {{1, 64 * K - 2, 2}, {2, 0, 4}}), "index_u16: 3 x 2 bytes in two pieces");

    // ---- 6. an indexed indirect draw: its index extent (O9) from 190K to the domain's end; records inside one segment ----
    fresh();
    d = DrawArgs{};
    d.indexed = true, d.itype = 2, d.ibuf = D + 190 * K, d.indirect = D + 100 * K, d.max = 4, d.stride = 20;
    check(fixture_draw(s, d, prog, false), "index_indirect_extent: drawn");
    ib = find("ib");
    check(ib && is_arena(ib->a) && ib->x % 4 == 0, "index_indirect_extent: bound in the arena");
    check(ib && pieces_are(arena_pieces(ib->a, ib->x, 66 * K), {{2, 62 * K, 2 * K}, {3, 0, 64 * K}}), "index_indirect_extent: [190K, 256K): 66 KiB");
    const Cmd* di = find("draw_indexed_indirect");
    check(di && di->a == seg_buffer(0, 1) && di->x == 36 * K && di->y == 4 && di->z == 20, "index_indirect_extent: records read in place");
    check(ordered("begin_pass") && !last_ib.on && no_arena_kept(), "index_indirect_extent: ordered, kept nowhere");
    if (ib) json_gather("index_indirect_extent", "index_extent", D + 190 * K, 66 * K, 4, ib->a, ib->x, "\"itype\":2,\"max\":4,\"stride\":20,\"records\":102400");

    // ---- 7. indexed records across the 128 KiB cut (record 1 straddles): max x stride gathered; the count word in place ----
    fresh();
    d = DrawArgs{};
    d.indexed = true, d.itype = 2, d.ibuf = D + 200 * K, d.indirect = D + 128 * K - 28, d.max = 4, d.stride = 20, d.count_addr = D + 192 * K - 4;
    check(fixture_draw(s, d, prog, false), "draw_indexed_args: drawn");
    di = find("draw_indexed_indirect_count");
    check(di && is_arena(di->a) && di->x % 4 == 0 && di->z == 4 && di->w == 20, "draw_indexed_args: records in the arena, 4-aligned");
    check(di && pieces_are(arena_pieces(di->a, di->x, 80), {{1, 64 * K - 28, 28}, {2, 0, 52}}), "draw_indexed_args: 4 x 20 bytes in two pieces");
    check(di && di->b == seg_buffer(0, 2) && di->y == 64 * K - 4, "draw_indexed_args: the count word read in place, never gathered");
    ib = find("ib");
    check(ib && ib->a == seg_buffer(0, 3) && ib->x == 8 * K, "draw_indexed_args: an index extent inside the last segment bound in place");
    check(ordered("begin_pass"), "draw_indexed_args: ordered");
    if (di) json_gather("draw_indexed_args", "draw_indexed_args", D + 128 * K - 28, 80, 4, di->a, di->x, "\"max\":4,\"stride\":20,\"count_word\":196604,\"ibuf\":204800,\"itype\":2");

    // ---- 8. plain records across the cut; a count word at a segment's start, in place ----
    fresh();
    d = DrawArgs{};
    d.indirect = D + 128 * K - 24, d.max = 4, d.stride = 16, d.count_addr = D + 192 * K;
    check(fixture_draw(s, d, prog, false), "draw_args: drawn");
    di = find("draw_indirect_count");
    check(di && is_arena(di->a) && di->x % 4 == 0 && di->z == 4 && di->w == 16, "draw_args: records in the arena");
    check(di && pieces_are(arena_pieces(di->a, di->x, 64), {{1, 64 * K - 24, 24}, {2, 0, 40}}), "draw_args: 4 x 16 bytes in two pieces");
    check(di && di->b == seg_buffer(0, 3) && di->y == 0, "draw_args: the count word read in place");
    bool count_copied = false;
    for (const Cmd& c : cmds)
        if (c.op == "copy" && ((c.a == seg_buffer(0, 3) && c.x < 4) || (c.a == seg_buffer(0, 2) && c.x + c.z > 64 * K - 4))) count_copied = true;
    check(!count_copied, "count words: never gathered");
    if (di) json_gather("draw_args", "draw_args", D + 128 * K - 24, 64, 4, di->a, di->x, "\"max\":4,\"stride\":16,\"count_word\":196608");
    std::printf("JSON {\"case\":\"count_words\",\"kind\":\"count\",\"guest\":%u,\"bytes\":4,\"align\":4,\"in_place\":true,\"pieces\":"
                "[{\"segment\":2,\"offset\":65532,\"size\":4,\"guest\":%u}],\"draw\":{\"also\":{\"guest\":%u,\"segment\":3,\"offset\":0}}}\n",
                192 * 1024 - 4, 192 * 1024 - 4, 192 * 1024);

    // ---- 8b. (CountDraws) the same on a device without drawIndirectCount: the rewrite reads the gathered records and the count in
    // place, after the gathers' barrier and before the pass; the draw reads its own records from the arena, plain ----
    fresh();
    count_rewrite_want = true;
    check(fixture_draw(s, d, prog, false), "count_rewrite: drawn");
    count_rewrite_want = false;
    const Cmd* cr = find("count_rewrite");
    check(cr && is_arena(cr->a) && cr->b == seg_buffer(0, 3) && cr->y == 0 && cr->z == 4,
          "count_rewrite: given the gathered records and the count word in place");
    check(ordered("count_rewrite") && !find("draw_indirect_count"), "count_rewrite: after the gathers, the driver's count draw never recorded");
    di = find("draw_indirect");
    check(cr && di && is_arena(di->a) && di->x >= cr->x + 64 && di->y == 4 && di->z == 16,
          "count_rewrite: the draw reads the rewritten records (4 of 16 bytes), not the gathered ones");
    int at_rewrite = -1, at_begin = -1;
    for (int i = 0; i < (int)cmds.size(); i++) {
        if (cmds[i].op == "count_rewrite") at_rewrite = i;
        if (cmds[i].op == "begin_pass" && at_begin < 0) at_begin = i;
    }
    check(at_rewrite >= 0 && at_begin > at_rewrite, "count_rewrite: before the pass begins");

    // ---- 8c. (IndirectQuads) an indexed indirect quad draw: its records across the 128 KiB cut and its index extent across the 192 KiB
    // cut gathered, its count word in place; the rewrite given the gathered copies, right after the gathers' barrier, before the pass ----
    fresh();
    DrawArgs dq{};   // (case 9 goes on from case 8's draw)
    dq.prim = NVN_DRAW_PRIMITIVE_QUADS, dq.indexed = true, dq.itype = 2, dq.ibuf = D + 190 * K, dq.indirect = D + 128 * K - 28, dq.max = 4;
    dq.stride = 20, dq.count_addr = D + 192 * K - 4;
    check(fixture_draw(s, dq, prog, false), "quad_rewrite: drawn");
    const Cmd* qr = find("quad_rewrite");
    check(qr && is_arena(qr->a) && pieces_are(arena_pieces(qr->a, qr->x, 80), {{1, 64 * K - 28, 28}, {2, 0, 52}}),
          "quad_rewrite: given the gathered records, 4 x 20 bytes in two pieces");
    check(qr && is_arena(qr->b) && qr->z == 66 * K && pieces_are(arena_pieces(qr->b, qr->y, 66 * K), {{2, 62 * K, 2 * K}, {3, 0, 64 * K}}),
          "quad_rewrite: given the gathered index extent, [190K, 256K)");
    const Cmd* qc = find("quad_count");
    check(qc && qc->a == seg_buffer(0, 2) && qc->x == 64 * K - 4, "quad_rewrite: the count word read in place, never gathered");
    check(ordered("quad_rewrite"), "quad_rewrite: right after the gathers and their barrier");
    int at_quad = -1, at_quad_begin = -1;
    for (int i = 0; i < (int)cmds.size(); i++) {
        if (cmds[i].op == "quad_rewrite") at_quad = i;
        if (cmds[i].op == "begin_pass" && at_quad_begin < 0) at_quad_begin = i;
    }
    check(at_quad >= 0 && at_quad_begin > at_quad, "quad_rewrite: before the pass begins");

    // ---- 9. a count word across a cut (unaligned): never gathered, the draw left out, loudly ----
    fresh();
    d.count_addr = D + 192 * K - 2;
    check(!fixture_draw(s, d, prog, false) && skipped == 1, "count_straddle: left out");
    check(logged("an indirect draw count across a segment's cut (never gathered)") && !find("draw_indirect_count"), "count_straddle: logged, nothing drawn");

    // ---- 10. a native mesh draw's records across the cut: max x max(stride, 12) gathered, read from the arena ----
    fresh();
    d = DrawArgs{};
    d.mesh = true, d.indirect = D + 128 * K - 12, d.max = 4, d.stride = 12;
    check(fixture_draw(s, d, prog, false), "mesh_args: drawn");
    const Cmd* m = find("mesh_args");
    check(m && is_arena(m->a) && m->x % 4 == 0 && m->y == 48, "mesh_args: records read from the arena");
    check(m && pieces_are(arena_pieces(m->a, m->x, 48), {{1, 64 * K - 12, 12}, {2, 0, 36}}), "mesh_args: 4 x 12 bytes in two pieces");
    check(ordered("begin_pass"), "mesh_args: ordered");
    if (m) json_gather("mesh_args", "mesh_args", D + 128 * K - 12, 48, 4, m->a, m->x, "\"max\":4,\"stride\":12");

    // ---- 11. the mesh-args rewrite over records across the cut: each 4-byte word copied from the piece holding it ----
    fresh();
    mesh_rewrite_on = true;
    d.indirect = D + 128 * K - 20, d.stride = 16;
    const uint32_t ring_at = mesh_args_next;
    check(fixture_draw(s, d, prog, false), "mesh_rewrite: drawn");
    std::vector<Cmd> from1, from2;
    for (const Cmd& c : cmds)
        if (c.op == "copy" && c.b == mesh_args_buffer) (c.a == seg_buffer(0, 1) ? from1 : from2).push_back(c);
    auto region = [&](const std::vector<Cmd>& v, size_t i, uint64_t src, uint64_t dst) { return i < v.size() && v[i].x == src && v[i].y == dst && v[i].z == 4; };
    const uint64_t r0 = (uint64_t)ring_at * 16;
    check(from1.size() == 3 && from1[0].w == 3 && region(from1, 0, 64 * K - 20, r0) && region(from1, 1, 64 * K - 16, r0 + 12) && region(from1, 2, 64 * K - 4, r0 + 16),
          "mesh_rewrite: words of records 0 and 1 in segment 1, one copy");
    check(from2.size() == 5 && from2[0].w == 5 && region(from2, 0, 0, r0 + 28) && region(from2, 1, 12, r0 + 32) && region(from2, 2, 16, r0 + 44) &&
          region(from2, 3, 28, r0 + 48) && region(from2, 4, 32, r0 + 60), "mesh_rewrite: the rest in segment 2, one copy");
    m = find("mesh_args");
    check(m && m->a == mesh_args_buffer && !copies_in_pass, "mesh_rewrite: the draw reads the rewritten ring, no native gather");
    mesh_rewrite_on = false;
    std::printf("JSON {\"case\":\"mesh_rewrite\",\"kind\":\"mesh_rewrite\",\"guest\":%u,\"bytes\":64,\"align\":4,\"in_place\":true,"
                "\"pieces\":[{\"segment\":1,\"offset\":65516,\"size\":20,\"guest\":131052},{\"segment\":2,\"offset\":0,\"size\":44,\"guest\":131072}],"
                "\"draw\":{\"max\":4,\"stride\":16,\"words\":[[0,0],[0,1],[1,0],[1,1],[2,0],[2,1],[3,0],[3,1]]}}\n", 128 * 1024 - 20);

    // ---- 12. a uniform buffer across the 64 KiB cut, queued by the build: gathered at the pre-pass point, 256-aligned ----
    fresh();
    s = NvnState{};
    s.vbuf[0] = {D + 4 * K, 4 * K}, s.vstream[0].stride = 16;
    d = DrawArgs{};
    d.count = 3;
    build_plan.uniform_gpu = D + 56 * K, build_plan.uniform_n = 16 * K;
    (void)seg_arena_take(5, 1);
    check(fixture_draw(s, d, prog, false), "uniform_16k: drawn");
    const std::vector<Cmd> ucopies = of("copy");
    check(ucopies.size() == 2 && is_arena(ucopies[0].b) && ucopies[0].y % 256 == 0, "uniform_16k: two copies, 256-aligned arena offset");
    check(!ucopies.empty() && pieces_are(arena_pieces(ucopies[0].b, ucopies[0].y, 16 * K), {{0, 56 * K, 8 * K}, {1, 0, 8 * K}}), "uniform_16k: [56K,72K) in two pieces");
    check(ordered("begin_pass"), "uniform_16k: ordered");
    if (!ucopies.empty()) json_gather("uniform_16k", "uniform", D + 56 * K, 16 * K, 256, ucopies[0].b, ucopies[0].y, "\"min_uniform_alignment\":256");
    build_plan = {};

    // ---- 13. an indirect dispatch's grid across the 64 KiB cut, with a uniform gather queued by its build ----
    fresh();
    build_plan.uniform_gpu = D + 56 * K, build_plan.uniform_n = 16 * K;
    check(fixture_dispatch(s, prog, D + 64 * K - 8), "dispatch_args: dispatched");
    const Cmd* g = find("dispatch_indirect");
    check(g && is_arena(g->a) && g->x % 4 == 0, "dispatch_args: the grid read from the arena, 4-aligned");
    check(g && pieces_are(arena_pieces(g->a, g->x, 12), {{0, 64 * K - 8, 8}, {1, 0, 4}}), "dispatch_args: 12 bytes in two pieces");
    const std::vector<Cmd> dcopies = of("copy");
    check(dcopies.size() == 4 && dcopies[0].a == seg_buffer(0, 0) && dcopies[0].z == 8 * K && dcopies[2].z == 8, "dispatch_args: the uniform's pieces, then the grid's");
    check(ordered("dispatch_indirect"), "dispatch_args: end_pass, barrier, copies, barrier, the dispatch");
    if (g) json_gather("dispatch_args", "dispatch_args", D + 64 * K - 8, 12, 4, g->a, g->x, "\"words\":3");
    build_plan = {};
    fresh();
    check(fixture_dispatch(s, prog, D + 4 * K), "dispatch inside: dispatched");
    g = find("dispatch_indirect");
    check(g && g->a == seg_buffer(0, 0) && g->x == 4 * K && of("copy").empty() && barrier_whys.empty(), "dispatch inside: in place, no gather");
    not_imported = {{0, 1}};
    fresh();
    check(!fixture_dispatch(s, prog, D + 64 * K - 8) && logged("an indirect dispatch's grid across a segment's cut not gathered"),
          "dispatch_args: a piece not imported: left out, logged");
    not_imported.clear();

    // ---- 14. the arena: made at the first take (4 MiB), grown on demand, reset at the slot's reuse, given back, aligned ----
#if HAVE_ARENA
    fresh(3);
    const size_t made0 = device_buffers.size();
    const SegArenaRef a0 = seg_arena_take(64, 256);
    check(a0 && device_buffers.size() == made0 + 1 && device_buffers.back().second == 4ull << 20 && a0.offset == 0, "arena: the first take makes 4 MiB");
    check(a0.address == 0xDA0000000000ull + ((uint64_t)(uintptr_t)a0.buffer << 24),
          "arena: the device address of the buffer plus offset");
    const SegArenaRef a1 = seg_arena_take(3, 1), a2 = seg_arena_take(4, 4), a3 = seg_arena_take(1, 1), a4 = seg_arena_take(16, 256);
    check(a1.offset == 64 && a2.offset == 68 && a3.offset == 72 && a4.offset == 256, "arena: every take aligned as asked");
    const SegArenaRef big = seg_arena_take(5ull << 20, 16);
    check(big && device_buffers.size() == made0 + 2 && device_buffers.back().second == 8ull << 20 && big.offset == 0 && big.buffer != a0.buffer,
          "arena: grown on demand (twice the last, at least the size asked)");
    check(logged("an arena buffer of 8 MB made"), "arena: growth logged");
    fresh(3);
    const SegArenaRef again = seg_arena_take(64, 256);
    check(again.buffer == a0.buffer && again.offset == 0 && res[3].arenas.size() == 2, "arena: reset at the slot's reuse, the grown buffer kept");
    const int destroyed = device_buffers_destroyed;
    for (int i = 0; i < 121; i++) fresh(3), (void)seg_arena_take(64, 16);
    check(res[3].arenas.size() == 1 && device_buffers_destroyed == destroyed + 1, "arena: the grown buffer given back after 120 recordings in the first");
    device_buffers_fail = true;
    fresh(4);
    s = NvnState{};
    s.vbuf[0] = {D + 60 * K, 8 * K}, s.vstream[0].stride = 32;
    d = DrawArgs{};
    d.count = 6;
    check(!fixture_draw(s, d, prog, false) && skipped == 1 && !find("draw") && of("copy").empty(), "arena full: the draw left out, nothing recorded");
    check(logged("no room for 8192 bytes in the recording's arena") && logged("a vertex stream across a segment's cut not gathered"), "arena full: logged loudly");
    check(st_seg_arena_full.load() >= 1 && st_seg_lost.load() >= 1, "arena full: counted");
    device_buffers_fail = false;
#else
    check(false, "arena: no SegBind arena in this tree (RecordingRes::arenas)");
#endif

    // ---- 15. descriptors reused after a refused build: no stale refusal or gather left behind ----
    fresh();
    s = NvnState{};
    s.vbuf[0] = {D + 60 * K, 8 * K}, s.vstream[0].stride = 32;
    d = DrawArgs{};
    d.count = 6;
    build_plan.lost = true;
    check(!fixture_draw(s, d, prog, false), "stale: the refused build's draw left out");
    build_plan = {};
    cmds.clear(), barrier_whys.clear();
    check(fixture_draw(s, d, prog, true) && find("draw") && vb_at(0) && is_arena(vb_at(0)->a), "stale: the next draw reusing the descriptors drawn and gathered");
    build_plan.uniform_gpu = D + 56 * K, build_plan.uniform_n = 16 * K;
    build_descriptors(s, prog);   // (a build whose draw went no further: its gather queued, never recorded)
    build_plan = {};
    cmds.clear(), barrier_whys.clear();
    s.vbuf[0] = {D + 4 * K, 4 * K};
    check(fixture_draw(s, d, prog, true) && of("copy").empty() && barrier_whys.empty(), "stale: an earlier build's queued gather never recorded for a reusing draw");

    // ---- 16. no domain at all: nothing asked of SegMem by the gathers ----
    span_any = false;
    span_pieces_calls = span_layout_calls = span_bind_calls = 0;
    fresh();
    s.vbuf[0] = {D + 60 * K, 8 * K};
    check(fixture_draw(s, d, prog, false) && span_pieces_calls + span_layout_calls + span_bind_calls == 0 && barrier_whys.empty(),
          "no domain: no span call, no barrier");
    span_any = true;
    std::printf("SUMMARY mode=cases checks=%d failures=%d\n", checks, failures);
}

/// The common path: the pool outside any domain and gpu_span_any() false; every command the cut code records
void dump() {
    reset_world();
    domains.clear();
    span_any = false;
    span_pieces_calls = span_layout_calls = span_bind_calls = 0;
    Program prog;
    auto show = [](const char* what) {
        for (const Cmd& c : cmds)
            std::printf("DUMP %s %s %s %s %" PRIu64 " %" PRIu64 " %" PRIu64 " %" PRIu64 "\n", what, c.op.c_str(), name_of(c.a).c_str(),
                        name_of(c.b).c_str(), c.x, c.y, c.z, c.w);
        std::printf("DUMP %s skipped=%d vertex_set=%d last_ib=%d\n", what, skipped, (int)vertex_set.on, (int)last_ib.on);
    };
    NvnState s{};
    s.vbuf[0] = {Q + 4 * K, 8 * K}, s.vstream[0].stride = 32;
    s.vbuf[1] = {Q + 64 * K, 0}, s.vstream[1].stride = 16;
    DrawArgs d{};
    d.count = 9;
    fresh(), fixture_draw(s, d, prog, false), fixture_draw(s, d, prog, true), show("plain");
    d = DrawArgs{};
    d.indexed = true, d.itype = 1, d.count = 30, d.ibuf = Q + 128 * K;
    fresh(), fixture_draw(s, d, prog, false), fixture_draw(s, d, prog, true), show("indexed");
    d = DrawArgs{};
    d.indexed = true, d.itype = 2, d.ibuf = Q + 400 * K, d.indirect = Q + 256 * K, d.max = 3, d.stride = 20, d.count_addr = Q + 300 * K;
    fresh(), fixture_draw(s, d, prog, false), show("indexed_indirect");
    d = DrawArgs{};
    d.indirect = Q + 256 * K, d.max = 2, d.stride = 0;
    fresh(), fixture_draw(s, d, prog, false), show("indirect");
    d = DrawArgs{};
    d.mesh = true, d.indirect = Q + 512 * K, d.max = 2, d.stride = 12;
    fresh(), fixture_draw(s, d, prog, false), show("mesh");
    mesh_rewrite_on = true;
    d.stride = 16;
    fresh(), fixture_draw(s, d, prog, false), show("mesh_rewrite");
    mesh_rewrite_on = false;
    fresh(), fixture_dispatch(s, prog, Q + 600 * K), fixture_dispatch(s, prog, 0), show("dispatch");
    std::printf("DUMP span_calls pieces=%d layout=%d bind=%d\n", span_pieces_calls, span_layout_calls, span_bind_calls);
}

int main(int argc, char** argv) {
    const std::string mode = argc > 1 ? argv[1] : "cases";
    if (mode == "cases") {
        cases();
        return failures ? 1 : 0;
    }
    if (mode == "dump") {
        dump();
        return 0;
    }
    std::fprintf(stderr, "usage: seg_gathers_test cases|dump\n");
    return 2;
}
