// SegBind's descriptor core (gpu/vk/vk_draw.cpp), cut out of the source by tests/test_seg_bind.py and compiled with a made-up device,
// made-up guest memory and SegMem's interface stubbed over an injected segmented domain (span_segments::pieces, the real planner
// header). No Vulkan device, no game. The cuts: the segmented variant's layout helpers and ensure_layout (with layout_pushes), the
// zero buffers (zero_buffer, null_storage, storage_absent, null_ubo), miss_binding, the uniform buffer ranges (BankCache to the end of
// uniform_range: SegBuild, seg_lost), storage_binding, the descriptor counts and build_descriptors up to its texel views, and the
// segmented variant's signature (seg_variants_on, seg_sig_of; seg_sig itself from vk_shader.cpp). Every `#if defined(__APPLE__)` of
// the cuts is compiled as FIXTURE_APPLE, so one build is the Mac's and one every other system's.
//
//     seg_bind_test cases     every SegBind check (Apple build), JSON lines for seg-bind-layout.json
//     seg_bind_test wide      the RX_VK_SSBO_WIDE=1 case alone (its switch is read once a process)
//     seg_bind_test dump      the common path (no domain): every write, layout and push range, for comparison with B2's cut
//     seg_bind_test layout    a program read from stdin, its set layout's descriptor counts (the SPIR-V cross-check)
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
#include <iostream>
#include <map>
#include <mutex>
#include <set>
#include <span>
#include <sstream>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "span_segments.h"
#include "device_policy.h"

#define FINE_SCOPE(...) ((void)0)
#define FINE_N(...) ((void)0)
#define PROF_EXACT() ((void)0)
#define TLS_OBJECT(name, ...)                       \
    inline __VA_ARGS__& name() {                    \
        static thread_local __VA_ARGS__ value{};    \
        return value;                               \
    }

namespace Shader {
using u8 = uint8_t;
using u16 = uint16_t;
using u32 = uint32_t;
@SEG_ENTRY@;
enum class ImageFormat : u32 { Typeless, R32UI };
struct ConstantBufferDescriptor { u32 index = 0, count = 1; };
struct StorageBufferDescriptor { u32 cbuf_index = 0, cbuf_offset = 0, count = 1; bool is_written = false; };
struct TextureBufferDescriptor { u32 count = 1; };
struct ImageBufferDescriptor { ImageFormat format{}; u32 count = 1; };
struct TextureDescriptor { u32 count = 1; };
struct ImageDescriptor { u32 count = 1; };
struct Info {
    static constexpr u32 MAX_CBUFS = 18;
    std::vector<ConstantBufferDescriptor> constant_buffer_descriptors;
    std::vector<StorageBufferDescriptor> storage_buffers_descriptors;
    std::vector<TextureBufferDescriptor> texture_buffer_descriptors;
    std::vector<ImageBufferDescriptor> image_buffer_descriptors;
    std::vector<TextureDescriptor> texture_descriptors;
    std::vector<ImageDescriptor> image_descriptors;
    std::array<u32, MAX_CBUFS> constant_buffer_used_sizes{};
    bool uses_global_memory = false, native_global_bounds = false, uses_render_area = false, uses_rescaling_uniform = false;
};
namespace Backend::SPIRV {
constexpr uint32_t MESH_FALLBACK_PUSH_END = 88;
}
}  // namespace Shader

namespace mkwvk {
constexpr int kNvnStages = 8;
@BUFFERREF@;
@SPANPIECE@;
@SPANREF@;
@SPANLAYOUT@;
@SEGARENAREF@;
using SpanUnusedPieceFn = SpanPiece (*)(uint64_t piece_align);
SpanUnusedPieceFn span_unused_piece = nullptr;

struct Stage {
    int nvn_stage = 5;
    VkShaderStageFlagBits vk_stage = VK_SHADER_STAGE_COMPUTE_BIT;
    Shader::Info info;
    mutable int8_t array_length = -1;   // (MvkPush's set_for_lengths reads it, where it has landed)
    std::vector<uint8_t> c1;
};
@SEGSIG@;
struct Program {
    uint64_t key = 0x5e6b1d0000000001ull, variant = 0;
    std::vector<Stage> stages;
    VkDescriptorSetLayout set_layout = VK_NULL_HANDLE;
    VkPipelineLayout layout = VK_NULL_HANDLE;
    std::vector<VkDescriptorType> binding_types;
    bool push = false;
    VkShaderStageFlags push_stages = 0;
    bool uses_render_area = false, uses_push = true, fallback = false;
    uint16_t presence_words = 0;
    std::atomic<bool> ready{true};
    mutable std::atomic<uint64_t> desc_counts{~0ull};
    SegSig seg;
};
struct Device {
    VkDevice device = VK_NULL_HANDLE;
    VkPhysicalDeviceProperties props{};
    bool push_descriptor = true, null_descriptor = false;
    uint32_t max_push_descriptors = 287;
    DevicePolicy fixes{};
    VkPhysicalDeviceVulkan12Features vk12{};
} dev;
inline uint64_t storage_binding_align() {
    return dev.props.limits.minStorageBufferOffsetAlignment > 16 ? dev.props.limits.minStorageBufferOffsetAlignment : 16;
}
struct nvn_p_bind_buf { uint64_t addr = 0, size = 0; };
struct NvnState {
    nvn_p_bind_buf ubo[kNvnStages][16]{}, ssbo[kNvnStages][16]{};
    uint64_t bind_gen = 1, tex_gen[kNvnStages]{}, ssbo_gen[kNvnStages]{};
    uint32_t grid[3]{1, 1, 1};
};

// ---- logs, switches ----
int log_lines = 0;
std::vector<std::string> logs;
enum LogLevel : int { log_error, log_warn, log_info, log_debug, log_trace };
void logv(const char* fmt, va_list ap) {
    char line[1024];
    vsnprintf(line, sizeof line, fmt, ap);
    logs.push_back(line), log_lines++;
}
void logf(const char* fmt, ...) { va_list ap; va_start(ap, fmt); logv(fmt, ap); va_end(ap); }
void logf_at(LogLevel, const char* fmt, ...) { va_list ap; va_start(ap, fmt); logv(fmt, ap); va_end(ap); }
bool env_on(const char* name) { const char* v = getenv(name); return v && *v && strcmp(v, "0") != 0; }
bool logged(const char* part) {
    for (const std::string& l : logs) if (l.find(part) != std::string::npos) return true;
    return false;
}

// ---- guest memory: the domain the planner cut, and a pool outside any domain ----
struct Domain { uint64_t lo, hi; std::vector<uint64_t> cuts; uint64_t pool_end; uint64_t cut_gen = 1; };
std::vector<Domain> domains;
constexpr uint64_t Q = 0x300000000ull, QSIZE = 4ull << 20;   // (a pool outside every domain: one memory)
const VkBuffer QBUF = (VkBuffer)(uintptr_t)0x9000;
std::set<std::pair<int, int>> not_imported;   // (domain, segment) with no live import: their binds fail
bool span_any = false;
uint64_t bind_stamp = 41;
int span_pieces_calls = 0, span_layout_calls = 0, span_bind_calls = 0, straddle_refusals = 0;
struct Mark { uint64_t gpu, size; };
std::vector<Mark> written_marks, protects, notes, stamps, binds;
VkBuffer seg_buffer(int d, int s) { return (VkBuffer)(uintptr_t)(0x5E60 + 0x100 * d + s); }
uint64_t seg_address(int d, int s) { return 0xDA0000000000ull + ((uint64_t)d << 32) + ((uint64_t)s << 24); }
const Domain* domain_of(uint64_t lo, uint64_t hi, int* index) {
    for (size_t i = 0; i < domains.size(); i++)
        if (lo >= domains[i].lo && hi <= domains[i].hi) return *index = (int)i, &domains[i];
    return nullptr;
}
int segment_of(const Domain& d, uint64_t a) { return (int)(std::upper_bound(d.cuts.begin(), d.cuts.end(), a) - d.cuts.begin()); }
uint64_t segment_lo(const Domain& d, int s) { return s ? d.cuts[s - 1] : d.lo; }
BufferRef gpu_buffer_bind(uint64_t gpu, uint64_t size, bool written) {
    binds.push_back({gpu, size});
    if (!size) return {};
    if (gpu >= Q && gpu + size <= Q + QSIZE) {
        if (written) written_marks.push_back({gpu, size});
        return {QBUF, gpu - Q, size, 0};
    }
    int di;
    const Domain* d = domain_of(gpu, gpu + size, &di);
    if (!d) return {};
    const int s = segment_of(*d, gpu), e = segment_of(*d, gpu + size - 1);
    if (s != e) return straddle_refusals++, BufferRef{};   // (vk_memory.cpp seg_straddles: refused, logged, counted)
    if (not_imported.count({di, s})) return {};
    if (written) written_marks.push_back({gpu, size});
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
        r.push({seg_buffer(di, s), p.lo - segment_lo(*d, s), p.hi - p.lo, seg_address(di, s) + (p.lo - segment_lo(*d, s)), p.lo});
    });
    if (!ok) return r.clear(), r;
    if (written)
        for (uint32_t i = 0; i < r.count; i++) written_marks.push_back({r.at(i).guest, r.at(i).size});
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
    out->lo = d->lo, out->hi = d->hi, out->cut_gen = d->cut_gen, out->bind_stamp = bind_stamp, out->cuts = d->cuts;
    return true;
}
bool gpu_span_any() { return span_any; }
uint64_t gpu_bind_stamp() { return bind_stamp; }
uint64_t gpu_pool_end(uint64_t gpu) {
    if (gpu >= Q && gpu < Q + QSIZE) return Q + QSIZE;
    for (const Domain& d : domains)
        if (gpu >= d.lo && gpu < d.hi) return d.pool_end;
    return 0;
}
void memory_protect_gpu(uint64_t guest, uint64_t size) { protects.push_back({guest, size}); }
void memory_note_gpu_write(uint64_t gpu, uint64_t size) { notes.push_back({gpu, size}); }
void memory_stamp_gpu(uint64_t guest, uint64_t size) { stamps.push_back({guest, size}); }
bool memory_read_as_submitted(uint64_t, void* dst, uint64_t n) { return memset(dst, 0, n), true; }
bool pools_mirrored() { return false; }
struct Host {
    uint64_t gpu_guest(uint64_t a) const { return a && a < (1ull << 40) ? a : 0; }
    bool gpu_read(uint64_t, void*, uint64_t) const { return false; }
} host_object, *host = &host_object;
struct ParLock { explicit ParLock(bool = true) {} };

// ---- the recording's stream and arena ----
const VkBuffer STREAM = (VkBuffer)(uintptr_t)0x57EA, ARENA = (VkBuffer)(uintptr_t)0xA4E0;
#if HAVE_FLAT_C1   // (main's #231: the c1 uploads by the stage's address, a FlatMap)
struct RecordingRes { VkBuffer stream = STREAM; uint8_t* mapped = nullptr; uint64_t used = 0, size = 1 << 20; FlatMap<uintptr_t, std::pair<VkBuffer, uint64_t>> c1_at; };
#else
struct RecordingRes { VkBuffer stream = STREAM; uint8_t* mapped = nullptr; uint64_t used = 0, size = 1 << 20; std::unordered_map<const void*, std::pair<VkBuffer, uint64_t>> c1_at; };
#endif
uint8_t stream_bytes[1 << 20];
RecordingRes rec{STREAM, stream_bytes};
RecordingRes* cur = &rec;
bool stream_full = false;
bool stream_reserve(uint64_t n, uint64_t) { return !stream_full && n < (1u << 20); }
uint64_t stream_alloc(uint64_t n, uint64_t align) {
    if (stream_full) return UINT64_MAX;
    const uint64_t at = (cur->used + align - 1) & ~(align - 1);
    cur->used = at + n;
    return at;
}
bool overlay_on = false;   // (ub_overlay: updates this submission made to the range: a stream copy with them in)
template <class F> uint64_t ub_overlay(uint64_t, uint64_t n, uint8_t*, F&& alloc) { return overlay_on ? alloc(n) : UINT64_MAX; }
uint64_t arena_used = 0, arena_room = 1 << 20;
int arena_takes = 0;
SegArenaRef seg_arena_take(uint64_t n, uint64_t align) {
    arena_takes++;
    const uint64_t at = (arena_used + align - 1) & ~(align - 1);
    if (!n || at + n > arena_room) return {};
    arena_used = at + n;
    return {ARENA, at, n, 0xA4E000000000ull + at};
}
void vkCmdCopyBuffer(VkCommandBuffer, VkBuffer, VkBuffer, uint32_t, const VkBufferCopy*) {}
void driver_bank_fill(const NvnState&, int, int, void* out, uint32_t n) { memset(out, 0, n); }
uint32_t driver_bank_word(const NvnState&, int, int, uint32_t) { return 0; }
int desc_reuse_level() { return 1; }
std::map<std::pair<uint32_t, uint32_t>, uint32_t> words;   // (the stages' constant buffer words storage descriptors are named by)
uint32_t stage_cbuf_word(const NvnState&, const Stage&, uint32_t index, uint32_t offset) {
    const auto it = words.find({index, offset});
    return it == words.end() ? 0 : it->second;
}
void name_storage(uint32_t cbuf, uint32_t off, uint64_t addr, uint32_t size) {
    words[{cbuf, off}] = (uint32_t)addr, words[{cbuf, off + 4}] = (uint32_t)(addr >> 32), words[{cbuf, off + 8}] = size;
}

// ---- what the build's diagnostics and its texel and image parts read (none of it on here) ----
std::vector<uint32_t>& desc_fp() { static std::vector<uint32_t> v; return v; }
bool desc_fp_dummy = false, desc_fp_on = false;
uint64_t desc_samp_seen = 0, desc_destroy_seen = 0;
bool desc_slotgen_on() { return false; }
uint64_t sampler_registrations_generation() { return 0; }
uint64_t texture_destroy_generation() { return 0; }
struct Texture;
std::vector<const Texture*>& draw_sampled() { static std::vector<const Texture*> v; return v; }
struct DumpWritten { Texture* tex; uint32_t level; };
std::vector<DumpWritten>& dump_written() { static std::vector<DumpWritten> v; return v; }
std::string& dump_inputs() { static std::string v; return v; }
bool slow_desc_timing() { return false; }
void slow_descriptor(std::chrono::steady_clock::time_point, const char*, uint64_t, uint64_t) {}
bool stats_prog_wanted(uint64_t) { return false; }
void stats_note_bind(uint64_t, int, uint64_t, uint64_t, bool, bool, uint32_t = 0, uint32_t = 0, uint64_t = 0, uint64_t = 0, uint64_t = 0) {}
uint64_t texture_frame_no() { return 1; }
uint64_t watch_prog() { return 0; }
void watch_note(const char*, ...) {}
bool dump_on() { return false; }
bool dump_ssbo_wanted(uint64_t) { return false; }
int dump_seq() { return 0; }

// ---- texel buffers, for the signature (TexelDesc's texel_view_pieces: a count the case gives) ----
struct nvn_tex { uint64_t gpu = 0; int format = 0; };
struct nvn_view { int format = 0; bool set_format = false; };
namespace texel_codec { struct Plan { VkFormat view = VK_FORMAT_UNDEFINED; uint32_t codec = 0, elements = 0, element_bytes = 0; bool zero = false; }; }
struct VkFormatInfo { VkFormat format; };
VkFormatInfo vk_format(int) { return {VK_FORMAT_R32_UINT}; }
int view_nvn_format(const nvn_tex* t, const nvn_view* v) { return v && v->set_format ? v->format : t->format; }
texel_codec::Plan texel_plan(VkFormat f, Shader::ImageFormat, bool) { return {f, 0, 0, 4, false}; }
uint32_t texel_pieces_given = 1;
uint32_t texel_view_pieces(const nvn_tex*, const nvn_view*, bool, const texel_codec::Plan&) { return texel_pieces_given; }
template <class D> uint32_t handle_of(const NvnState&, const Stage&, const D&, uint32_t) { return 0x42; }
bool texture_of(int, nvn_tex* t, nvn_view* v, bool* has_view) { *t = {0x400000, 1}, *v = {}, *has_view = false; return true; }

// ---- the device's layout calls ----
struct Made { VkDescriptorSetLayoutCreateFlags flags; std::vector<VkDescriptorSetLayoutBinding> bindings; uint32_t push_size = 0; };
std::vector<Made> made;
VkResult vkCreateDescriptorSetLayout(VkDevice, const VkDescriptorSetLayoutCreateInfo* ci, const VkAllocationCallbacks*, VkDescriptorSetLayout* out) {
    made.push_back({ci->flags, std::vector<VkDescriptorSetLayoutBinding>(ci->pBindings, ci->pBindings + ci->bindingCount)});
    *out = (VkDescriptorSetLayout)(uintptr_t)made.size();
    return VK_SUCCESS;
}
VkResult vkCreatePipelineLayout(VkDevice, const VkPipelineLayoutCreateInfo* ci, const VkAllocationCallbacks*, VkPipelineLayout* out) {
    made.back().push_size = ci->pushConstantRangeCount ? ci->pPushConstantRanges[0].size : 0;
    *out = (VkPipelineLayout)(uintptr_t)(0x1000 + made.size());
    return VK_SUCCESS;
}
static void VKAPI_CALL push_stub(VkCommandBuffer, VkPipelineBindPoint, VkPipelineLayout, uint32_t, uint32_t, const VkWriteDescriptorSet*) {}
PFN_vkCmdPushDescriptorSetKHR vkCmdPushDescriptorSetKHR = push_stub;
bool buffers_fail = false;
int buffers_made = 0;
bool create_buffer(uint64_t size, VkBufferUsageFlags, bool, VkBuffer& buffer, void*& alloc, void** mapped, bool = false) {
    if (buffers_fail || buffers_made >= 4) return false;
    buffer = (VkBuffer)(uintptr_t)(0xB00 + buffers_made), alloc = nullptr;
    if (mapped) *mapped = calloc(size, 1);   // (host-visible: its bytes; kept for the process)
    buffers_made++;
    return true;
}
using VmaAllocation = void*;

@SEG_SIG@

@ZERO@

@MISS@

@LAYOUT@

@UNIFORM@

@STORAGE_BINDING@

@COUNTS@

@DESC_WRITER@

@TABLE_TRACK@

@BUILD@

@SIGNATURE@

@FALLBACKS@
}  // namespace mkwvk

using namespace mkwvk;
int failures = 0, checks = 0;
void check(bool ok, const std::string& label) {
    checks++;
    if (!ok) failures++, std::printf("FAIL %s\n", label.c_str());
}
// ---- the injected domains: SegProbe's geometry, [D, D + 256 KiB) cut at 64, 128 and 192 KiB; and a big one for the bare, wide and
// shrink cases, [E, E + 8 MiB) cut at 4 MiB ----
constexpr uint64_t K = 1024, D = 0x200000000ull, E = 0x280000000ull;
void reset_world() {
    domains = {{D, D + 256 * K, {D + 64 * K, D + 128 * K, D + 192 * K}, D + 256 * K}, {E, E + 8 * K * K, {E + 4 * K * K}, E + 8 * K * K}};
    not_imported.clear(), words.clear();
    span_pieces_calls = span_layout_calls = span_bind_calls = straddle_refusals = 0;
    written_marks.clear(), protects.clear(), notes.clear(), stamps.clear(), binds.clear(), logs.clear();
    arena_used = 0, arena_room = 1 << 20, arena_takes = 0, overlay_on = false, stream_full = false, rec.used = 0;
    span_any = true, texel_pieces_given = 1;
}
Stage storage_stage(std::vector<Shader::StorageBufferDescriptor> sb, std::vector<Shader::ConstantBufferDescriptor> cb = {}) {
    Stage st;
    st.info.storage_buffers_descriptors = std::move(sb);
    st.info.constant_buffer_descriptors = std::move(cb);
    return st;
}
SegSig sig(std::vector<SegSig::Entry> e) { return seg_sig(std::move(e)); }
using Kind = Shader::SegEntry::Kind;
VkBuffer null_storage_handle() {
#if HAVE_NULL_STORAGE && FIXTURE_APPLE
    return null_storage;
#else
    return VK_NULL_HANDLE;
#endif
}
void make_zero_buffers() {   // (as draw_begin_recording's first: zero_buffer, and on Apple null_storage with span_unused_piece)
    zero_buffer = (VkBuffer)(uintptr_t)0x2E80;
#if HAVE_NULL_STORAGE && FIXTURE_APPLE
    if (!null_storage) null_storage_make();
#endif
}
std::string seg_name(VkBuffer b) {
    for (int d = 0; d < 2; d++)
        for (int s = 0; s < 4; s++)
            if (b == seg_buffer(d, s)) return "\"d" + std::to_string(d) + "s" + std::to_string(s) + "\"";
    if (b && b == null_storage_handle()) return "\"null_storage\"";
    if (b == zero_buffer) return "\"zero_buffer\"";
    if (b == ARENA) return "\"arena\"";
    if (b == QBUF) return "\"pool\"";
    return b ? "\"other\"" : "null";
}
int segment_index(VkBuffer b) {
    for (int d = 0; d < 2; d++)
        for (int s = 0; s < 4; s++)
            if (b == seg_buffer(d, s)) return s;
    return -1;
}
bool info_is(const VkDescriptorBufferInfo& i, VkBuffer b, uint64_t off, uint64_t range) {
    return i.buffer == b && i.offset == off && i.range == range;
}
const VkWriteDescriptorSet* write_at(uint32_t binding) {
    for (const VkWriteDescriptorSet& w : dw().writes) if (w.dstBinding == binding) return &w;
    return nullptr;
}
void json_infos(const char* name, const VkWriteDescriptorSet* w) {
    std::printf("JSON {\"case\":\"%s\",\"binding\":%u,\"count\":%u,\"infos\":[", name, w->dstBinding, w->descriptorCount);
    for (uint32_t i = 0; i < w->descriptorCount; i++) {
        const VkDescriptorBufferInfo& b = w->pBufferInfo[i];
        std::printf("%s{\"buffer\":%s,\"segment\":%d,\"offset\":%llu,\"range\":%llu}", i ? "," : "", seg_name(b.buffer).c_str(),
                    segment_index(b.buffer), (unsigned long long)b.offset, (unsigned long long)b.range);
    }
    std::printf("]}\n");
}
bool every_buffer_real(const VkWriteDescriptorSet* w) {
    for (uint32_t i = 0; i < w->descriptorCount; i++) if (!w->pBufferInfo[i].buffer) return false;
    return true;
}
bool pointers_stable() {   // (the reserve the counts make: every write's infos still inside the vector)
    for (const VkWriteDescriptorSet& w : dw().writes)
        if (w.pBufferInfo && (w.pBufferInfo < dw().bufs.data() || w.pBufferInfo + w.descriptorCount > dw().bufs.data() + dw().bufs.size()))
            return false;
    return true;
}

// A: a single storage buffer across one cut: 2 infos, piece 0 at the storage-aligned base, piece 1 at offset 0, the ranges summing
void case_single() {
    reset_world();
    name_storage(3, 0x10, D + 60 * K + 4, 8 * K);   // (base D + 60 KiB: n 8 KiB + 4 bytes, across the 64 KiB cut)
    Program plain;
    plain.stages = {storage_stage({{3, 0x10, 1, true}})};
    bool refused = true;
    const SegSig want = seg_sig_of(NvnState{}, plain, &refused);
    check(!refused && want.entries.size() == 1 && want.entries[0].e.kind == Kind::Storage && want.entries[0].e.pieces == 2,
          "single: the signature names the storage buffer in 2 pieces");
    Program p;
    p.stages = plain.stages;
    p.seg = want;
    ensure_layout(p);
    check(made.back().bindings.size() == 1 && made.back().bindings[0].descriptorCount == 2, "single: its binding holds 2 descriptors");
    build_descriptors(NvnState{}, p);
    const VkWriteDescriptorSet* w = write_at(0);
    check(w && w->descriptorCount == 2, "single: a write of 2");
    if (w && w->descriptorCount == 2) {
        check(info_is(w->pBufferInfo[0], seg_buffer(0, 0), 60 * K, 4 * K), "single: piece 0 at the aligned base in segment 0");
        check(info_is(w->pBufferInfo[1], seg_buffer(0, 1), 0, 4 * K + 4), "single: piece 1 at offset 0 of segment 1");
        check(w->pBufferInfo[0].range + w->pBufferInfo[1].range == 8 * K + 4, "single: the ranges sum to the binding's n");
        json_infos("single", w);
    }
    check(written_marks.size() == 2 && stamps.size() == 2, "single: written marks and stamps per piece");
    check(seg_build().pieces && seg_build().stamp == bind_stamp && !seg_build().lost, "single: the build knows it bound pieces");
    check(pointers_stable(), "single: the writes' infos stayed where they were reserved");
}
// SB1's: a 4-piece single over [24 KiB, 200 KiB)
void case_sb1() {
    reset_world();
    name_storage(3, 0x20, D + 24 * K, 176 * K);
    Program p;
    p.stages = {storage_stage({{3, 0x20, 1, true}})};
    bool refused;
    p.seg = seg_sig_of(NvnState{}, p, &refused);
    build_descriptors(NvnState{}, p);
    const VkWriteDescriptorSet* w = write_at(0);
    check(w && w->descriptorCount == 4, "sb1: 4 pieces");
    if (w && w->descriptorCount == 4) {
        check(info_is(w->pBufferInfo[0], seg_buffer(0, 0), 24 * K, 40 * K) && info_is(w->pBufferInfo[1], seg_buffer(0, 1), 0, 64 * K) &&
              info_is(w->pBufferInfo[2], seg_buffer(0, 2), 0, 64 * K) && info_is(w->pBufferInfo[3], seg_buffer(0, 3), 0, 8 * K),
              "sb1: [24K, 64K) [64K, 128K) [128K, 192K) [192K, 200K)");
        json_infos("sb1_single", w);
    }
}
// B: a table of 4 entries with P = 3: entry k's piece j at k*P + j; entries needing 3, 2, 1 and 0 pieces; every slot past an entry's
// pieces, and each slot of the unbound entry, the zero-length range {null_storage, 0, 1}
void table_program(Program& p) {
    name_storage(4, 0x100, D + 40 * K, 96 * K);    // (3 pieces: [40K, 64K) [64K, 128K) [128K, 136K))
    name_storage(4, 0x110, D + 100 * K, 40 * K);   // (2: [100K, 128K) [128K, 140K))
    name_storage(4, 0x120, D + 150 * K, 10 * K);   // (1: inside segment 2)
    name_storage(4, 0x130, 0, 0);                  // (unbound)
    p.stages = {storage_stage({{4, 0x100, 4, false}})};
}
void case_table(bool hook) {
    reset_world();
    Program p;
    table_program(p);
    bool refused;
    p.seg = seg_sig_of(NvnState{}, p, &refused);
    check(p.seg.entries.size() == 1 && p.seg.entries[0].e.kind == Kind::Table && p.seg.entries[0].e.pieces == 3, "table: P = 3");
    const SpanUnusedPieceFn hooked = span_unused_piece;
    if (!hook) span_unused_piece = nullptr;
    build_descriptors(NvnState{}, p);
    const VkWriteDescriptorSet* w = write_at(0);
    if (!hook) {
        check(!w, "hook-null table: no write at all, never a null or invented one");
        for (const VkDescriptorBufferInfo& b : dw().bufs) check(b.buffer != VK_NULL_HANDLE, "hook-null table: no VK_NULL_HANDLE");
        check(seg_build().lost && logged("unused slot"), "hook-null table: refused with a log line, the operation left out");
        span_unused_piece = hooked;
        return;
    }
    check(w && w->descriptorCount == 12, "table: 12 descriptors");
    if (!w || w->descriptorCount != 12) return;
    const VkDescriptorBufferInfo* b = w->pBufferInfo;
    const auto null_slot = [&](int i) { return info_is(b[i], null_storage_handle(), 0, 1) && null_storage_handle(); };
    check(info_is(b[0], seg_buffer(0, 0), 40 * K, 24 * K) && info_is(b[1], seg_buffer(0, 1), 0, 64 * K) &&
          info_is(b[2], seg_buffer(0, 2), 0, 8 * K), "table: entry 0's 3 pieces at elements 0..2");
    check(info_is(b[3], seg_buffer(0, 1), 36 * K, 28 * K) && info_is(b[4], seg_buffer(0, 2), 0, 12 * K) && null_slot(5),
          "table: entry 1's 2 pieces, then the zero-length range");
    check(info_is(b[6], seg_buffer(0, 2), 22 * K, 10 * K) && null_slot(7) && null_slot(8), "table: entry 2 whole, then 2 zero-length");
    check(null_slot(9) && null_slot(10) && null_slot(11), "table: the unbound entry, all zero-length");
    check(every_buffer_real(w), "table: no VK_NULL_HANDLE");
    json_infos("sb2_table", w);
}
// The prefix rule: a piece that will not bind ends the run; the slots after it take the zero-length range
void case_prefix() {
    reset_world();
    name_storage(3, 0x40, D + 40 * K, 160 * K);   // (4 pieces: [40K, 64K) .. [192K, 200K))
    not_imported.insert({0, 2});                    // (segment 2 has no live import)
    Program p;
    p.stages = {storage_stage({{3, 0x40, 1, false}})};
    bool refused;
    p.seg = seg_sig_of(NvnState{}, p, &refused);
    build_descriptors(NvnState{}, p);
    const VkWriteDescriptorSet* w = write_at(0);
    check(w && w->descriptorCount == 4, "prefix: 4 slots");
    if (w && w->descriptorCount == 4)
        check(info_is(w->pBufferInfo[0], seg_buffer(0, 0), 40 * K, 24 * K) && info_is(w->pBufferInfo[1], seg_buffer(0, 1), 0, 64 * K) &&
              info_is(w->pBufferInfo[2], null_storage_handle(), 0, 1) && info_is(w->pBufferInfo[3], null_storage_handle(), 0, 1),
              "prefix: the run of pieces 0 and 1, then zero-length slots");
}
// D: bare, wide and shrink across a cut (the big domain)
void case_bare() {
    reset_world();
    const uint64_t addr = E + 4 * K * K - 0x20;   // (a bare written table entry 32 bytes before the cut: its 64-byte head crosses it)
    name_storage(4, 0x200, addr, 0);
    name_storage(4, 0x210, 0, 0);
    Program p;
    p.stages = {storage_stage({{4, 0x200, 2, true}})};
    bool refused;
    p.seg = seg_sig_of(NvnState{}, p, &refused);
    check(p.seg.entries.size() == 1 && p.seg.entries[0].e.pieces == 2, "bare: a table of 2 pieces an entry");
    build_descriptors(NvnState{}, p);
    const VkWriteDescriptorSet* w = write_at(0);
    check(w && w->descriptorCount == 4, "bare: 4 descriptors");
    if (w && w->descriptorCount == 4)
        check(info_is(w->pBufferInfo[0], seg_buffer(1, 0), 4 * K * K - 0x20, 0x20) &&
              info_is(w->pBufferInfo[1], seg_buffer(1, 1), 0, (1u << 20) - 0x20), "bare: the guessed 1 MiB in its 2 pieces");
    const auto has = [](const std::vector<Mark>& v, uint64_t gpu, uint64_t size) {
        for (const Mark& m : v) if (m.gpu == gpu && m.size == size) return true;
        return false;
    };
    check(has(written_marks, addr, 0x20) && has(written_marks, E + 4 * K * K, 0x20), "bare: the 64-byte written head, per piece");
    check(protects.size() == 2 && has(protects, addr, 0x20) && has(protects, E + 4 * K * K, (1u << 20) - 0x20), "bare: protect per piece");
    check(notes.size() == 2 && has(notes, addr, 0x20), "bare: the GPU-write note per piece");
    check(stamps.size() == 2, "bare: the stamp per piece");
}
void case_shrink() {
    reset_world();
    name_storage(4, 0x300, E + 3 * K * K, 3 * K * K / 2);   // (a table entry of 1.5 MiB across the cut: the piece path, no shrink)
    name_storage(4, 0x310, 0, 0);
    Program p;
    p.stages = {storage_stage({{4, 0x300, 2, false}})};
    bool refused;
    p.seg = seg_sig_of(NvnState{}, p, &refused);
    binds.clear();
    build_descriptors(NvnState{}, p);
    int shrink_tries = 0;
    for (const Mark& m : binds) shrink_tries += m.gpu == E + 3 * K * K && m.size < 3 * K * K / 2;
    check(shrink_tries == 0, "shrink: no smaller try for an entry across a cut");
    const VkWriteDescriptorSet* w = write_at(0);
    check(w && w->descriptorCount == 4 && info_is(w->pBufferInfo[0], seg_buffer(1, 0), 3 * K * K, K * K) &&
          info_is(w->pBufferInfo[1], seg_buffer(1, 1), 0, K * K / 2), "shrink: the entry's 2 pieces");
}
void case_wide() {   // (RX_VK_SSBO_WIDE=1, a process of its own)
    reset_world();
    name_storage(3, 0x50, E + 4 * K * K - 0x1000, 0x100);   // (inside segment 0; its wide binding, 1 MiB, crosses the cut)
    Program p;
    p.stages = {storage_stage({{3, 0x50, 1, false}})};
    bool refused;
    p.seg = seg_sig_of(NvnState{}, p, &refused);
    check(p.seg.entries.size() == 1 && p.seg.entries[0].e.pieces == 2, "wide: the wide binding's 2 pieces in the signature");
    build_descriptors(NvnState{}, p);
    const VkWriteDescriptorSet* w = write_at(0);
    check(w && w->descriptorCount == 2 && info_is(w->pBufferInfo[0], seg_buffer(1, 0), 4 * K * K - 0x1000, 0x1000) &&
          info_is(w->pBufferInfo[1], seg_buffer(1, 1), 0, (1u << 20) - 0x1000), "wide: the longer binding as its pieces");
}
// E: an unbound single: the zero-length range without nullDescriptor (Apple), VK_NULL_HANDLE with it
void case_unbound() {
    for (const bool nd : {false, true}) {
        reset_world();
        span_any = false;
        dev.null_descriptor = nd;
        Program p;
        p.stages = {storage_stage({{3, 0x60, 1, false}})};
        build_descriptors(NvnState{}, p);
        const VkWriteDescriptorSet* w = write_at(0);
        if (nd) check(w && info_is(w->pBufferInfo[0], VK_NULL_HANDLE, 0, VK_WHOLE_SIZE), "unbound, nullDescriptor: VK_NULL_HANDLE");
        else check(w && info_is(w->pBufferInfo[0], null_storage_handle(), 0, 1) && null_storage_handle(),
                   "unbound, no nullDescriptor: {null_storage, 0, 1}");
        dev.null_descriptor = false;
    }
}
// The miss log's buffer not made: the zero-length range, never VK_NULL_HANDLE (null design row M)
void case_miss() {
    reset_world();
    buffers_fail = true;
    const VkDescriptorBufferInfo b = miss_binding(1);
    buffers_fail = false;
    check(info_is(b, null_storage_handle(), 0, 1) && null_storage_handle(), "miss log not made: {null_storage, 0, 1}");
}
// F: a uniform buffer across a cut: gathered (queued, its regions per piece); the overlay as before; failures the 64 KiB zero buffer
void case_uniform() {
    reset_world();
    NvnState s;
    s.ubo[5][0] = {D + 60 * K, 8 * K};
    Stage st;
    st.info.constant_buffer_used_sizes[3] = 8 * K;
    VkDescriptorBufferInfo b = uniform_range(s, st, 3);
    check(info_is(b, ARENA, 0, 8 * K), "uniform: bound at the arena");
    check(seg_build().pending.size() == 1 && seg_build().gathered, "uniform: one gather queued");
    if (seg_build().pending.size() == 1) {
        const SpanRef& sp = seg_build().pending[0].src;
        check(sp.count == 2 && sp.at(0).buffer == seg_buffer(0, 0) && sp.at(0).offset == 60 * K && sp.at(0).size == 4 * K &&
              sp.at(1).buffer == seg_buffer(0, 1) && sp.at(1).offset == 0 && sp.at(1).size == 4 * K, "uniform: its pieces, per region");
        std::printf("JSON {\"case\":\"sb3_uniform\",\"gpu\":%llu,\"size\":%llu,\"pieces\":[{\"segment\":0,\"offset\":%llu,\"size\":%llu},"
                    "{\"segment\":1,\"offset\":%llu,\"size\":%llu}],\"arena_offset\":%llu}\n", (unsigned long long)(60 * K),
                    (unsigned long long)(8 * K), (unsigned long long)sp.at(0).offset, (unsigned long long)sp.at(0).size,
                    (unsigned long long)sp.at(1).offset, (unsigned long long)sp.at(1).size,
                    (unsigned long long)seg_build().pending[0].dst.offset);
    }
    reset_world();
    seg_build().reset();
    overlay_on = true;
    b = uniform_range(s, st, 3);
    check(b.buffer == STREAM && b.range == 8 * K && seg_build().pending.empty() && span_bind_calls == 0, "uniform: the overlay's copy, as before");
    reset_world();
    seg_build().reset();
    arena_room = 0;
    b = uniform_range(s, st, 3);
    check(seg_build().lost && seg_build().pending.empty(), "uniform: no arena room: left out, counted");
    for (const bool nd : {false, true}) {
        reset_world();
        dev.null_descriptor = nd;
        NvnState none;
        b = uniform_range(none, st, 3);
        if (nd) check(info_is(b, VK_NULL_HANDLE, 0, VK_WHOLE_SIZE), "uniform unbound, nullDescriptor: VK_NULL_HANDLE");
        else check(info_is(b, zero_buffer, 0, 65536), "uniform unbound: {zero_buffer, 0, 65536}");
        stream_full = true;
        b = uniform_range(s, st, 0);
        if (nd) check(info_is(b, VK_NULL_HANDLE, 0, VK_WHOLE_SIZE), "uniform, stream full, nullDescriptor: VK_NULL_HANDLE");
        else check(info_is(b, zero_buffer, 0, 65536), "uniform, stream full: {zero_buffer, 0, 65536}");
        b = uniform_range(s, st, 19);
        if (!nd) check(info_is(b, zero_buffer, 0, 65536), "uniform index 19: {zero_buffer, 0, 65536}");
        dev.null_descriptor = false;
    }
}
// H: ensure_layout's counts from p.seg (storage, table, both texel kinds) and its push range, 88 + 4 W
void case_layout() {
    reset_world();
    Program p;
    Stage st;
    st.info.constant_buffer_descriptors = {{3, 1}};
    st.info.storage_buffers_descriptors = {{3, 0, 1, false}, {4, 0, 4, false}};
    st.info.texture_buffer_descriptors = {{1}};
    st.info.image_buffer_descriptors = {{Shader::ImageFormat::Typeless, 1}};
    p.stages = {st};
    p.seg = sig({{0, {Kind::Storage, 0, 3}}, {0, {Kind::Table, 1, 2}}, {0, {Kind::TexBuf, 0, 3}}, {0, {Kind::ImgBuf, 0, 2}}});
    ensure_layout(p);
    const auto& b = made.back().bindings;
    check(b.size() == 5 && b[0].descriptorCount == 1 && b[1].descriptorCount == 3 && b[2].descriptorCount == 8 && b[3].descriptorCount == 3 &&
          b[4].descriptorCount == 2, "layout: counts 1, 3 (storage), 8 (table 4 x 2), 3 (texel), 2 (image buffer)");
    check(made.back().push_size == 88, "layout: push range 88 with no presence word");
    for (uint16_t w = 1; w <= 3; w++) {
        Program q;
        Stage plain_stage;
        plain_stage.info.constant_buffer_descriptors = {{3, 1}};
        q.stages = {plain_stage};
        q.presence_words = w;
        ensure_layout(q);
        check(made.back().push_size == 88u + 4u * w && q.uses_push, "layout: push range 88 + 4 W and uses_push, W = " + std::to_string(w));
    }
    Program r;   // (no presence words: uses_push as before, from the stages alone)
    Stage graphics;
    graphics.vk_stage = VK_SHADER_STAGE_FRAGMENT_BIT;
    graphics.info.constant_buffer_descriptors = {{3, 1}};
    r.stages = {graphics};
    ensure_layout(r);
    check(!r.uses_push && made.back().push_size == 88, "layout: nothing read: uses_push stays false, range 88");
}
// I: the descriptor counts take the pieces in: kept with the program, and the reserve keeps every write's infos in place
void case_counts() {
    reset_world();
    Program p;
    table_program(p);
    p.stages[0].info.texture_buffer_descriptors = {{1}};
    bool refused;
    texel_pieces_given = 3;
    p.seg = seg_sig_of(NvnState{}, p, &refused);
    check(p.seg.entries.size() == 2 && p.seg.entries[1].e.kind == Kind::TexBuf && p.seg.entries[1].e.pieces == 3,
          "counts: the texel buffer's 3 pieces in the signature (texel_view_pieces)");
    build_descriptors(NvnState{}, p);
    size_t nbuf = 0, nimg = 0, nview = 0;
    const uint64_t kept = p.desc_counts.load();
    if (kept != ~0ull) desc_counts_unpack(kept, &nbuf, &nimg, &nview);
    check(kept != ~0ull && nbuf == 12 && nview == 3, "counts: 12 buffer descriptors (the table's pieces) and 3 texel views kept");
    check(pointers_stable() && dw().bufs.capacity() >= 12, "counts: the reserve held every piece");
    texel_pieces_given = 300;
    p.seg = seg_sig_of(NvnState{}, p, &refused);
    check(refused, "counts: a descriptor in more than 255 pieces is refused, never truncated");
}

// The common path, no domain: everything a build writes and lays out, for the byte-for-byte comparison with B2's cut
void dump_writes(const char* name) {
    for (const VkWriteDescriptorSet& w : dw().writes) {
        std::printf("DUMP %s write binding=%u count=%u type=%d", name, w.dstBinding, w.descriptorCount, (int)w.descriptorType);
        for (uint32_t i = 0; i < w.descriptorCount; i++)
            std::printf(" [%s %llu %llu]", seg_name(w.pBufferInfo[i].buffer).c_str(), (unsigned long long)w.pBufferInfo[i].offset,
                        (unsigned long long)w.pBufferInfo[i].range);
        std::printf("\n");
    }
}
void dump_layout(const char* name, const Program& p) {
    std::printf("DUMP %s layout push=%d flags=%u push_size=%u uses_push=%d", name, (int)p.push, made.back().flags, made.back().push_size,
                (int)p.uses_push);
    for (const auto& b : made.back().bindings) std::printf(" [%u %d %u]", b.binding, (int)b.descriptorType, b.descriptorCount);
    std::printf("\n");
}
void common_path() {
    // bound: every descriptor binds (the same on every system and both trees)
    reset_world();
    span_any = false;
    make_zero_buffers();
    name_storage(3, 0x10, Q + 0x100, 0x400);
    name_storage(3, 0x20, Q + 0x1004, 0x80);
    name_storage(4, 0x100, Q + 0x10000, 0x1000);
    name_storage(4, 0x110, Q + 0x20000, 0x2000);
    NvnState s;
    s.ubo[5][0] = {Q + 0x40000, 0x800};
    Program p;
    Stage st = storage_stage({{3, 0x10, 1, true}, {3, 0x20, 1, false}, {4, 0x100, 2, false}}, {{3, 1}});
    st.info.constant_buffer_used_sizes[3] = 0x800;
    p.stages = {st};
    ensure_layout(p);
    dump_layout("bound", p);
    build_descriptors(s, p);
    dump_writes("bound");
    std::printf("DUMP bound marks=%zu stamps=%zu\n", written_marks.size(), stamps.size());
    // null: an unbound uniform buffer and storage buffer, a table entry past the table's end, the miss log
    reset_world();
    span_any = false;
    name_storage(4, 0x110, 0x1234, 0x10);   // (not a buffer: not plausible)
    Program q;
    q.stages = {storage_stage({{3, 0x70, 1, false}, {4, 0x100, 2, false}, {0, 0xff0, 1, false}}, {{3, 1}})};
    ensure_layout(q);
    dump_layout("null", q);
    build_descriptors(NvnState{}, q);
    dump_writes("null");
    for (const int w : {0, 2}) {   // (presence words: none on the common path; a program reading two)
        Program r;
        r.stages = {storage_stage({}, {{3, 1}})};
        r.presence_words = (uint16_t)w;
        ensure_layout(r);
        std::printf("DUMP presence%d push_size=%u uses_push=%d\n", w, made.back().push_size, (int)r.uses_push);
    }
    std::printf("DUMP span_calls pieces=%d layout=%d bind=%d\n", span_pieces_calls, span_layout_calls, span_bind_calls);
}

// The SPIR-V cross-check: a program from stdin ("<kind> <count>" a descriptor in binding order, "seg <kind> <desc> <pieces>"), its counts
void layout_from_stdin() {
    Program p;
    Stage st;
    std::vector<SegSig::Entry> entries;
    std::string kind;
    uint32_t a, b, c;
    while (std::cin >> kind) {
        if (kind == "seg") {
            std::string k;
            std::cin >> k >> b >> c;
            const Kind ek = k == "storage" ? Kind::Storage : k == "table" ? Kind::Table : k == "texbuf" ? Kind::TexBuf : Kind::ImgBuf;
            entries.push_back({0, {ek, (uint16_t)b, (uint8_t)c}});
            continue;
        }
        std::cin >> a;
        if (kind == "ubo") st.info.constant_buffer_descriptors.push_back({0, a});
        else if (kind == "ssbo") st.info.storage_buffers_descriptors.push_back({0, 0, a, false});
        else if (kind == "texbuf") st.info.texture_buffer_descriptors.push_back({a});
        else if (kind == "imgbuf") st.info.image_buffer_descriptors.push_back({Shader::ImageFormat::Typeless, a});
        else if (kind == "tex") st.info.texture_descriptors.push_back({a});
        else if (kind == "img") st.info.image_descriptors.push_back({a});
    }
    p.stages = {st};
    if (!entries.empty()) p.seg = sig(entries);
    ensure_layout(p);
    for (const auto& bd : made.back().bindings) std::printf("BINDING %u %u\n", bd.binding, bd.descriptorCount);
}

int main(int argc, char** argv) {
    const std::string mode = argc > 1 ? argv[1] : "cases";
    dev.props.limits.minUniformBufferOffsetAlignment = 16, dev.props.limits.minStorageBufferOffsetAlignment = 16;
    dev.props.limits.maxUniformBufferRange = 1u << 30, dev.props.limits.maxStorageBufferRange = 1u << 30;
    dev.props.limits.maxPushConstantsSize = 4096;
    dev.vk12.bufferDeviceAddress = VK_TRUE;
    VendorFacts f;
    f.vendor_id = 0x106B, f.driver_id = VK_DRIVER_ID_MOLTENVK, f.device_type = VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU, f.driver_info = "";
    dev.policy = device_policy(f);
    make_zero_buffers();
    if (mode == "dump") return common_path(), 0;
    if (mode == "layout") return layout_from_stdin(), 0;
    if (mode == "wide") {
        case_wide();
    } else {
        case_single(), case_sb1(), case_table(true), case_table(false), case_prefix(), case_bare(), case_shrink();
        case_unbound(), case_miss(), case_uniform(), case_layout(), case_counts();
    }
    std::printf("SUMMARY mode=%s checks=%d failures=%d\n", mode.c_str(), checks, failures);
    return failures ? 1 : 0;
}
