// tests/test_stream_needed.py: under RX_VK_STREAM_GROW_OFF=1 a direct quad draw, drawn from the triangles draw() writes into the
// recording's stream, is not left out when the stream is full: its triangles are needed, and the stream grows for them; every
// other use of the stream keeps the switch's refusal. Cut out of gpu/vk/vk_draw.cpp: the recording's resources and stream
// (RecordingRes, stream_insert .. stream_alloc) and from draw() the direct quad draw; gpu/vk/vk_draw.h's DrawArgs. Around them a
// model of a recording (its first stream, uploads that fill it) and of the GPU (the bound index buffer's bytes read back as the
// draw's indices). No Vulkan device, no game.
//
//     stream_needed_test CASE    grow-off-full | others-refused | grow-on | room | no-memory
#define _CRT_SECURE_NO_WARNINGS
#define VK_NO_PROTOTYPES
#include <vulkan/vulkan_core.h>

#include <algorithm>
#include <atomic>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <exception>
#include <map>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

static void require(bool ok, const char* c, const char* why) {
    if (!ok) {
        std::printf("FAIL %s: %s\n", c, why);
        std::exit(1);
    }
}

using VmaAllocation = void*;
enum { NVN_DRAW_PRIMITIVE_QUADS = 0x7 };   // (gpu/render/nvn_api.h)
/* DRAWARGS */

// ---- logs ----
std::vector<std::string> logs;
void logf(const char* fmt, ...) {
    char line[512];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(line, sizeof line, fmt, ap);
    va_end(ap);
    logs.push_back(line);
}
size_t logged(const char* part) {
    size_t n = 0;
    for (const std::string& l : logs) n += l.find(part) != std::string::npos;
    return n;
}

// ---- host-visible buffers (the streams; none made on demand) and the game's index buffers ----
std::map<VkBuffer, std::vector<uint8_t>> bufs;
uintptr_t serial = 0x10000;
bool fail_buffer = false;
bool create_buffer(uint64_t size, VkBufferUsageFlags, bool, VkBuffer& b, VmaAllocation& a, void** mapped, bool = false) {
    if (fail_buffer) return false;
    b = reinterpret_cast<VkBuffer>(++serial), a = reinterpret_cast<VmaAllocation>(++serial);
    std::vector<uint8_t>& bytes = bufs[b];
    bytes.assign((size_t)size, 0xA5);
    *mapped = bytes.data();
    return true;
}
void destroy_buffer(VkBuffer b, VmaAllocation) { bufs.erase(b); }
constexpr VkBufferUsageFlags kStreamUse = VK_BUFFER_USAGE_INDEX_BUFFER_BIT;
bool grow_off = false;   // (RX_VK_STREAM_GROW_OFF)
bool stream_grow_off() { return grow_off; }
const uint64_t kStream = 4096;
std::atomic<uint64_t> stream_peak{0}, stream_extra{0}, stream_grown{0};
/* RES */
std::deque<RecordingRes> res;
thread_local RecordingRes* cur = nullptr;
/* STREAM */

std::map<uint64_t, std::vector<uint8_t>> guest;   // (an index buffer's guest address: its bytes)
bool memory_read_as_submitted(uint64_t gpu, void* dst, uint64_t n) {
    const auto it = guest.find(gpu);
    if (it == guest.end() || it->second.size() < n) return false;
    std::memcpy(dst, it->second.data(), (size_t)n);
    return true;
}

// ---- what the command buffer records ----
struct Bound { VkBuffer buffer = VK_NULL_HANDLE; uint64_t offset = 0; VkIndexType type = VK_INDEX_TYPE_UINT16; } bound;
struct Drawn { uint32_t count, instances, first_index; int32_t vertex_offset; uint32_t first_instance; std::vector<uint32_t> indices; };
std::vector<Drawn> drawn;
void bind_index(VkCommandBuffer, VkBuffer buffer, VkDeviceSize offset, VkIndexType type) { bound = {buffer, offset, type}; }
void vkCmdDrawIndexed(VkCommandBuffer, uint32_t count, uint32_t instances, uint32_t first_index, int32_t vertex_offset,
                      uint32_t first_instance) {
    // (the GPU model: the indices read from the bound buffer's bytes; the stream is the host-visible buffer draw() wrote them into)
    Drawn d{count, instances, first_index, vertex_offset, first_instance, {}};
    const auto it = bufs.find(bound.buffer);
    if (bound.type == VK_INDEX_TYPE_UINT32 && it != bufs.end() && bound.offset + (uint64_t)(first_index + count) * 4 <= it->second.size()) {
        d.indices.resize(count);
        std::memcpy(d.indices.data(), it->second.data() + bound.offset + (uint64_t)first_index * 4, (size_t)count * 4);
    }
    drawn.push_back(std::move(d));
}
struct { void issue() {} } occ;
struct { int64_t draws = 0; } ps;
int64_t st_draws = 0, st_skipped = 0;
#define SKIP_HERE() do { st_skipped++; return; } while (0)

// draw()'s direct quad draw (the rest of draw() before it: the pipeline and the vertex streams, which the quads do not change)
void quad_draw(VkCommandBuffer cmd, const DrawArgs& d) {
    /* QUADS */
}

// ---- the model's recording: its first stream (draw_begin_recording's), uploads into it ----
void begin() {
    res.clear(), bufs.clear(), logs.clear(), drawn.clear(), guest.clear(), bound = {};
    stream_grown = 0, stream_extra = 0, st_draws = 0, st_skipped = 0, ps.draws = 0;
    res.emplace_back();
    RecordingRes& r = res.back();
    cur = &r;
    if (!stream_insert(r, 0, kStream)) std::exit(2);
    const auto& s = r.streams[0];
    r.si = 0, r.stream = s.buffer, r.stream_alloc = s.alloc, r.mapped = s.mapped, r.size = s.size, r.used = 0, r.before = 0;
}
// (uploads that leave 8 bytes of the stream in use)
void fill(const char* c) {
    const uint64_t pad = (0 - cur->used) & 15;
    require(cur->size - cur->used > pad + 8, c, "the model: no room to fill");
    require(stream_alloc(cur->size - cur->used - pad - 8, 16) != UINT64_MAX, c, "the model: an upload that fits refused");
    require(cur->size - cur->used == 8, c, "the model: the stream not filled");
}
// (a direct quad draw of quads quads: from first, or indexed by 16-bit indices the game wrote)
DrawArgs quads_args(uint32_t quads, bool indexed) {
    DrawArgs d;
    d.prim = NVN_DRAW_PRIMITIVE_QUADS, d.count = (int)quads * 4, d.first = 100, d.instances = 2;
    if (indexed) {
        d.indexed = true, d.itype = 1, d.ibuf = 0x8000'0000ull, d.base_vertex = 7;
        std::vector<uint8_t>& raw = guest[d.ibuf];
        raw.resize((size_t)quads * 4 * 2);
        for (uint32_t i = 0; i < quads * 4; i++) {
            const uint16_t v = (uint16_t)(3000 + i * 3);
            std::memcpy(raw.data() + i * 2, &v, 2);
        }
    }
    return d;
}
// (drawn once, from the stream it was written into, with each quad's two triangles {v0, v1, v2, v0, v2, v3})
void drawn_right(const char* c, const DrawArgs& d, size_t before) {
    char why[160];
    std::snprintf(why, sizeof why, "the direct quad draw left out (%lld skipped, %zu drawn of %zu)", (long long)st_skipped, drawn.size(),
                  before + 1);
    require(drawn.size() == before + 1 && st_skipped == 0, c, why);
    const Drawn& x = drawn.back();
    const uint32_t quads = (uint32_t)d.count / 4;
    require(bound.buffer == cur->stream && bound.type == VK_INDEX_TYPE_UINT32, c, "the triangles not bound from the recording's stream");
    require(x.count == quads * 6 && x.instances == (uint32_t)d.instances && x.first_index == 0, c, "not the quads' triangles");
    require(x.vertex_offset == (d.indexed ? d.base_vertex : 0) && x.first_instance == (uint32_t)d.base_instance, c, "the draw's offsets");
    require(x.indices.size() == (size_t)quads * 6, c, "the triangles not in the bound buffer");
    for (uint32_t q = 0; q < quads; q++) {
        uint32_t v[4];
        for (uint32_t k = 0; k < 4; k++) {
            const uint32_t i = q * 4 + k;
            if (d.indexed) {
                uint16_t s;
                std::memcpy(&s, guest[d.ibuf].data() + i * 2, 2);
                v[k] = s;
            } else
                v[k] = (uint32_t)d.first + i;
        }
        const uint32_t tri[6] = {v[0], v[1], v[2], v[0], v[2], v[3]};
        require(std::equal(tri, tri + 6, x.indices.begin() + q * 6), c, "a quad's triangles not the game's");
    }
}

int main(int argc, char** argv) {
    const std::string c = argc > 1 ? argv[1] : "";
    const VkCommandBuffer cmd = reinterpret_cast<VkCommandBuffer>((uintptr_t)0x77);
    if (c == "grow-off-full") {
        // RX_VK_STREAM_GROW_OFF and the stream full: the quads' triangles grow it, once a draw; the draw drawn from the new stream
        grow_off = true;
        begin();
        fill(c.c_str());
        const VkBuffer first = cur->stream;
        const DrawArgs a = quads_args(200, false);   // (4,800 bytes of triangles: more than the 4 KB first stream holds)
        quad_draw(cmd, a);
        drawn_right(c.c_str(), a, 0);
        require(cur->stream != first && cur->streams.size() == 2 && stream_grown == 1, c.c_str(), "no stream made for the triangles");
        fill(c.c_str());
        const DrawArgs b = quads_args(3, true);   // (indexed, 16-bit: the game's indices)
        quad_draw(cmd, b);
        drawn_right(c.c_str(), b, 1);
        require(cur->streams.size() == 3 && stream_grown == 2 && st_draws == 2 && ps.draws == 2, c.c_str(), "the second quad draw");
        std::printf("PASS %s: the stream full under RX_VK_STREAM_GROW_OFF: both direct quad draws drawn, the stream grown for each\n",
                    c.c_str());
    } else if (c == "others-refused") {
        // RX_VK_STREAM_GROW_OFF and the stream full: an upload is refused as before, no stream made
        grow_off = true;
        begin();
        fill(c.c_str());
        const VkBuffer first = cur->stream;
        const uint64_t used = cur->used;
        require(!stream_reserve(64, 16), c.c_str(), "room reserved past the end of a full stream");
        require(stream_alloc(64, 16) == UINT64_MAX, c.c_str(), "an upload given room under RX_VK_STREAM_GROW_OFF");
        require(cur->stream == first && cur->used == used && cur->streams.size() == 1 && stream_grown == 0, c.c_str(),
                "the stream grew for an upload under RX_VK_STREAM_GROW_OFF");
        require(logged("the recording's stream is full") >= 1, c.c_str(), "the full stream not logged");
        std::printf("PASS %s: the stream full under RX_VK_STREAM_GROW_OFF: an upload refused, no stream made\n", c.c_str());
    } else if (c == "grow-on") {
        // the stream growing (the default) and full: the quad draw drawn from a new stream, as before
        grow_off = false;
        begin();
        fill(c.c_str());
        const DrawArgs a = quads_args(200, true);
        quad_draw(cmd, a);
        drawn_right(c.c_str(), a, 0);
        require(cur->streams.size() == 2 && stream_grown == 1, c.c_str(), "the stream did not grow");
        require(stream_alloc(cur->size, 16) != UINT64_MAX && stream_grown == 2, c.c_str(), "an upload did not grow the stream");
        std::printf("PASS %s: the stream growing: the direct quad draw drawn, uploads grow it as before\n", c.c_str());
    } else if (c == "room") {
        // RX_VK_STREAM_GROW_OFF with room: drawn from the first stream, nothing made
        grow_off = true;
        begin();
        const VkBuffer first = cur->stream;
        const DrawArgs a = quads_args(20, false);
        quad_draw(cmd, a);
        drawn_right(c.c_str(), a, 0);
        require(cur->stream == first && cur->streams.size() == 1 && stream_grown == 0, c.c_str(), "a stream made with room left");
        std::printf("PASS %s: room in the stream: the direct quad draw drawn from it, no stream made\n", c.c_str());
    } else if (c == "no-memory") {
        // RX_VK_STREAM_GROW_OFF, the stream full and no buffer to be made: the quad draw left out, nothing bound, the stream as it was
        grow_off = true;
        begin();
        fill(c.c_str());
        const VkBuffer first = cur->stream;
        const uint64_t used = cur->used;
        fail_buffer = true;
        quad_draw(cmd, quads_args(200, false));
        fail_buffer = false;
        require(drawn.empty() && st_skipped == 1 && st_draws == 0, c.c_str(), "a quad draw drawn with no buffer for its triangles");
        require(bound.buffer == VK_NULL_HANDLE, c.c_str(), "an index buffer bound for a draw left out");
        require(cur->stream == first && cur->used == used && cur->streams.size() == 1, c.c_str(), "the stream changed");
        require(logged("the recording's stream is full") >= 1, c.c_str(), "the full stream not logged");
        std::printf("PASS %s: no buffer to be made: the direct quad draw left out, the stream as it was\n", c.c_str());
    } else {
        std::printf("unknown case %s\n", c.c_str());
        return 2;
    }
    return 0;
}
