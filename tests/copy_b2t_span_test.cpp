// vk_xfer.cpp copy_b2t (buffer <-> texture copies) on a recording model whose buffer side may lie across a segment's cut
// (tests/test_vulkan_copy_span.py cuts copy_b2t, buffer_side and their helpers out of the source and inserts them below).
//
// The model: one segmented domain of 256 KiB at kDom, cut at 64, 128 and 192 KiB, each segment its own buffer; SegBind's arena
// as its contract says (vk_internal.h SegArena); one 2D image level of w x h texels. Every command is logged and executed on the
// bytes: a B2T must fill the image with the guest's texels as the copy's rows lay them out; a T2B must write the texels into the
// guest's bytes and leave every other byte of the span (row padding) as the guest had it, writing back every byte of the span.
// Cases print "CASE <name> PASS" or "FAIL <name>: why"; the common ones (no domain) print their log as "COMMON <name> | <line>";
// "B2T {...}" lines are the GPU probe's input.
#define VK_NO_PROTOTYPES
#include <vulkan/vulkan_core.h>
#include <algorithm>
#include <atomic>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <optional>
#include <string>
#include <vector>
#if __has_include("span_xfer.h")
#include "span_xfer.h"
#endif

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
int error_lines = 0;
void logf(const char*, ...) {}
enum LogLevel : int { log_error, log_warn, log_info, log_debug, log_trace };
void logf_at(LogLevel level, const char*, ...) {
    if (level == log_error) error_lines++;
}

/* INTERNAL_TYPES */

// ---- memory: the domain's segments and the arena ----
constexpr uint64_t kDom = 0x1000000000ull, kDomSize = 256 << 10, kSeg = 64 << 10, kSegBuf = 0x100, kArenaBuf = 0x900;
std::vector<uint8_t> dom(kDomSize), arena(1 << 20), scattered(kDomSize);
uint8_t* bytes_of(VkBuffer b, uint64_t off, uint64_t n) {
    const uint64_t h = H(b);
    if (h >= kSegBuf && h < kSegBuf + 4 && off + n <= kSeg) return dom.data() + (h - kSegBuf) * kSeg + off;
    if (h == kArenaBuf && off + n <= arena.size()) return arena.data() + off;
    std::fprintf(stderr, "buffer %#llx: [%llu, +%llu) not in it\n", (unsigned long long)h, (unsigned long long)off, (unsigned long long)n);
    std::exit(2);
}

// ---- SegMem and the arena (vk_internal.h) ----
bool g_any = false, span_fail = false, arena_room = true, pass_open = false;
int n_span = 0, n_take = 0, n_gather = 0, n_scatter = 0;
uint64_t arena_used = 0;
BufferRef one(uint64_t gpu, uint64_t size) {
    if (!size || gpu < kDom || gpu + size > kDom + kDomSize) return {};
    const uint32_t k = (uint32_t)((gpu - kDom) / kSeg);
    if ((gpu + size - 1 - kDom) / kSeg != k) return {};
    return {handle<VkBuffer>(kSegBuf + k), gpu - kDom - k * kSeg, size, 0};
}
BufferRef gpu_buffer_bind(uint64_t gpu, uint64_t size, bool written) {
    rec("bind %#llx +%#llx%s", (unsigned long long)gpu, (unsigned long long)size, written ? " written" : "");
    return one(gpu, size);
}
bool gpu_span_any() { return g_any; }
SpanRef gpu_span_bind(uint64_t gpu, uint64_t size, bool written) {
    n_span++;
    rec("span_bind %#llx +%#llx%s", (unsigned long long)gpu, (unsigned long long)size, written ? " written" : "");
    SpanRef s;
    s.guest = gpu, s.size = size;
    if (span_fail || !size || gpu < kDom || gpu + size > kDom + kDomSize) return s;
    for (uint64_t a = gpu; a < gpu + size;) {
        const uint32_t k = (uint32_t)((a - kDom) / kSeg);
        const uint64_t end = std::min(gpu + size, kDom + (k + 1) * kSeg), off = a - kDom - k * kSeg;
        s.push({handle<VkBuffer>(kSegBuf + k), off, end - a, 0xA0000000ull + k * 0x10000000ull + off, a});
        a = end;
    }
    return s;
}
SegArenaRef seg_arena_take(uint64_t n, uint64_t align) {
    n_take++;
    rec("arena take %#llx align %llu", (unsigned long long)n, (unsigned long long)align);
    if (!arena_room || !n || (align & (align - 1))) return {};
    const uint64_t at = (arena_used + align - 1) & ~(align - 1);
    arena_used = at + n;
    return {handle<VkBuffer>(kArenaBuf), at, n, 0xF0000000ull + at};
}
void seg_gather(VkCommandBuffer, const SpanRef& src, const SegArenaRef& dst, uint64_t at) {
    n_gather++;
    rec("gather %#llx +%#llx -> arena %#llx (%u pieces)", (unsigned long long)src.guest, (unsigned long long)src.size,
        (unsigned long long)(dst.offset + at), src.count);
    EXPECT(!pass_open && at + src.size <= dst.size);
    uint64_t sum = 0;
    for (uint32_t i = 0; i < src.count; i++) {
        const SpanPiece& q = src.at(i);
        std::memcpy(bytes_of(dst.buffer, dst.offset + at + sum, q.size), bytes_of(q.buffer, q.offset, q.size), q.size);
        sum += q.size;
    }
    EXPECT(sum == src.size);
}
void seg_scatter(VkCommandBuffer, const SegArenaRef& src, uint64_t at, const SpanRef& dst) {
    n_scatter++;
    rec("scatter arena %#llx -> %#llx +%#llx (%u pieces)", (unsigned long long)(src.offset + at), (unsigned long long)dst.guest,
        (unsigned long long)dst.size, dst.count);
    EXPECT(!pass_open && at + dst.size <= src.size);
    uint64_t sum = 0;
    for (uint32_t i = 0; i < dst.count; i++) {
        const SpanPiece& q = dst.at(i);
        std::memcpy(bytes_of(q.buffer, q.offset, q.size), bytes_of(src.buffer, src.offset + at + sum, q.size), q.size);
        for (uint64_t k = 0; k < q.size; k++) scattered[q.guest - kDom + k]++;
        sum += q.size;
    }
}

// ---- the texture side ----
typedef struct { int xoffset, yoffset, zoffset, width, height, depth; } NVNcopyRegion;
struct nvn_tex { int id; uint64_t gpu; };
struct nvn_view { int level, layer; };
typedef struct { uint64_t buf; const nvn_tex* tex; nvn_view view; uint8_t has_view; NVNcopyRegion r; int32_t flags; } nvn_p_copy_bt;
struct NvnState { int64_t copy_stride = 0; };
struct Texture {
    bool astc = false;
    VkImageAspectFlags aspect = VK_IMAGE_ASPECT_COLOR_BIT;
    VkImage image = handle<VkImage>(0x700);
    uint32_t w = 0, h = 0, bpb = 4;
    std::vector<uint8_t> texels;
};
Texture tex;
const nvn_tex the_nvn_tex{1, 0x3000000000ull};
struct FormatInfo { bool astc; };
FormatInfo vk_format(int) { return {false}; }
int view_nvn_format(const nvn_tex*, const nvn_view*) { return 0; }
unsigned view_level(const nvn_view*) { return 0; }
unsigned view_layer(const nvn_view*) { return 0; }
Texture* texture_get(const nvn_tex*, bool) { return &tex; }
void log_big_copy(const char*, const Texture*, uint32_t, uint32_t, int, int, uint32_t, uint32_t, uint64_t) {}
bool texels_fit(const nvn_tex*, const NVNcopyRegion*, uint64_t, uint64_t) { return true; }
void texture_read_texels(const nvn_tex*, unsigned, unsigned, const NVNcopyRegion*, uint8_t*, uint64_t, uint64_t, bool) {
    rec("texels on the CPU");
}
struct HostApi {
    uint8_t* (*gpu_ptr)(uint64_t gpu, uint64_t* avail);
    uint64_t (*gpu_guest)(uint64_t gpu);
};
const HostApi host_api{[](uint64_t, uint64_t* avail) -> uint8_t* { *avail = 0; return nullptr; },
                       [](uint64_t gpu) -> uint64_t { return gpu ^ 0x40000000000ull; }};
const HostApi* host = &host_api;
bool memory_admission_on() { return true; }
VkCommandBuffer replay_admit(VkCommandBuffer cmd, const BufferDemand* d, size_t n) {
    for (size_t i = 0; i < n; i++)
        rec("admit %#llx +%#llx%s", (unsigned long long)d[i].gpu, (unsigned long long)d[i].size, d[i].written ? " written" : "");
    return cmd;
}
std::string last_warn;
void warn(int, const char* what) { rec("warn %s", what), last_warn = what; }
void end_pass(VkCommandBuffer) { rec("end_pass"), pass_open = false; }
struct GprofSpan {
    int items = 1;
    uint64_t bytes = 0;
    GprofSpan(VkCommandBuffer, const char* l) { rec("span '%s'", l); }
};
void full_barrier(VkCommandBuffer, const char* = "barrier (other)") { rec("full_barrier"); }
void texture_written(Texture*, const char* why) { rec("texture written (%s)", why); }
void memory_stamp_gpu(uint64_t guest, uint64_t size) { rec("stamp %#llx +%#llx", (unsigned long long)guest, (unsigned long long)size); }
void texture_gpu_wrote(uint64_t gpu, uint64_t size) { rec("gpu wrote %#llx +%#llx", (unsigned long long)gpu, (unsigned long long)size); }
uint64_t pitch_of(const VkBufferImageCopy& c) { return (uint64_t)(c.bufferRowLength ? c.bufferRowLength : c.imageExtent.width) * tex.bpb; }
std::vector<VkBufferImageCopy> copies;
void vkCmdCopyBufferToImage(VkCommandBuffer, VkBuffer b, VkImage, VkImageLayout, uint32_t n, const VkBufferImageCopy* c) {
    rec("copy buffer %#llx+%#llx -> image (row %u, height %u, %ux%u at %d,%d)", H(b), (unsigned long long)c->bufferOffset,
        c->bufferRowLength, c->bufferImageHeight, c->imageExtent.width, c->imageExtent.height, c->imageOffset.x, c->imageOffset.y);
    EXPECT(n == 1 && c->bufferOffset % tex.bpb == 0);
    copies.push_back(*c);
    for (uint32_t y = 0; y < c->imageExtent.height; y++)
        std::memcpy(tex.texels.data() + (((uint64_t)c->imageOffset.y + y) * tex.w + c->imageOffset.x) * tex.bpb,
                    bytes_of(b, c->bufferOffset + y * pitch_of(*c), (uint64_t)c->imageExtent.width * tex.bpb), (uint64_t)c->imageExtent.width * tex.bpb);
}
void vkCmdCopyImageToBuffer(VkCommandBuffer, VkImage, VkImageLayout, VkBuffer b, uint32_t n, const VkBufferImageCopy* c) {
    rec("copy image -> buffer %#llx+%#llx (row %u, height %u, %ux%u at %d,%d)", H(b), (unsigned long long)c->bufferOffset,
        c->bufferRowLength, c->bufferImageHeight, c->imageExtent.width, c->imageExtent.height, c->imageOffset.x, c->imageOffset.y);
    EXPECT(n == 1 && c->bufferOffset % tex.bpb == 0);
    copies.push_back(*c);
    for (uint32_t y = 0; y < c->imageExtent.height; y++)
        std::memcpy(bytes_of(b, c->bufferOffset + y * pitch_of(*c), (uint64_t)c->imageExtent.width * tex.bpb),
                    tex.texels.data() + (((uint64_t)c->imageOffset.y + y) * tex.w + c->imageOffset.x) * tex.bpb, (uint64_t)c->imageExtent.width * tex.bpb);
}

std::atomic<int64_t> st_seg_xfer_refused{0};
/* PRODUCTION_LAYOUT */

// ---- the region the copies use: w x h texels of bpb bytes at (x, y) of a W x H level ----
struct Geometry { uint32_t W, H, x, y, w, h, bpb; int64_t stride; };
Geometry geom;
bool resolve(const nvn_tex*, const nvn_view*, bool, const NVNcopyRegion&, Sub& s, bool = false) {
    s.tex = &tex;
    s.aspect = VK_IMAGE_ASPECT_COLOR_BIT;
    s.level = 0, s.layer = 0, s.layers = 1;
    s.x = (int32_t)geom.x, s.y = (int32_t)geom.y, s.z = 0;
    s.w = geom.w, s.h = geom.h, s.d = 1;
    s.bpb = geom.bpb, s.bw = s.bh = 1;
    return true;
}

/* PRODUCTION_COPY */

void begin_case(bool any, const Geometry& g) {
    LOG.clear(), copies.clear();
    failed_case = false, case_why.clear(), last_warn.clear();
    g_any = any, span_fail = false, arena_room = true, pass_open = true;
    n_span = n_take = n_gather = n_scatter = 0, error_lines = 0;
    arena_used = 0x40;
    std::fill(arena.begin(), arena.end(), 0xEE);
    std::fill(scattered.begin(), scattered.end(), 0);
    for (uint64_t i = 0; i < kDomSize; i++) dom[i] = (uint8_t)(i * 7 + 0x5A + (i >> 8));
    geom = g;
    tex.w = g.W, tex.h = g.H, tex.bpb = g.bpb;
    tex.texels.assign((uint64_t)g.W * g.H * g.bpb, 0);
    for (uint64_t i = 0; i < tex.texels.size(); i++) tex.texels[i] = (uint8_t)(i * 11 + 0x21);
}
int failures = 0;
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
void copy(uint64_t buf, bool to_image) {
    nvn_p_copy_bt p{};
    p.buf = buf, p.tex = &the_nvn_tex, p.has_view = 0;
    p.r = {(int)geom.x, (int)geom.y, 0, (int)geom.w, (int)geom.h, 1};
    NvnState st;
    st.copy_stride = geom.stride;
    copy_b2t(handle<VkCommandBuffer>(0x99), st, p, to_image);
}
uint64_t span_bytes(const Geometry& g) { return (uint64_t)(g.h - 1) * (uint64_t)g.stride + (uint64_t)g.w * g.bpb; }
// (the image's texels at (x, y), w x h, equal the buffer's rows from buf)
bool texels_are_rows(uint64_t buf, const Geometry& g) {
    for (uint32_t y = 0; y < g.h; y++)
        if (std::memcmp(tex.texels.data() + (((uint64_t)g.y + y) * g.W + g.x) * g.bpb, dom.data() + (buf - kDom) + y * g.stride,
                        (uint64_t)g.w * g.bpb))
            return false;
    return true;
}

int main() {
    const Geometry rgba{128, 32, 8, 4, 64, 16, 4, 512};   // (rows 256 bytes of texels, 256 of padding)
    const Geometry rgb32{64, 16, 0, 0, 40, 8, 12, 528};   // (12-byte texels, rows of 44: bufferOffset a multiple of 12)
    const uint64_t inside = kDom + 0x1000, across = kDom + kSeg - 3000;
    // no domain: one segment's bytes copy as they did; one across a cut is skipped as it was
    begin_case(false, rgba);
    copy(inside, true);
    EXPECT(texels_are_rows(inside, rgba) && count_lines("copy buffer 0x100+0x1000 -> image") == 1);
    copy(inside, false);
    copy(across, true);
    EXPECT(count_lines("warn copy buffer is not one mapped pool span: skipped") == 1 && copies.size() == 2);
    end_case("b2t.common", true);
    // B2T across 64K: the span gathered into the arena (its pieces in order), then the image copied from the arena with
    // bufferOffset re-based there; the image gets exactly the guest's rows
    begin_case(true, rgba);
    {
        const uint64_t size = span_bytes(rgba);
        copy(across, true);
        EXPECT(texels_are_rows(across, rgba));
        const size_t e = find_line("end_pass"), b1 = find_line("full_barrier"), g = find_line("gather "), b2 = find_line("full_barrier", g),
                     c = find_line("copy buffer 0x900+"), w = find_line("texture written"), b3 = find_line("full_barrier", w);
        EXPECT(e < b1 && b1 < g && g < b2 && b2 < c && c < w && w < b3 && b3 != SIZE_MAX);
        char want[96];
        std::snprintf(want, sizeof want, "arena take %#llx align 4", (unsigned long long)size);
        EXPECT(find_line(want) != SIZE_MAX && find_line("gather 0x100000f448 +0x1f00 -> arena 0x40 (2 pieces)") != SIZE_MAX);
        EXPECT(copies.size() == 1 && copies[0].bufferOffset == 0x40 && copies[0].bufferRowLength == 128 && copies[0].bufferImageHeight == 16);
        EXPECT(find_line("admit 0x100000f448 +0x1f00") != SIZE_MAX && find_line("span_bind 0x100000f448 +0x1f00") != SIZE_MAX);
        EXPECT(count_lines("warn ") == 0);
        std::printf("B2T {\"arm\":\"SX3\",\"kind\":\"b2t\",\"buffer\":%llu,\"size\":%llu,\"row_pitch\":%lld,\"width\":%u,\"height\":%u,"
                    "\"bpb\":%u,\"buffer_offset\":%llu,\"row_length\":%u}\n", (unsigned long long)(across - kDom),
                    (unsigned long long)size, (long long)rgba.stride, rgba.w, rgba.h, rgba.bpb,
                    copies.empty() ? 0ull : (unsigned long long)copies[0].bufferOffset, copies.empty() ? 0u : copies[0].bufferRowLength);
    }
    end_case("b2t.gather", false);
    // T2B across 64K: gathered in first, the image copied into the arena, every byte scattered back: the texels in guest memory,
    // the row padding as it was, every byte of the span written once, nothing else; stamped and noted over the span
    begin_case(true, rgba);
    {
        const uint64_t size = span_bytes(rgba);
        const std::vector<uint8_t> before = dom;
        copy(across, false);
        bool texels = true, padding = true, outside = true, once = true;
        for (uint64_t i = 0; i < kDomSize; i++) {
            const uint64_t a = kDom + i;
            if (a < across || a >= across + size) {
                outside &= dom[i] == before[i] && !scattered[i];
                continue;
            }
            once &= scattered[i] == 1;
            const uint64_t r = (a - across) / rgba.stride, col = (a - across) % rgba.stride;
            if (col < (uint64_t)rgba.w * rgba.bpb)
                texels &= dom[i] == tex.texels[((rgba.y + r) * rgba.W + rgba.x) * rgba.bpb + col];
            else
                padding &= dom[i] == before[i];
        }
        EXPECT(texels && padding && outside && once);
        const size_t g = find_line("gather "), c = find_line("copy image -> buffer 0x900+"), s = find_line("scatter "),
                     st = find_line("stamp "), gw = find_line("gpu wrote ");
        EXPECT(g < c && c < s && find_line("full_barrier", g) < c && find_line("full_barrier", c) < s && s < st && st < gw && gw != SIZE_MAX);
        char want[96];
        std::snprintf(want, sizeof want, "stamp %#llx +%#llx", (unsigned long long)host->gpu_guest(across), (unsigned long long)size);
        EXPECT(find_line(want) != SIZE_MAX);
        std::snprintf(want, sizeof want, "gpu wrote %#llx +%#llx", (unsigned long long)across, (unsigned long long)size);
        EXPECT(find_line(want) != SIZE_MAX);
        EXPECT(find_line("admit 0x100000f448 +0x1f00 written") != SIZE_MAX && find_line("span_bind 0x100000f448 +0x1f00 written") != SIZE_MAX);
        std::printf("B2T {\"arm\":\"SX4\",\"kind\":\"t2b\",\"buffer\":%llu,\"size\":%llu,\"row_pitch\":%lld,\"width\":%u,\"height\":%u,"
                    "\"bpb\":%u}\n", (unsigned long long)(across - kDom), (unsigned long long)size, (long long)rgba.stride, rgba.w,
                    rgba.h, rgba.bpb);
    }
    end_case("t2b.gather_scatter", false);
    // 12-byte texels across 128K: the take is size + 12 at 4, bufferOffset its first multiple of 12
    begin_case(true, rgb32);
    {
        const uint64_t buf = kDom + 2 * kSeg - 2000, size = span_bytes(rgb32);
        copy(buf, true);
        EXPECT(texels_are_rows(buf, rgb32) && copies.size() == 1 && copies[0].bufferOffset % 12 == 0);
        char want[96];
        std::snprintf(want, sizeof want, "arena take %#llx align 4", (unsigned long long)(size + 12));
        EXPECT(find_line(want) != SIZE_MAX);
    }
    end_case("b2t.texel12", false);
    // no room in the arena: refused loudly (an error line, counted), nothing recorded, never the silent skip
    begin_case(true, rgba);
    arena_room = false;
    copy(across, false);
    EXPECT(error_lines == 1 && copies.empty() && count_lines("warn ") == 0 && count_lines("gather ") == 0 && count_lines("end_pass") == 0);
    end_case("refused", false);
    // a piece in no live import: gpu_span_bind's empty result, reported as gpu_buffer_bind's (the copy skipped as before)
    begin_case(true, rgba);
    span_fail = true;
    copy(across, true);
    EXPECT(copies.empty() && count_lines("warn copy buffer is not one mapped pool span: skipped") == 1);
    end_case("not_imported", false);
    std::printf("SUMMARY failed=%d\n", failures);
    return failures ? 1 : 0;
}
