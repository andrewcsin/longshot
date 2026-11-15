// SegXfer's consumers run on a recording model (tests/test_seg_xfer.py cuts them out of the renderer and inserts them below).
//
// The model: one segmented domain of 256 KiB at kDom, cut at 64, 128 and 192 KiB (SegProbe's geometry), each segment its own
// buffer; one ordinary pool elsewhere; renderer buffers (the arena, the pose buffer, the statistics' buffers, the mesh ring).
// Every Vulkan command the code records is logged and executed on host bytes, so each check is on the bytes the GPU would move,
// not only on the commands. SegMem's interface (gpu_buffer_bind, gpu_span_bind, gpu_span, gpu_span_any) and SegBind's arena
// (seg_arena_take, seg_gather, seg_scatter) are modelled as their contracts say (vk_internal.h).
//
// Cases print "CASE <name> PASS" or "FAIL <name>: why"; the common ones (no domain) also print their command log as
// "COMMON <name> | <line>", which the runner hashes and compares with the base's. "XFER {...}" lines are the probe's input.
#define VK_NO_PROTOTYPES
#include <vulkan/vulkan_core.h>
#include <algorithm>
#include <atomic>
#include <bit>
#include <chrono>
#include <cmath>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <initializer_list>
#include <map>
#include <mutex>
#include <optional>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>
#if __has_include("span_xfer.h")
#include "span_xfer.h"
#endif
#include "dlss_actor.h"
#include "perf_lines.h"   // (PerfInstr: the cut pass ends say their reason, perf_lines::why; a no-op with RX_VK_PERF_LINES off)

// ---- the recording ----
std::vector<std::string> LOG;
bool failed_case = false;
std::string case_why;
void rec(const char* fmt, ...) {
    char b[512];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(b, sizeof b, fmt, ap);
    va_end(ap);
    LOG.emplace_back(b);
}
#define EXPECT(x) do { if (!(x) && !failed_case) { failed_case = true; case_why = std::string(#x) + " (line " + std::to_string(__LINE__) + ")"; } } while (0)
unsigned long long H(const void* h) { return (unsigned long long)(uintptr_t)h; }
template <class T> T handle(uint64_t v) { return (T)(uintptr_t)v; }
int logf_lines = 0, error_lines = 0;
std::string last_error;
void logf(const char*, ...) { logf_lines++; }
enum LogLevel : int { log_error, log_warn, log_info, log_debug, log_trace };
void logf_at(LogLevel level, const char* fmt, ...) {
    char b[512];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(b, sizeof b, fmt, ap);
    va_end(ap);
    if (level == log_error) error_lines++, last_error = b;
}

/* INTERNAL_TYPES */

// ---- memory: the domain's bytes, the ordinary pool's, and the renderer's buffers ----
constexpr uint64_t kDom = 0x1000000000ull, kDomSize = 256 << 10, kSeg = 64 << 10;
constexpr uint64_t kPool = 0x2000000000ull, kPoolSize = 1 << 20, kPoolBase = 0x1000;   // (the pool's bytes start at 0x1000 in its buffer)
constexpr uint64_t kSegBuf = 0x100, kPoolBuf = 0x50, kArenaBuf = 0x900;
std::vector<uint8_t> dom(kDomSize), pool(kPoolSize);
std::map<uint64_t, std::vector<uint8_t>> mem;   // (renderer buffers by handle)
uint8_t* bytes_of(VkBuffer b, uint64_t off, uint64_t n) {
    const uint64_t h = H(b);
    if (h >= kSegBuf && h < kSegBuf + 4) {
        if (off + n > kSeg) { std::fprintf(stderr, "segment %llu: [%llu, +%llu) past its 64 KiB\n", h - kSegBuf, (unsigned long long)off, (unsigned long long)n); std::exit(2); }
        return dom.data() + (h - kSegBuf) * kSeg + off;
    }
    if (h == kPoolBuf) {
        if (off < kPoolBase || off - kPoolBase + n > kPoolSize) { std::fprintf(stderr, "pool: bad range\n"); std::exit(2); }
        return pool.data() + (off - kPoolBase);
    }
    auto it = mem.find(h);
    if (it == mem.end() || off + n > it->second.size()) {
        std::fprintf(stderr, "buffer %#llx: [%llu, +%llu) not in it\n", (unsigned long long)h, (unsigned long long)off, (unsigned long long)n);
        std::exit(2);
    }
    return it->second.data() + off;
}
uint8_t* guest_ptr(uint64_t gpu, uint64_t n) {
    if (gpu >= kDom && gpu + n <= kDom + kDomSize) return dom.data() + (gpu - kDom);
    if (gpu >= kPool && gpu + n <= kPool + kPoolSize) return pool.data() + (gpu - kPool);
    return nullptr;
}
void pattern(uint32_t seed) {
    for (uint64_t i = 0; i < kDomSize; i++) dom[i] = (uint8_t)(i * 7 + seed + (i >> 8));
    for (uint64_t i = 0; i < kPoolSize; i++) pool[i] = (uint8_t)(i * 13 + seed * 3 + (i >> 9));
}

// ---- SegMem (vk_internal.h): a range in one segment or the pool binds; one across a cut does not ----
bool g_any = false;       // (gpu_span_any)
bool g_bda = true;        // (bufferDeviceAddress)
int n_span = 0, n_any = 0;
uint64_t seg_address(uint32_t k) { return 0xA0000000ull + k * 0x10000000ull; }
BufferRef one(uint64_t gpu, uint64_t size, bool with_address) {
    if (!size) return {};
    if (gpu >= kPool && gpu + size <= kPool + kPoolSize) {
        const uint64_t off = gpu - kPool + kPoolBase;
        return {handle<VkBuffer>(kPoolBuf), off, size, with_address ? 0x50000000ull + off : 0};
    }
    if (gpu >= kDom && gpu + size <= kDom + kDomSize) {
        const uint32_t k = (uint32_t)((gpu - kDom) / kSeg);
        if ((gpu + size - 1 - kDom) / kSeg != k) return {};   // (across a cut: never one memory)
        const uint64_t off = gpu - kDom - k * kSeg;
        return {handle<VkBuffer>(kSegBuf + k), off, size, with_address ? seg_address(k) + off : 0};
    }
    return {};
}
BufferRef gpu_buffer_bind(uint64_t gpu, uint64_t size, bool written) {
    rec("bind %#llx +%#llx%s", (unsigned long long)gpu, (unsigned long long)size, written ? " written" : "");
    return one(gpu, size, false);   // (as production: gpu_buffer_bind gives no address)
}
BufferRef gpu_buffer(uint64_t gpu, uint64_t size) {
    rec("buffer %#llx +%#llx", (unsigned long long)gpu, (unsigned long long)size);
    return one(gpu, size, true);
}
/// vk_replay.cpp gpu_piece_bind's rule over this model: one import holds the range or none (a game pool's own piece, cut short,
/// does not arise: this model's pools hold all of it or none of it)
BufferRef gpu_piece_bind(uint64_t gpu, uint64_t& n) { return gpu_buffer_bind(gpu, n, true); }
/// (the recording's stream is not modelled here: an unaligned write finds no room in it, and goes on the CPU as the base's did)
BufferRef stream_copy(const void*, uint64_t) { return {}; }
bool gpu_span_any() { n_any++; return g_any; }
bool span_fail = false;   // (a piece in no live import)
SpanRef span_of(uint64_t gpu, uint64_t size) {
    SpanRef s;
    s.guest = gpu, s.size = size;
    if (span_fail || !size) return s;
    if (BufferRef b = one(gpu, size, true)) {
        s.push({b.buffer, b.offset, size, g_bda ? b.address : 0, gpu});
        return s;
    }
    if (gpu < kDom || gpu + size > kDom + kDomSize) return s;
    for (uint64_t a = gpu; a < gpu + size;) {
        const uint32_t k = (uint32_t)((a - kDom) / kSeg);
        const uint64_t end = std::min(gpu + size, kDom + (k + 1) * kSeg);
        const uint64_t off = a - kDom - k * kSeg;
        s.push({handle<VkBuffer>(kSegBuf + k), off, end - a, g_bda ? seg_address(k) + off : 0, a});
        a = end;
    }
    return s;
}
SpanRef gpu_span_bind(uint64_t gpu, uint64_t size, bool written) {
    n_span++;
    rec("span_bind %#llx +%#llx%s", (unsigned long long)gpu, (unsigned long long)size, written ? " written" : "");
    return span_of(gpu, size);
}
SpanRef gpu_span(uint64_t gpu, uint64_t size) {
    n_span++;
    rec("span %#llx +%#llx", (unsigned long long)gpu, (unsigned long long)size);
    return span_of(gpu, size);
}

// ---- SegBind's arena (vk_internal.h SegArena): the fixture's model of L1's bodies, per its contract ----
bool arena_room = true, pass_open = false;
uint64_t arena_used = 0;
int n_take = 0, n_gather = 0, n_scatter = 0;
VkCommandBuffer gather_cmd = VK_NULL_HANDLE;
void arena_reset() {
    mem[kArenaBuf].assign(4 << 20, 0xEE);
    arena_used = 0x40;   // (a take is never at 0: offsets are re-based)
}
constexpr uint64_t kArenaAddress = 0xF0000000ull;   // (the arena's device address: an address a test reads back from)
bool in_arena(uint64_t address, uint64_t n) { return address >= kArenaAddress && address - kArenaAddress + n <= (4u << 20); }
const uint8_t* arena_at(uint64_t address, uint64_t n) { return bytes_of(handle<VkBuffer>(kArenaBuf), address - kArenaAddress, n); }
SegArenaRef seg_arena_take(uint64_t n, uint64_t align) {
    n_take++;
    rec("arena take %#llx align %llu", (unsigned long long)n, (unsigned long long)align);
    if (!arena_room || !n || (align & (align - 1))) return {};
    const uint64_t at = (arena_used + align - 1) & ~(align - 1);
    arena_used = at + n;
    return {handle<VkBuffer>(kArenaBuf), at, n, g_bda ? 0xF0000000ull + at : 0};
}
void seg_gather(VkCommandBuffer cmd, const SpanRef& src, const SegArenaRef& dst, uint64_t at) {
    n_gather++, gather_cmd = cmd;
    rec("gather %#llx +%#llx -> arena %#llx (%u pieces)", (unsigned long long)src.guest, (unsigned long long)src.size,
        (unsigned long long)(dst.offset + at), src.count);
    EXPECT(!pass_open);
    EXPECT(at + src.size <= dst.size);
    uint64_t sum = 0;
    for (uint32_t i = 0; i < src.count; i++) {
        const SpanPiece& q = src.at(i);
        std::memcpy(bytes_of(dst.buffer, dst.offset + at + sum, q.size), bytes_of(q.buffer, q.offset, q.size), q.size);
        rec("  piece %#llx+%#llx %#llx -> %#llx", H(q.buffer), (unsigned long long)q.offset, (unsigned long long)q.size,
            (unsigned long long)(dst.offset + at + sum));
        sum += q.size;
    }
    EXPECT(sum == src.size);
}
void seg_scatter(VkCommandBuffer cmd, const SegArenaRef& src, uint64_t at, const SpanRef& dst) {
    n_scatter++;
    (void)cmd;
    rec("scatter arena %#llx -> %#llx +%#llx (%u pieces)", (unsigned long long)(src.offset + at), (unsigned long long)dst.guest,
        (unsigned long long)dst.size, dst.count);
    EXPECT(!pass_open);
    uint64_t sum = 0;
    for (uint32_t i = 0; i < dst.count; i++) {
        const SpanPiece& q = dst.at(i);
        std::memcpy(bytes_of(q.buffer, q.offset, q.size), bytes_of(src.buffer, src.offset + at + sum, q.size), q.size);
        sum += q.size;
    }
}

// ---- the renderer's commands, logged and run on the bytes ----
void vkCmdCopyBuffer(VkCommandBuffer, VkBuffer s, VkBuffer d, uint32_t n, const VkBufferCopy* r) {
    rec("copy %#llx -> %#llx, %u regions", H(s), H(d), n);
    for (uint32_t i = 0; i < n; i++) {
        rec("  %#llx -> %#llx %#llx", (unsigned long long)r[i].srcOffset, (unsigned long long)r[i].dstOffset, (unsigned long long)r[i].size);
        std::memmove(bytes_of(d, r[i].dstOffset, r[i].size), bytes_of(s, r[i].srcOffset, r[i].size), r[i].size);
    }
}
void vkCmdUpdateBuffer(VkCommandBuffer, VkBuffer b, VkDeviceSize off, VkDeviceSize n, const void* d) {
    rec("update %#llx+%#llx %#llx", H(b), (unsigned long long)off, (unsigned long long)n);
    if ((off & 3) || (n & 3) || n > 65536) rec("  INVALID update");
    std::memcpy(bytes_of(b, off, n), d, n);
}
// (vk_draw.cpp's cmd_update_buffer on this model's device, which is not MoltenVK: vkCmdUpdateBuffer itself. tests/test_update_staging.py
// runs the function, MoltenVK's path included)
void cmd_update_buffer(VkCommandBuffer c, VkBuffer b, uint64_t off, uint64_t n, const void* d) { vkCmdUpdateBuffer(c, b, off, n, d); }
void vkCmdFillBuffer(VkCommandBuffer, VkBuffer b, VkDeviceSize off, VkDeviceSize n, uint32_t v) {
    rec("fill %#llx+%#llx %#llx = %#x", H(b), (unsigned long long)off, (unsigned long long)n, v);
    if ((off & 3) || (n & 3)) rec("  INVALID fill");
    uint8_t* p = bytes_of(b, off, n);
    for (uint64_t i = 0; i < n; i += 4) std::memcpy(p + i, &v, 4);
}
void vkCmdPipelineBarrier2(VkCommandBuffer, const VkDependencyInfo*) { rec("barrier2"); }
void vkCmdBindPipeline(VkCommandBuffer c, VkPipelineBindPoint, VkPipeline p) { rec("bind pipeline %#llx on %#llx", H(p), H(c)); }
struct PushedBuffer { VkBuffer buffer; uint64_t offset, range; };
std::vector<PushedBuffer> pushed;
void vkCmdPushDescriptorSetKHR(VkCommandBuffer, VkPipelineBindPoint, VkPipelineLayout, uint32_t, uint32_t n, const VkWriteDescriptorSet* w) {
    for (uint32_t i = 0; i < n; i++)
        if (w[i].descriptorType == VK_DESCRIPTOR_TYPE_STORAGE_BUFFER && w[i].pBufferInfo) {
            const VkDescriptorBufferInfo& b = *w[i].pBufferInfo;
            rec("push storage %#llx+%#llx %#llx", H(b.buffer), (unsigned long long)b.offset, (unsigned long long)b.range);
            pushed.push_back({b.buffer, b.offset, b.range});
        } else {
            rec("push descriptor type %d", (int)w[i].descriptorType);
        }
}
std::vector<std::vector<uint8_t>> push_bytes;
void vkCmdPushConstants(VkCommandBuffer, VkPipelineLayout, VkShaderStageFlags, uint32_t, uint32_t n, const void* d) {
    rec("push constants %u", n);
    push_bytes.emplace_back((const uint8_t*)d, (const uint8_t*)d + n);
}
void vkCmdDispatch(VkCommandBuffer c, uint32_t x, uint32_t y, uint32_t z) { rec("dispatch %u %u %u on %#llx", x, y, z, H(c)); }
void vkCmdDispatchIndirect(VkCommandBuffer, VkBuffer b, VkDeviceSize o) { rec("dispatch indirect %#llx+%#llx", H(b), (unsigned long long)o); }
void vkCmdBeginRendering(VkCommandBuffer, const VkRenderingInfo*) { rec("begin rendering"); pass_open = true; }
void vkCmdEndRendering(VkCommandBuffer) { rec("end rendering"); pass_open = false; }
void vkCmdSetViewport(VkCommandBuffer, uint32_t, uint32_t, const VkViewport*) { rec("viewport"); }
void vkCmdSetScissor(VkCommandBuffer, uint32_t, uint32_t, const VkRect2D*) { rec("scissor"); }
void vkCmdDraw(VkCommandBuffer, uint32_t n, uint32_t, uint32_t, uint32_t) { rec("draw %u", n); }
VkDeviceAddress vkGetBufferDeviceAddress(VkDevice, const VkBufferDeviceAddressInfo* i) {
    const uint64_t h = H(i->buffer);
    if (h >= kSegBuf && h < kSegBuf + 4) return seg_address((uint32_t)(h - kSegBuf));
    if (h == kPoolBuf) return 0x50000000ull;
    return 0xC0000000ull + (h << 20);
}
void full_barrier(VkCommandBuffer, const char* = "barrier (other)") { rec("full_barrier"); }
void end_pass(VkCommandBuffer) {
    rec("end_pass");
    pass_open = false;
}
struct GprofSpan {
    int items = 1;
    uint64_t bytes = 0;
    GprofSpan(VkCommandBuffer, const char* l) { rec("span '%s'", l); }
};
struct ParLock {};
void memory_stamp_gpu(uint64_t guest, uint64_t size) { rec("stamp %#llx +%#llx", (unsigned long long)guest, (unsigned long long)size); }
int guest_cpu_write(uint64_t gpu, const void* src, uint64_t n) {
    rec("cpu write %#llx +%#llx", (unsigned long long)gpu, (unsigned long long)n);
    if (uint8_t* p = guest_ptr(gpu, n)) std::memcpy(p, src, n);
    return 1;
}
struct HostApi {
    uint8_t* (*gpu_ptr)(uint64_t gpu, uint64_t* avail);
    uint64_t (*gpu_guest)(uint64_t gpu);
    int (*gpu_read)(uint64_t gpu, void* dst, uint64_t n);
};
const HostApi host_api{
    [](uint64_t gpu, uint64_t* avail) -> uint8_t* { *avail = 0; return guest_ptr(gpu, 1); },
    [](uint64_t gpu) -> uint64_t { return gpu ^ 0x40000000000ull; },   // (the guest address: any distinct value)
    [](uint64_t gpu, void* dst, uint64_t n) -> int {
        rec("cpu read %#llx +%#llx", (unsigned long long)gpu, (unsigned long long)n);
        const uint8_t* p = guest_ptr(gpu, n);
        if (!p) return 0;
        std::memcpy(dst, p, n);
        return 1;
    }};
const HostApi* host = &host_api;
uint64_t guest_of(uint64_t gpu) { return host->gpu_guest(gpu); }
struct DeviceStub {
    VkDevice device = handle<VkDevice>(0xD0);
    VkPhysicalDeviceProperties props{};
    bool mesh_shader = true;
    bool mesh_fallback = false;   // (MeshCountDraws: mesh_convert_bytes asks it of a count draw; this model's cases have none)
} dev;

// ---- vk_replay.cpp's cases ----
enum : uint32_t { NOP_COPY_B2B = 1, NOP_CLEAR_BUF = 2 };
typedef struct { uint64_t src, dst, size; } nvn_p_copy_bb;
typedef struct { uint64_t dst, size; uint32_t value, pad; } nvn_p_clear_buf;
template <class T> T payload(const uint8_t* a, size_t) {
    T t;
    std::memcpy(&t, a, sizeof t);
    return t;
}
void op_admit(VkCommandBuffer&, bool dry, std::initializer_list<BufferDemand> d) {
    for (const BufferDemand& x : d)
        rec("admit%s %#llx +%#llx%s", dry ? " (dry)" : "", (unsigned long long)x.gpu, (unsigned long long)x.size, x.written ? " written" : "");
}
namespace replay_cut {
/* CUT_REPLAY_HELPERS */
/* CUT_GPU_WRITE */
void replay_case(VkCommandBuffer cmd, uint32_t op, const uint8_t* a, size_t avail, bool dry, bool worker) {
    switch (op) {
/* CUT_REPLAY_CASES */
    }
}
}  // namespace replay_cut

// ---- vk_texture.cpp's GPU unswizzle ----
struct NvnTexD { int format = 0; };
using Ranges = std::vector<std::pair<uint64_t, uint64_t>>;
struct TexL { uint64_t layer_size = 0; };
struct Texture {
    bool bc = false, astc = false;
    VkImageUsageFlags usage = VK_IMAGE_USAGE_STORAGE_BIT;
    VkImageType type = VK_IMAGE_TYPE_2D;
    VkFormat format = VK_FORMAT_R8G8B8A8_UNORM;
    NvnTexD d;
    int nvn_format = 0, block_w = 1, block_h = 1, bpb = 4;
    uint64_t gpu = 0;
    uint32_t levels = 1, layers = 1;
    TexL L;
    const Texture* self = nullptr;
};
struct VkFormatInfo { VkFormat format; };
VkFormatInfo vk_format(int) { return {VK_FORMAT_R8G8B8A8_UNORM}; }
bool nvn_tex_is_linear(const NvnTexD*) { return false; }
bool unswizzle_shape(VkImageType, bool, VkFormat, VkFormat, bool, uint64_t, int, int, int, VkFormat* vf) {
    *vf = VK_FORMAT_R32_UINT;
    return true;
}
bool unswizzle_ready() { return true; }
struct LevelGeo {
    uint64_t offset;
    uint32_t w, h, d;
    uint32_t tw, th, td;
    unsigned tile_h, tile_d;
    uint64_t swizzled;
};
std::vector<LevelGeo> geo;
LevelGeo level_geo(const Texture&, uint32_t level) { return geo[level]; }
const VkCommandBuffer kUpload = handle<VkCommandBuffer>(0x77), kRec = handle<VkCommandBuffer>(0x88);
VkCommandBuffer upload_cmd() { rec("upload_cmd"); return kUpload; }
bool overlaps(const Ranges*, uint64_t, uint64_t) { return true; }
uint64_t mix(uint64_t h, uint64_t v) { return h * 31 + v; }
VkImageView make_view(Texture*, VkImageViewType, VkFormat, VkImageAspectFlags, uint32_t level0, uint32_t, uint32_t, uint32_t,
                      const VkComponentMapping&, VkImageUsageFlags, VkResult* = nullptr) {
    return handle<VkImageView>(0x600 + level0);
}
template <class Make> VkImageView cached_image_view(Texture*, uint64_t, Make&& make) {
    VkResult r = VK_SUCCESS;
    return make(&r);
}
void checkpoint_mark(VkCommandBuffer, uint64_t, char) {}
void descriptors_disturbed() { rec("descriptors disturbed"); }
int64_t st_bytes = 0;
VkPipeline unsw_pipe = handle<VkPipeline>(0x31);
VkPipelineLayout unsw_layout = handle<VkPipelineLayout>(0x32);
namespace texture_cut {
std::atomic<int64_t> st_seg_xfer_refused{0};
/* CUT_TEXTURE */
}  // namespace texture_cut

// ---- vk_temporal.cpp's actor motion ----
typedef struct VmaAllocation_T* VmaAllocation;
struct SkinnedDraw {
    const Texture* depth = nullptr;
    uint64_t vbuf = 0, vsize = 0;
    uint32_t stride = 0, pos = 0;
    uint32_t joints[2]{}, weights[2]{};
    int sets = 0;
    uint32_t formats = 0;
    uint64_t ibuf = 0;
    int itype = 0, count = 0, base_vertex = 0;
    uint64_t bones = 0, bones_size = 0, object = 0, object_size = 0, program = 0;
};
struct Camera {
    float current[16]{};
    float jitter[2]{};
    Texture* depth = nullptr;
};
struct Image { VkImageView view = handle<VkImageView>(0x700); };
struct State {
    VkSampler point = VK_NULL_HANDLE;
    std::atomic<uint64_t> last_frame{0};
    struct Skin {
        SkinnedDraw k;
        uint64_t key = 0;
        uint32_t nbones = 0;
        static constexpr uint32_t kNoPose = UINT32_MAX;   // (main's #59: a pose read at the draw, at this byte of pose_bytes)
        uint32_t pose = kNoPose;
    };
    std::vector<Skin> skins;
    std::vector<uint8_t> pose_bytes;
    std::chrono::steady_clock::time_point poses_time{};
    struct Pose {
        uint32_t at = 0, nbones = 0;
        uint64_t frame = 0;
        bool placed = false;
        float place[3]{};
    };
    std::unordered_map<uint64_t, Pose> poses;
    struct PoseBuffer {
        VkBuffer buffer = VK_NULL_HANDLE;
        VmaAllocation memory = nullptr;
        uint64_t address = 0;
    } pose_buffers[2];
    int pose_at = 0;
    VkPipelineLayout actor_layout = handle<VkPipelineLayout>(0x41);
    VkPipeline actor = handle<VkPipeline>(0x42);
    struct Upload {
        VkBuffer buffer = VK_NULL_HANDLE;
        VmaAllocation memory = nullptr;
        void* map = nullptr;
    } uploads[6];
    int upload_at = 0;
    Upload pose_stages[6];   // (main's #59: the poses read at the draws, staged for their copy)
    int pose_stage_at = 0;
    uint64_t actor_draws = 0, actor_frames = 0, actor_skipped = 0;
    uint64_t poses_read = 0, poses_copied = 0;
    int64_t actor_ns = 0;
    Image motion;
};
State the_state;
State& st() { return the_state; }
int env_switch(const char*) { return -1; }
bool make_actor_pipeline() { return true; }
uint64_t next_buffer = 0x400;
bool create_device_buffer(uint64_t size, VkBufferUsageFlags, VkBuffer& b, VmaAllocation& m, bool = false) {
    b = handle<VkBuffer>(next_buffer++), m = nullptr;
    mem[H(b)].assign(size, 0xCD);
    return true;
}
std::vector<uint8_t> upload_bytes(4096);
bool create_buffer_cached(uint64_t size, VkBufferUsageFlags, VkBuffer& b, VmaAllocation& m, void** map) {
    b = handle<VkBuffer>(next_buffer++), m = nullptr;
    mem[H(b)].assign(size, 0);
    *map = upload_bytes.data();
    return true;
}
void flush_mapped(VmaAllocation, uint64_t) {}
uint64_t texture_frame_no() { return 7; }
using ActorPush = dlss_actor::Push;
namespace temporal_cut {
std::atomic<int64_t> st_seg_xfer_refused{0};
/* CUT_TEMPORAL */
}  // namespace temporal_cut

// ---- vk_draw.cpp's side readers ----
struct DrawArgs {
    int prim = 0;
    bool indexed = false;
    int itype = 0;
    int count = 0, first = 0, base_vertex = 0, base_instance = 0, instances = 1;
    uint64_t ibuf = 0;
    uint64_t indirect = 0, count_addr = 0;
    int max = 0, stride = 0;
    bool mesh = false;
    const void* op = nullptr;   // (the draw's operation, the mesh batch's key)
    int groups[3] = {0, 1, 1};
    uint32_t first_task = 0;
};
typedef struct { int32_t stage, index; uint64_t addr, size; } nvn_p_bind_buf;
struct NvnState { nvn_p_bind_buf ssbo[8][16]{}; };
bool dump_on_flag = false;
bool dump_on() { return dump_on_flag; }
std::vector<std::pair<uint64_t, uint64_t>> dump_list;
std::vector<std::pair<uint64_t, uint64_t>>& dump_mesh_indirect() { return dump_list; }
void dump_buffer(VkCommandBuffer, VkBuffer src, VkDeviceSize off, VkDeviceSize n, const char* what) {
    std::string bytes;
    const uint8_t* p = bytes_of(src, off, n);
    for (uint64_t i = 0; i < n; i++) bytes += std::to_string(p[i]) + ",";
    rec("dump %#llx+%#llx %#llx '%s' = %s", H(src), (unsigned long long)off, (unsigned long long)n, what, bytes.c_str());
}
constexpr uint32_t kWatchMax = 4;
VkBuffer stats_watch = handle<VkBuffer>(0x501), stats_args = handle<VkBuffer>(0x502), stats_gpu = handle<VkBuffer>(0x503);
std::vector<uint64_t> watch_list;
const std::vector<uint64_t>& watch_addrs() { return watch_list; }
std::mutex stats_bind_mu;
constexpr uint32_t kGpuDumpSlot = 1u << 12, kGpuDumpSlots = 32;   // (the fixture's slots: 4 KiB, as many)
struct GpuDumpRec { uint64_t prog, addr; uint32_t slot, bytes; int stage, index; };
std::vector<GpuDumpRec> stats_gpu_recs;
VmaAllocation stats_gpu_mem = nullptr;
uint8_t* stats_gpu_map = nullptr;
bool create_buffer(uint64_t size, VkBufferUsageFlags, bool, VkBuffer& b, VmaAllocation& m, void** map) {
    b = handle<VkBuffer>(next_buffer++), m = nullptr;
    mem[H(b)].assign(size, 0);
    if (map) *map = mem[H(b)].data();
    return true;
}
struct StatsMeta { uint64_t args_vkbuf = 0, args_vkoff = 0; uint8_t args_read = 0; };
StatsMeta stats_meta[64];
#define PROF_EXACT() do {} while (0)
constexpr uint64_t kMeshRing = 4ull << 20;
VkBuffer mesh_ring = VK_NULL_HANDLE;
VmaAllocation mesh_ring_mem = nullptr;
std::mutex mesh_ring_mu;
uint64_t mesh_ring_at = 0;
VkBuffer mesh_conv_buf = VK_NULL_HANDLE;
uint64_t mesh_conv_off = 0;
// ---- the mesh conversion's ring and batch around the cut mesh_indirect_convert (vk_draw.cpp): one at a time, never batched, as
// RX_VK_MESH_CONV=0/1 records it (mesh_mode 0 here: no batch take, and the copy alone, as the base's three barriers -- this
// fixture is SegXfer's records, not the mesh path's own checks) ----
namespace mesh_conv {
constexpr uint64_t kRecord = 12;   // {x, y, z}: VkDrawMeshTasksIndirectCommandEXT
constexpr uint64_t kSlotAlign = 48;
constexpr uint32_t kMaxRecords = 4096;
uint64_t slot_bytes(uint32_t n) { return ((uint64_t)n * kRecord + kSlotAlign - 1) / kSlotAlign * kSlotAlign; }
struct Entry { const void* op = nullptr; uint64_t off = 0, start = 0; };
inline bool still_holds(uint64_t, uint64_t, uint64_t) { return true; }
}   // namespace mesh_conv
int mesh_mode = 0;                     // (vk_draw.cpp's RX_VK_MESH_CONV for this recording)
std::atomic<bool> mesh_ring_filled{false};
std::atomic<uint64_t> mesh_ring_pos{0};
uint32_t mesh_count_word() { return 0; }   // (the record word the counts are read from: the game's first, 0)
enum { kMcOne, kMcBatched, kMcBatches, kMcBatchItems, kMcDropped, kMcStale, kMcFallback, kMcCount };
std::atomic<int64_t> st_mc[kMcCount];
struct MeshBatch {
    struct Item { const void* op; uint64_t off, start; };
    std::vector<Item> e;
    size_t next = 0;
    VkCommandBuffer cmd = VK_NULL_HANDLE;
    const mesh_conv::Entry* take(VkCommandBuffer, const void*) { return nullptr; }   // (never a batch here)
    bool live() const { return false; }
    void clear() { e.clear(), next = 0; }
} mesh_batch;
bool mesh_ring_slot(uint32_t n, uint64_t* off, uint64_t* start) {
    std::lock_guard lk(mesh_ring_mu);
    if (!mesh_ring) {
        void* unused = nullptr;
        if (!create_buffer(kMeshRing, VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT, false, mesh_ring,
                           mesh_ring_mem, &unused))
            return false;
    }
    const uint64_t bytes = mesh_conv::slot_bytes(n);
    if (mesh_ring_at + bytes > kMeshRing) mesh_ring_at = 0;   // (4 MB: frames of draws before it comes round)
    *off = mesh_ring_at, *start = mesh_ring_at;
    mesh_ring_at += bytes;
    return true;
}
struct Stage { VkShaderStageFlagBits vk_stage = VK_SHADER_STAGE_COMPUTE_BIT; };
struct Program {
    uint64_t key = 0x5150;
    std::vector<Stage> stages;
    bool fallback_task = false;
    uint32_t fallback_task_threads = 1;
    std::vector<VkPipeline> fallback_compute;
    std::atomic<int> compute_state{2};   // (fallback_pipelines_ready's: built)
};
struct DescWriterStub { const Program* prog = nullptr; } desc_writer;
DescWriterStub& dw() { return desc_writer; }
struct FallbackBuffers {
    VkBuffer records = VK_NULL_HANDLE, payload = VK_NULL_HANDLE;
    uint64_t records_address = 0, payload_address = 0;
    uint64_t area_words = 0;   // (MeshCountDraws: the records area's words, in the header's word 10)
} fb_buffers;
bool fallback_buffers_of(const Program&, FallbackBuffers*& f) { f = &fb_buffers; return true; }
bool fallback_pipelines_ready(Program&) { return true; }
uint64_t fallback_buffer_address(VkBuffer b) {
    VkBufferDeviceAddressInfo i{VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO};
    i.buffer = b;
    return vkGetBufferDeviceAddress(dev.device, &i);
}
uint64_t fallback_indirect_input = 0, fallback_payload_address = 0, fallback_records_address = 0;
VkBuffer fallback_draw_records = VK_NULL_HANDLE;
uint64_t fallback_draw_offset = 0;   // (MeshCountDraws: the draw commands' place and number, and the pushed draw index)
uint32_t fallback_draw_count = 1, fallback_draw_id = 0;
FallbackBuffers* mesh_batch_slot = nullptr;   // (MeshBatch: no batch here: mesh_indirect_convert and fallback_record end the pass)
bool mesh_batch_owed = false;
bool mesh_batch_holds(VkCommandBuffer) { return false; }
// (MeshProvoking: fallback_record's decision, vk_draw.cpp provoking_fallback: no rotation here, the records area as it is)
struct FallbackRotation {
    VkBuffer list = VK_NULL_HANDLE;
    uint64_t area = 0;
};
FallbackRotation fallback_rotation;
FallbackRotation provoking_fallback(const Program&, const DrawArgs&, const FallbackBuffers& f) { return {VK_NULL_HANDLE, f.area_words}; }
uint32_t mesh_ind_count_word() { return 0; }
namespace Shader::Backend::SPIRV {
constexpr uint32_t MESH_FALLBACK_CAPACITY = 1024, MESH_FALLBACK_DISPATCH_WORD = 5, MESH_FALLBACK_CENSUS_WORD = 8,
                   MESH_FALLBACK_AREA_WORD = 10, MESH_FALLBACK_HEADER_WORDS = 16;
}
// (MeshCountDraws' log-only counters: vk_draw.cpp's MeshTally and the census row, none here)
enum MeshLost : int { kLostRecords, kLostRewrite, kLostDescriptors, kLostBuffers, kLostCompiling, kLostRefused, kLostArena,
                      kLostConverted, kLostBind };
void mesh_lost(MeshLost) {}
struct { std::atomic<int64_t> groups_past{0}; } mesh_tally;
uint64_t mesh_census_row(const Program&) { return 0; }
bool fallback_record_count(VkCommandBuffer, Program&, const DrawArgs&, FallbackBuffers&, const FallbackRotation&) {   // (tests/test_mesh_count_fallback.py's)
    rec("fallback count draw");
    return true;
}
bool bind_descriptors(VkCommandBuffer, VkPipelineBindPoint, const Program&) { rec("bind descriptors"); return true; }
void push_constants(VkCommandBuffer, const Program&, const void*, uint32_t) {
    rec("push constants (indirect input %#llx)", (unsigned long long)fallback_indirect_input);
}
void private_memory_bound(VkPipeline, const Program&, bool, int = -1) {}   // (vk_draw.cpp's RX_VK_LMEM_LOG first binds: log-only)
namespace draw_cut {
std::atomic<int64_t> st_seg_xfer_refused{0};
struct StatsQuery {
    static void gpu_dump(VkCommandBuffer cmd, const NvnState& s, uint64_t prog, bool is_dispatch_dump = false);
    static void copy_args(VkCommandBuffer cmd, const DrawArgs& d, uint32_t index);
    static void copy_watch(VkCommandBuffer cmd, uint32_t index);
};
/* CUT_DRAW_HELPERS */
void end_pass_dump(VkCommandBuffer cmd) {
/* CUT_END_PASS_DUMP */
}
/* CUT_DRAW */
}  // namespace draw_cut

// ---- the cases ----
const VkCommandBuffer kCmd = handle<VkCommandBuffer>(0x99);
struct Counts { int span, take, gather, scatter; };
Counts counts() { return {n_span, n_take, n_gather, n_scatter}; }
void begin_case(bool any) {
    LOG.clear(), pushed.clear(), push_bytes.clear();
    failed_case = false, case_why.clear();
    g_any = any, g_bda = true, span_fail = false, arena_room = true, pass_open = false;
    n_span = n_any = n_take = n_gather = n_scatter = 0;
    gather_cmd = VK_NULL_HANDLE;
    error_lines = 0, last_error.clear();
    pattern(0x5A);
    arena_reset();
    // (every case starts from the same renderer state: a case's log never depends on what an earlier case, which differs
    // between the source and the base, left behind)
    next_buffer = 0x400;
    mesh_ring = VK_NULL_HANDLE, mesh_ring_at = 0;
    mesh_conv_buf = handle<VkBuffer>(0x530), mesh_conv_off = 0;   // (an indirect mesh draw's converted arguments)
    the_state.upload_at = 0;
    for (auto& u : the_state.uploads) u = {};
}
int failures = 0, passes = 0;
void end_case(const char* name, bool common) {
    if (common) {
        EXPECT(n_span == 0 && n_take == 0 && n_gather == 0 && n_scatter == 0);
        for (const std::string& l : LOG) std::printf("COMMON %s | %s\n", name, l.c_str());
    }
    if (failed_case) {
        std::printf("FAIL %s: %s\n", name, case_why.c_str());
        for (const std::string& l : LOG) std::printf("  log: %s\n", l.c_str());
        failures++;
    } else {
        std::printf("CASE %s PASS\n", name);
        passes++;
    }
}
size_t find_line(const std::string& prefix, size_t from = 0) {
    for (size_t i = from; i < LOG.size(); i++)
        if (LOG[i].rfind(prefix, 0) == 0) return i;
    return SIZE_MAX;
}
int count_lines(const std::string& prefix) {
    int n = 0;
    for (const std::string& l : LOG) n += l.rfind(prefix, 0) == 0;
    return n;
}
std::vector<uint8_t> snapshot_dom() { return dom; }
void xfer_json(const char* fmt, ...) {
    char b[1024];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(b, sizeof b, fmt, ap);
    va_end(ap);
    std::printf("XFER %s\n", b);
}
// (the regions of every copy logged since from: [{src, dst, src_off, dst_off, size}], as JSON)
std::string copies_json(size_t from = 0) {
    std::string out = "[";
    unsigned long long s = 0, d = 0;
    for (size_t i = from; i < LOG.size(); i++) {
        if (std::sscanf(LOG[i].c_str(), "copy %llx -> %llx", &s, &d) == 2) continue;
        unsigned long long a = 0, b = 0, n = 0;
        if (LOG[i].rfind("  0x", 0) == 0 || LOG[i].rfind("  0 ", 0) == 0) {
            if (std::sscanf(LOG[i].c_str(), "  %llx -> %llx %llx", &a, &b, &n) == 3) {
                char e[160];
                std::snprintf(e, sizeof e, "%s{\"src\":%llu,\"dst\":%llu,\"src_offset\":%llu,\"dst_offset\":%llu,\"size\":%llu}",
                              out.size() > 1 ? "," : "", s, d, a, b, n);
                out += e;
            }
        }
    }
    return out + "]";
}
std::string op_json(const char* op, size_t from = 0) {   // (fills and updates logged since from)
    std::string out = "[";
    for (size_t i = from; i < LOG.size(); i++) {
        unsigned long long b = 0, o = 0, n = 0;
        unsigned v = 0;
        const std::string pre = std::string(op) + " ";
        if (LOG[i].rfind(pre, 0) != 0) continue;
        const int got = std::sscanf(LOG[i].c_str() + pre.size(), "%llx+%llx %llx = %x", &b, &o, &n, &v);
        if (got < 3) continue;
        char e[160];
        std::snprintf(e, sizeof e, "%s{\"buffer\":%llu,\"offset\":%llu,\"size\":%llu,\"value\":%u}", out.size() > 1 ? "," : "", b, o, n, v);
        out += e;
    }
    return out + "]";
}

void replay_cases() {
    using namespace replay_cut;
    std::vector<uint8_t> data(160 << 10);
    for (size_t i = 0; i < data.size(); i++) data[i] = (uint8_t)(i * 5 + 3);
    // gpu_write, no domain: the pool's bytes as updates; one across a cut, an unaligned one: on the CPU (as B2)
    begin_case(false);
    gpu_write(kCmd, kPool + 0x100, data.data(), 100 << 10);
    gpu_write(kCmd, kPool + 0x40000, data.data(), 6);
    gpu_write(kCmd, kDom + kSeg - 0x20, data.data(), 0x40);
    EXPECT(count_lines("update ") == 2 && count_lines("cpu write ") == 2);
    EXPECT(!std::memcmp(pool.data() + 0x100, data.data(), 100 << 10));
    end_case("replay.gpu_write.common", true);
    // across two cuts: each 64 KiB chunk one update per piece, in order; the bytes exact
    begin_case(true);
    gpu_write(kCmd, kDom + (40 << 10), data.data(), (128 << 10) + 64);
    EXPECT(count_lines("cpu write ") == 0 && count_lines("  INVALID") == 0);
    EXPECT(count_lines("update ") == 5);   // ([40K, 104K) in 2, [104K, 168K) in 2, the last 64 bytes in 1)
    EXPECT(find_line("update 0x100+0xa000 0x6000") != SIZE_MAX && find_line("update 0x101+0 0xa000") != SIZE_MAX);
    EXPECT(find_line("update 0x101+0xa000 0x6000") != SIZE_MAX && find_line("update 0x102+0 0xa000") != SIZE_MAX);
    EXPECT(!std::memcmp(dom.data() + (40 << 10), data.data(), (128 << 10) + 64));
    EXPECT(n_span == 2);
    xfer_json("{\"arm\":\"SX2\",\"kind\":\"update\",\"gpu\":%llu,\"size\":%llu,\"updates\":%s}",
              (unsigned long long)(40 << 10), (unsigned long long)((128 << 10) + 64), op_json("update").c_str());
    {   // (and one across 192K: the probe's second update)
        const size_t at = LOG.size();
        gpu_write(kCmd, kDom + (190 << 10), data.data() + 0x100, 4 << 10);
        EXPECT(find_line("update 0x102+0xf800 0x800", at) != SIZE_MAX && find_line("update 0x103+0 0x800", at) != SIZE_MAX);
        EXPECT(!std::memcmp(dom.data() + (190 << 10), data.data() + 0x100, 4 << 10) && n_span == 3);
        xfer_json("{\"arm\":\"SX2\",\"kind\":\"update\",\"gpu\":%llu,\"size\":%llu,\"updates\":%s}",
                  (unsigned long long)(190 << 10), (unsigned long long)(4 << 10), op_json("update", at).c_str());
    }
    end_case("replay.gpu_write.pieces", false);
    // unaligned across a cut (a piece not 4-aligned): on the CPU, nothing recorded
    begin_case(true);
    gpu_write(kCmd, kDom + kSeg - 2, data.data(), 8);
    gpu_write(kCmd, kDom + kSeg - 3, data.data(), 6);
    EXPECT(count_lines("update ") == 0 && count_lines("cpu write ") == 2);
    EXPECT(!std::memcmp(dom.data() + kSeg - 3, data.data(), 6));
    end_case("replay.gpu_write.unaligned", false);

    auto b2b = [&](uint64_t src, uint64_t dstv, uint64_t size) {
        const nvn_p_copy_bb c{src, dstv, size};
        uint8_t a[sizeof c];
        std::memcpy(a, &c, sizeof c);
        replay_case(kCmd, NOP_COPY_B2B, a, sizeof a, false, false);
    };
    auto clear = [&](uint64_t dstv, uint64_t size, uint32_t value, bool worker) {
        const nvn_p_clear_buf c{dstv, size, value, 0};
        uint8_t a[sizeof c];
        std::memcpy(a, &c, sizeof c);
        replay_case(kCmd, NOP_CLEAR_BUF, a, sizeof a, false, worker);
    };
    // B2B, no domain: pool to pool one region; across a cut: on the CPU (as B2); in one segment: one region
    begin_case(false);
    b2b(kPool + 0x2000, kPool + 0x80000, 0x3000);
    b2b(kDom + (60 << 10), kDom + (186 << 10), 10 << 10);
    b2b(kDom + 0x100, kDom + (130 << 10), 0x800);
    EXPECT(count_lines("copy ") == 2 && count_lines("cpu read ") >= 1 && count_lines("stamp ") == 2);
    end_case("replay.b2b.common", true);
    // [60K, 70K) -> [186K, 196K): exactly 3 regions, one vkCmdCopyBuffer each (three distinct buffer pairs), the bytes exact
    begin_case(true);
    {
        std::vector<uint8_t> want(dom.begin() + (60 << 10), dom.begin() + (70 << 10));
        const size_t at = LOG.size();
        b2b(kDom + (60 << 10), kDom + (186 << 10), 10 << 10);
        EXPECT(count_lines("copy ") == 3 && count_lines("cpu ") == 0);
        EXPECT(find_line("copy 0x100 -> 0x102, 1 regions") != SIZE_MAX && find_line("  0xf000 -> 0xe800 0x1000") != SIZE_MAX);
        EXPECT(find_line("copy 0x101 -> 0x102, 1 regions") != SIZE_MAX && find_line("  0 -> 0xf800 0x800") != SIZE_MAX);
        EXPECT(find_line("copy 0x101 -> 0x103, 1 regions") != SIZE_MAX && find_line("  0x800 -> 0 0x1000") != SIZE_MAX);
        EXPECT(!std::memcmp(dom.data() + (186 << 10), want.data(), want.size()));
        EXPECT(find_line("stamp ") != SIZE_MAX && LOG[find_line("stamp ")] == "stamp " +
               [&] { char b[64]; std::snprintf(b, sizeof b, "%#llx +%#llx", (unsigned long long)guest_of(kDom + (186 << 10)), 10ull << 10); return std::string(b); }());
        // (the order: the pass ended, a full barrier, the copies, a full barrier)
        const size_t e = find_line("end_pass", at), f1 = find_line("full_barrier", at), c1 = find_line("copy ", at), f2 = find_line("full_barrier", c1);
        EXPECT(e < f1 && f1 < c1 && c1 < f2 && f2 != SIZE_MAX);
        xfer_json("{\"arm\":\"SX1\",\"kind\":\"b2b\",\"src\":%llu,\"dst\":%llu,\"size\":%llu,\"copies\":%s}", (unsigned long long)(60 << 10),
                  (unsigned long long)(186 << 10), (unsigned long long)(10 << 10), copies_json(at).c_str());
    }
    end_case("replay.b2b.regions", false);
    // one side whole (the pool), the other across a cut: 2 regions
    begin_case(true);
    b2b(kPool + 0x10000, kDom + (126 << 10), 8 << 10);
    EXPECT(count_lines("copy ") == 2 && count_lines("cpu ") == 0);
    EXPECT(!std::memcmp(dom.data() + (126 << 10), pool.data() + 0x10000, 8 << 10));
    end_case("replay.b2b.one_side", false);
    // same-buffer overlap, both in one segment: one region, exactly as today (no span path)
    begin_case(true);
    b2b(kDom + (10 << 10), kDom + (12 << 10), 10 << 10);
    EXPECT(count_lines("copy ") == 1 && n_span == 0 && find_line("copy 0x100 -> 0x100, 1 regions") != SIZE_MAX);
    end_case("replay.b2b.same_buffer_overlap", false);
    // a side in no live import: on the CPU, as before
    begin_case(true);
    span_fail = true;
    b2b(kDom + (60 << 10), kDom + (186 << 10), 10 << 10);
    EXPECT(count_lines("copy ") == 0 && count_lines("cpu read ") >= 1);
    end_case("replay.b2b.not_imported", false);

    // CLEAR_BUF, no domain: in the pool a fill; across a cut on the CPU (as B2)
    begin_case(false);
    clear(kPool + 0x400, 0x1000, 0x11223344u, false);
    clear(kDom + (120 << 10), 16 << 10, 0x55667788u, false);
    EXPECT(count_lines("fill ") == 1 && count_lines("cpu write ") >= 1);
    end_case("replay.clear.common", true);
    // across 128K: one fill per piece, the bytes exact, the stamp over the whole destination
    begin_case(true);
    {
        const size_t at = LOG.size();
        clear(kDom + (120 << 10), 16 << 10, 0x55667788u, false);
        EXPECT(count_lines("fill ") == 2 && count_lines("cpu write ") == 0 && count_lines("stamp ") == 1);
        EXPECT(find_line("fill 0x101+0xe000 0x2000 = 0x55667788") != SIZE_MAX && find_line("fill 0x102+0 0x2000 = 0x55667788") != SIZE_MAX);
        bool all = true;
        for (uint64_t i = 120 << 10; i < (136 << 10); i += 4) {
            uint32_t w;
            std::memcpy(&w, dom.data() + i, 4);
            all &= w == 0x55667788u;
        }
        EXPECT(all);
        xfer_json("{\"arm\":\"SX2\",\"kind\":\"fill\",\"gpu\":%llu,\"size\":%llu,\"value\":%u,\"fills\":%s}", (unsigned long long)(120 << 10),
                  (unsigned long long)(16 << 10), 0x55667788u, op_json("fill", at).c_str());
    }
    end_case("replay.clear.pieces", false);
    // a small (in-stream) clear across a cut: the CPU's write in stream order, the GPU's per piece, no stamp
    begin_case(true);
    clear(kDom + 2 * kSeg - 128, 256, 0x01020304u, false);
    EXPECT(count_lines("cpu write ") == 1 && count_lines("fill ") == 2 && count_lines("stamp ") == 0);
    end_case("replay.clear.in_stream", false);
    // unaligned across a cut: on the CPU, as before
    begin_case(true);
    clear(kDom + kSeg - 6, 0x1000, 0x0A0B0C0Du, false);
    EXPECT(count_lines("fill ") == 0 && count_lines("cpu write ") >= 1);
    end_case("replay.clear.unaligned", false);
}

void unswizzle_cases() {
    using namespace texture_cut;
    dev.props.limits.minStorageBufferOffsetAlignment = 64;
    auto make = [](uint64_t gpu) {
        Texture t;
        t.gpu = gpu, t.levels = 2, t.layers = 1, t.L.layer_size = 0x10000;
        geo = {{0, 256, 64, 1, 256, 64, 1, 3, 0, 0x8000}, {0x8000, 128, 32, 1, 128, 32, 1, 3, 0, 0x4000}};
        return t;
    };
    // no domain: the source bound whole (the pool): the descriptors on it; one across a cut: not for the GPU (as B2)
    begin_case(false);
    {
        Texture t = make(kPool + 0x40000);
        EXPECT(upload_unswizzle_gpu(t, 0xC000, nullptr));
        Texture u = make(kDom + (100 << 10));
        EXPECT(!upload_unswizzle_gpu(u, 0xC000, nullptr));
        EXPECT(pushed.size() == 2 && H(pushed[0].buffer) == kPoolBuf);
    }
    end_case("unswizzle.common", true);
    // across 128K: gathered into the arena in the upload command buffer, before the dispatches, at the storage alignment;
    // each level's descriptor on the arena (its offset + the level's), reading the guest's bytes
    begin_case(true);
    {
        Texture t = make(kDom + (100 << 10));
        EXPECT(upload_unswizzle_gpu(t, 0xC000, nullptr));
        const size_t take = find_line("arena take 0xc000 align 64"), up = find_line("upload_cmd"), g = find_line("gather "),
                     d = find_line("dispatch ");
        EXPECT(take != SIZE_MAX && take < up && up < g && g < d);
        EXPECT(gather_cmd == kUpload && find_line("full_barrier", g) < d);
        EXPECT(pushed.size() == 2 && H(pushed[0].buffer) == kArenaBuf && H(pushed[1].buffer) == kArenaBuf);
        if (pushed.size() == 2) {   // (the base pushes nothing here: the checks below would read past it)
            EXPECT(pushed[0].offset % 64 == 0 && pushed[1].offset == pushed[0].offset + 0x8000);
            EXPECT(pushed[0].range == 0xC000 && pushed[1].range == 0x4000);
            EXPECT(H(pushed[0].buffer) == kArenaBuf &&
                   !std::memcmp(bytes_of(pushed[0].buffer, pushed[0].offset, 0xC000), dom.data() + (100 << 10), 0xC000));
            xfer_json("{\"arm\":\"SX5\",\"kind\":\"unswizzle\",\"gpu\":%llu,\"size\":%llu,\"align\":64,\"arena_offset\":%llu}",
                      (unsigned long long)(100 << 10), 0xC000ull, (unsigned long long)pushed[0].offset);
        }
        EXPECT(n_span == 1 && find_line("span 0x1000019000 +0xc000") != SIZE_MAX && find_line("span_bind") == SIZE_MAX);
    }
    end_case("unswizzle.gather", false);
    // no room in the arena: refused loudly, the texture goes the CPU's way, nothing recorded
    begin_case(true);
    {
        arena_room = false;
        Texture t = make(kDom + (100 << 10));
        EXPECT(!upload_unswizzle_gpu(t, 0xC000, nullptr));
        EXPECT(error_lines == 1 && count_lines("gather ") == 0 && count_lines("dispatch ") == 0 && count_lines("upload_cmd") == 0);
    }
    end_case("unswizzle.refused", false);
}

void actor_cases() {
    using namespace temporal_cut;
    auto setup = [](uint64_t bones, uint64_t object, uint64_t vbuf, uint64_t ibuf) {
        State& s = st();
        s.skins.clear(), s.poses.clear();
        s.pose_at = 0, s.last_frame = 3, s.actor_skipped = 0;
        s.pose_buffers[0] = {}, s.pose_buffers[1] = {};
        State::Skin k;
        k.k.depth = reinterpret_cast<const Texture*>(0x1234);
        k.k.bones = bones, k.k.object = object, k.k.vbuf = vbuf, k.k.vsize = 0x3000, k.k.stride = 16;
        k.k.ibuf = ibuf, k.k.itype = 1, k.k.count = 0x600, k.k.sets = 1;
        k.key = 0xAB, k.nbones = 40;
        s.skins.push_back(k);
        s.poses[0xAB] = {0, 40, 3};   // (the frame before's pose, as actor_motion left it)
        Camera c;
        c.depth = const_cast<Texture*>(k.k.depth);
        return c;
    };
    auto pushed_actor = []() {
        ActorPush a{};
        for (const auto& b : push_bytes)
            if (b.size() == sizeof a) std::memcpy(&a, b.data(), sizeof a);
        return a;
    };
    const float before[16] = {};
    // no domain: every read bound whole: two copies, the draw at the buffers' addresses; one across a cut: skipped (as B2)
    begin_case(false);
    {
        Camera c = setup(kPool + 0x1000, kPool + 0x8000, kPool + 0x20000, kPool + 0x40000);
        EXPECT(actor_motion(kRec, c, before, 640, 360, VK_NULL_HANDLE, true) == 1);
        const ActorPush a = pushed_actor();
        EXPECT(a.vertices == 0x50000000ull + 0x20000 + kPoolBase && count_lines("draw ") == 1);
        Camera d = setup(kDom + kSeg - 0x100, kPool + 0x8000, kPool + 0x20000, kPool + 0x40000);
        EXPECT(actor_motion(kRec, d, before, 640, 360, VK_NULL_HANDLE, true) == 0);
    }
    end_case("actor.common", true);
    // bones across 64K: a copy per piece into the pose buffer; vertices across 128K and indices across 192K: each gathered into
    // the arena before the actor pass opens, and drawn from the arena's addresses
    begin_case(true);
    {
        Camera c = setup(kDom + kSeg - 0x100, kPool + 0x8000, kDom + 2 * kSeg - 0x1000, kDom + 3 * kSeg - 0x400);
        EXPECT(actor_motion(kRec, c, before, 640, 360, VK_NULL_HANDLE, true) == 1);
        const State& s = st();
        const std::vector<uint8_t>& pose = mem[H(s.pose_buffers[0].buffer)];
        EXPECT(!std::memcmp(pose.data(), pool.data() + 0x8000 + 0x40, 12));
        EXPECT(!std::memcmp(pose.data() + 16, dom.data() + kSeg - 0x100, 40 * 48));
        EXPECT(count_lines("copy 0x100 -> ") == 1 && count_lines("copy 0x101 -> ") == 1);
        const ActorPush a = pushed_actor();
        const size_t g1 = find_line("gather 0x100001f000"), g2 = find_line("gather 0x100002fc00"), br = find_line("begin rendering");
        EXPECT(g1 != SIZE_MAX && g2 != SIZE_MAX && g1 < br && g2 < br && find_line("full_barrier", g2) < br);
        EXPECT(a.vertices >= 0xF0000000ull && a.indices >= 0xF0000000ull && a.vertices % 16 == 0 && a.first == 0);
        EXPECT(in_arena(a.vertices, 0x3000) &&
               !std::memcmp(arena_at(a.vertices, 0x3000), dom.data() + 2 * kSeg - 0x1000, 0x3000));
        EXPECT(in_arena(a.indices, 0xC00) && !std::memcmp(arena_at(a.indices, 0xC00), dom.data() + 3 * kSeg - 0x400, 0xC00));
        EXPECT(count_lines("draw ") == 1 && s.actor_skipped == 0);
        xfer_json("{\"arm\":\"SX6\",\"kind\":\"actor\",\"vertices\":%llu,\"vertex_bytes\":%u,\"indices\":%llu,\"index_bytes\":%u,"
                  "\"stride\":16,\"itype\":1,\"count\":%u}", (unsigned long long)(2 * kSeg - 0x1000), 0x3000u,
                  (unsigned long long)(3 * kSeg - 0x400), 0xC00u, 0x600u);
    }
    end_case("actor.pieces", false);
    // no room for the vertices: refused loudly, the draw skipped
    begin_case(true);
    {
        Camera c = setup(kPool + 0x1000, kPool + 0x8000, kDom + 2 * kSeg - 0x1000, kPool + 0x40000);
        arena_room = false;
        EXPECT(actor_motion(kRec, c, before, 640, 360, VK_NULL_HANDLE, true) == 0);
        EXPECT(error_lines == 1 && count_lines("draw ") == 0 && st().actor_skipped == 1);
    }
    end_case("actor.refused", false);
}

void draw_cases() {
    using namespace draw_cut;
    // the frame dump's mesh arguments: bound whole one dump; across 64K a dump per piece (no domain: none, as B2)
    begin_case(false);
    dump_on_flag = true;
    dump_list = {{0x11, kPool + 0x200}, {0x22, kDom + kSeg - 8}};
    end_pass_dump(kCmd);
    EXPECT(count_lines("dump ") == 1 && dump_list.empty());
    end_case("draw.dump.common", true);
    begin_case(true);
    dump_list = {{0x22, kDom + kSeg - 8}};
    end_pass_dump(kCmd);
    EXPECT(count_lines("dump ") == 2 && find_line("dump 0x100+0xfff8 0x8") != SIZE_MAX && find_line("dump 0x101+0 0x8") != SIZE_MAX);
    end_case("draw.dump.pieces", false);
    dump_on_flag = false;

    // the statistics' watch words, buffers and arguments, as the GPU holds them: a copy per piece, the bytes exact
    mem[H(stats_watch)].assign(64 * kWatchMax * 16, 0);
    mem[H(stats_args)].assign(64 * 32, 0);
    mem[H(stats_gpu)].assign((uint64_t)kGpuDumpSlot * kGpuDumpSlots, 0);
    begin_case(false);
    watch_list = {kPool + 0x300, kDom + 2 * kSeg - 4};
    StatsQuery::copy_watch(kCmd, 2);
    DrawArgs d;
    d.indirect = kPool + 0x500, d.count_addr = kPool + 0x600;
    StatsQuery::copy_args(kCmd, d, 3);
    d.indirect = kDom + kSeg - 8;
    StatsQuery::copy_args(kCmd, d, 4);
    EXPECT(count_lines("copy ") == 3);
    end_case("draw.stats.common", true);
    begin_case(true);
    {
        const size_t at = LOG.size();
        watch_list = {kDom + 2 * kSeg - 4};
        StatsQuery::copy_watch(kCmd, 2);
        EXPECT(!std::memcmp(mem[H(stats_watch)].data() + (2 * kWatchMax) * 16, dom.data() + 2 * kSeg - 4, 16));
        DrawArgs e;
        e.indirect = kDom + kSeg - 8, e.count_addr = kDom + 3 * kSeg - 2;
        StatsQuery::copy_args(kCmd, e, 4);
        EXPECT(!std::memcmp(mem[H(stats_args)].data() + 4 * 32, dom.data() + kSeg - 8, 16));
        EXPECT(!std::memcmp(mem[H(stats_args)].data() + 4 * 32 + 16, dom.data() + 3 * kSeg - 2, 4));
        EXPECT(count_lines("copy ") == 6 && stats_meta[4].args_vkbuf == kSegBuf && stats_meta[4].args_vkoff == kSeg - 8);
        xfer_json("{\"arm\":\"SX7\",\"kind\":\"stats\",\"watch\":%llu,\"args\":%llu,\"count\":%llu,\"copies\":%s}",
                  (unsigned long long)(2 * kSeg - 4), (unsigned long long)(kSeg - 8), (unsigned long long)(3 * kSeg - 2),
                  copies_json(at).c_str());
        NvnState s;
        s.ssbo[7][0] = {7, 0, kDom + 3 * kSeg - 0x20, 0x40};
        stats_gpu_recs.clear();
        StatsQuery::gpu_dump(kCmd, s, 0x77, false);
        EXPECT(stats_gpu_recs.size() == 1 && stats_gpu_recs[0].bytes == 0x40);
        EXPECT(!std::memcmp(mem[H(stats_gpu)].data(), dom.data() + 3 * kSeg - 0x20, 0x40));
    }
    end_case("draw.stats.pieces", false);

    // the mesh-indirect convert: each record's count word from the piece holding it, into the ring as {count, 1, 1}
    begin_case(false);
    {
        DrawArgs m;
        m.mesh = true, m.indirect = kPool + 0x700, m.max = 10, m.stride = 8;
        EXPECT(mesh_indirect_convert(kCmd, m));
        EXPECT(count_lines("copy ") == 1 && find_line("copy 0x50 -> ") != SIZE_MAX);
        m.indirect = kDom + kSeg - 40;
        EXPECT(!mesh_indirect_convert(kCmd, m));
    }
    end_case("draw.mesh_convert.common", true);
    begin_case(true);
    {
        DrawArgs m;
        m.mesh = true, m.indirect = kDom + kSeg - 40, m.max = 10, m.stride = 8;
        EXPECT(mesh_indirect_convert(kCmd, m));
        EXPECT(count_lines("copy 0x100 -> ") == 1 && count_lines("copy 0x101 -> ") == 1);
        bool ok = mesh_ring != VK_NULL_HANDLE && mesh_conv_buf == mesh_ring;
        for (uint32_t i = 0; i < 10 && ok; i++) {
            uint32_t got[3], want;
            std::memcpy(got, bytes_of(mesh_ring, mesh_conv_off + i * 12, 12), 12);
            std::memcpy(&want, dom.data() + kSeg - 40 + i * 8, 4);
            ok = got[0] == want && got[1] == 1 && got[2] == 1;
        }
        EXPECT(ok);
    }
    end_case("draw.mesh_convert.pieces", false);

    // the mesh fallback's indirect input: across 64K, 8 bytes gathered into the arena once the pass has ended, before the
    // barrier ahead of the dispatches, and the shader given the arena's address
    Program p;
    p.fallback_task = true, p.fallback_task_threads = 4;
    p.stages = {Stage{}, Stage{}};
    p.fallback_compute = {handle<VkPipeline>(0x51), handle<VkPipeline>(0x52)};
    fb_buffers.records = handle<VkBuffer>(0x520);
    mem[0x520].assign(4096, 0);
    desc_writer.prog = &p;
    begin_case(false);
    {
        DrawArgs f;
        f.mesh = true, f.indirect = kPool + 0x900;
        EXPECT(fallback_record(kCmd, p, f));
        EXPECT(fallback_indirect_input == 0x50000000ull + 0x900 + kPoolBase);
    }
    end_case("draw.fallback.common", true);
    begin_case(true);
    {
        DrawArgs f;
        f.mesh = true, f.indirect = kDom + kSeg - 4;
        pass_open = true;
        EXPECT(fallback_record(kCmd, p, f));
        const size_t e = find_line("end_pass"), b1 = find_line("full_barrier"), g = find_line("gather 0x100000fffc +0x8"),
                     b2 = find_line("full_barrier", g), ds = find_line("dispatch");
        EXPECT(e < b1 && b1 < g && g < b2 && b2 < ds && ds != SIZE_MAX);
        EXPECT(find_line("arena take 0x8 align 16") != SIZE_MAX && fallback_indirect_input >= 0xF0000000ull);
        EXPECT(in_arena(fallback_indirect_input, 8) && !std::memcmp(arena_at(fallback_indirect_input, 8), dom.data() + kSeg - 4, 8));
    }
    end_case("draw.fallback.gather", false);
    begin_case(true);
    {
        DrawArgs f;
        f.mesh = true, f.indirect = kDom + kSeg - 4;
        arena_room = false;
        EXPECT(!fallback_record(kCmd, p, f));
        EXPECT(error_lines == 1 && count_lines("dispatch") == 0);
    }
    end_case("draw.fallback.refused", false);
}

// ---- span_xfer.h's arithmetic, against brute force over every small piece layout ----
struct TPiece { uint64_t buffer, offset, size; };
struct TSpan {
    uint32_t count = 0;
    TPiece p[4];
    const TPiece& at(uint32_t i) const { return p[i]; }
};
std::vector<TSpan> layouts(uint32_t most, uint64_t largest, bool shared) {   // (every list of 1..most pieces of 1..largest bytes)
    std::vector<TSpan> out;
    for (uint32_t n = 1; n <= most; n++) {
        std::vector<uint64_t> s(n, 1);
        for (;;) {
            TSpan t;
            t.count = n;
            for (uint32_t i = 0; i < n; i++)   // (offsets as a piece has them: piece 0 anywhere, later ones at 0)
                t.p[i] = {shared && i == n - 1 ? 0x10u : 0x10u + i, i ? 0 : 3 + s[i], s[i]};
            out.push_back(t);
            uint32_t k = 0;
            while (k < n && ++s[k] > largest) s[k++] = 1;
            if (k == n) break;
        }
    }
    return out;
}
// (byte i of a span: its piece and its offset in that piece's buffer)
std::pair<uint32_t, uint64_t> where(const TSpan& s, uint64_t i) {
    for (uint32_t k = 0; k < s.count; k++) {
        if (i < s.p[k].size) return {k, s.p[k].offset + i};
        i -= s.p[k].size;
    }
    return {UINT32_MAX, 0};
}
uint64_t total_of(const TSpan& s) {
    uint64_t t = 0;
    for (uint32_t k = 0; k < s.count; k++) t += s.p[k].size;
    return t;
}
void helper_cases() {
    begin_case(false);
#if __has_include("span_xfer.h")
    const std::vector<TSpan> small = layouts(4, 5, false), pairs = layouts(3, 4, true);
    uint64_t checked = 0;
    for (const TSpan& s : small) {   // split: every [at, at + n) inside, parts adjacent, each byte where brute force puts it
        const uint64_t t = total_of(s);
        for (uint64_t at = 0; at <= t + 1; at++)
            for (uint64_t n = 0; n <= t + 1; n++) {
                uint64_t next = 0;
                bool exact = true;
                const bool ok = span_xfer::split(s, at, n, [&](uint32_t i, const TPiece& q, uint64_t off, uint64_t from, uint64_t bytes) {
                    exact &= from == next && bytes > 0 && &q == &s.p[i];
                    for (uint64_t b = 0; b < bytes; b++) exact &= where(s, at + from + b) == std::make_pair(i, off + b);
                    next = from + bytes;
                });
                EXPECT(ok == (n > 0 && at + n <= t));
                EXPECT(!ok || (exact && next == n));
                checked++;
            }
        for (uint64_t a = 1; a <= 16; a <<= 1) {   // aligned: brute force
            bool want = true;
            for (uint32_t k = 0; k < s.count; k++) want &= s.p[k].offset % a == 0 && s.p[k].size % a == 0;
            EXPECT(span_xfer::aligned(s, a) == want);
        }
    }
    std::vector<span_xfer::Region> rs;
    for (const TSpan& a : pairs)   // regions: each byte at both sides' places, cut at every boundary of either, nowhere else
        for (const TSpan& b : pairs) {
            const uint64_t ta = total_of(a), tb = total_of(b);
            for (uint64_t size = 0; size <= std::max(ta, tb) + 1; size++) {
                const bool ok = span_xfer::regions(a, b, size, rs);
                EXPECT(ok == (size > 0 && size <= ta && size <= tb));
                if (!ok) {
                    EXPECT(rs.empty());
                    continue;
                }
                uint64_t i = 0;
                for (size_t r = 0; r < rs.size(); r++) {
                    for (uint64_t k = 0; k < rs[r].size; k++, i++) {
                        EXPECT(where(a, i) == std::make_pair(rs[r].a, rs[r].a_offset + k));
                        EXPECT(where(b, i) == std::make_pair(rs[r].b, rs[r].b_offset + k));
                    }
                    // (it ends at a boundary of either side, or at the end)
                    EXPECT(i == size || where(a, i).first != rs[r].a || where(b, i).first != rs[r].b);
                }
                EXPECT(i == size);
                // groups: every region once, each (a buffer, b buffer) pair once, in first-met order, regions in order
                std::vector<std::pair<uint64_t, uint64_t>> seen;
                size_t got = 0;
                span_xfer::groups<VkBufferCopy>(a, b, rs, [&](uint64_t ab, uint64_t bb, const VkBufferCopy* c, uint32_t n) {
                    EXPECT(std::find(seen.begin(), seen.end(), std::make_pair(ab, bb)) == seen.end());
                    seen.push_back({ab, bb});
                    size_t prev = SIZE_MAX;
                    for (uint32_t k = 0; k < n; k++) {
                        size_t r = 0;
                        while (r < rs.size() && !(rs[r].a_offset == c[k].srcOffset && rs[r].b_offset == c[k].dstOffset &&
                                                  rs[r].size == c[k].size && a.at(rs[r].a).buffer == ab && b.at(rs[r].b).buffer == bb))
                            r++;
                        EXPECT(r < rs.size() && (prev == SIZE_MAX || r > prev));
                        prev = r;
                    }
                    got += n;
                });
                EXPECT(got == rs.size());
                checked++;
            }
        }
    for (uint64_t block = 1; block <= 16; block++)   // block_at: the least at, brute force
        for (uint64_t off = 0; off < 200; off++) {
            uint64_t want = 0;
            while ((off + want) % block) want++;
            EXPECT(span_xfer::block_at(off, block) == want);
        }
    std::printf("HELPERS checked=%llu\n", (unsigned long long)checked);
#else
    const bool has_span_xfer_h = false;   // (the source has no span_xfer.h)
    EXPECT(has_span_xfer_h);
#endif
    end_case("span_xfer.helpers", false);
}

int main() {
    replay_cases();
    unswizzle_cases();
    actor_cases();
    draw_cases();
    helper_cases();
    std::printf("SUMMARY passed=%d failed=%d\n", passes, failures);
    return failures ? 1 : 0;
}
