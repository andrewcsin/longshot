// (longshot) The ray-tracing geometry probe: see vk_rt_probe.h and rt_probe_policy.h. RX_VK_RT_PROBE=<every> turns it on; the
// other switches: RX_VK_RT_PROBE_MB=<n> the host memory one probe frame's copies may take (256), RX_VK_RT_PROBE_DRAW_MB=<n> one
// draw's records at most (16), RX_VK_RT_PROBE_LINES=<n> draws logged a probe frame (48), RX_VK_RT_PROBE_TOLERANCE=<units> how far
// a draw's box and centroid may move between probe frames and still count as standing still (0.5).
//
// What it costs when on: on a probe frame, one buffer copy a fallback mesh draw into cached host memory, read on the
// presentation thread five frames later. On the other frames, one static read of the switch a mesh draw.
#include "vk_rt_probe.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <mutex>
#include <unordered_map>
#include <vector>

#include "rt_probe_policy.h"
#include "vk_texture.h"   // (texture_frame_no)

namespace mkwvk {
namespace {

int env_int(const char* name, int fallback) {
    const char* e = getenv(name);
    return e && atoi(e) > 0 ? atoi(e) : fallback;
}
int every() { static const int v = env_int("RX_VK_RT_PROBE", 0); return v; }
uint64_t frame_budget() { static const uint64_t v = (uint64_t)env_int("RX_VK_RT_PROBE_MB", 256) << 20; return v; }
uint64_t draw_cap() { static const uint64_t v = (uint64_t)env_int("RX_VK_RT_PROBE_DRAW_MB", 16) << 20; return v; }
int lines() { static const int v = env_int("RX_VK_RT_PROBE_LINES", 48); return v; }
float tolerance() {
    static const float v = [] {
        const char* e = getenv("RX_VK_RT_PROBE_TOLERANCE");
        const float f = e ? (float)atof(e) : 0.5f;
        return f > 0.0f ? f : 0.5f;
    }();
    return v;
}

struct Copy {
    RtProbeDraw d;
    uint64_t offset = 0, bytes = 0;   // in the frame's buffer
    int ordinal = 0;                  // which draw of its program in the frame
    bool camera = false;              // vp holds this draw's camera block
    float vp[16]{};
};
struct ProbeFrame {
    uint64_t frame = ~0ull;
    int slot = 0;                     // which buffer holds its copies
    std::vector<Copy> copies;
    uint32_t natives = 0, fallbacks = 0, cut = 0, no_room = 0;
    bool camera = false;              // vp: the first camera block any of its draws had
    float vp[16]{};
};
struct Buffer {
    VkBuffer buffer = VK_NULL_HANDLE;
    VmaAllocation memory = nullptr;
    void* map = nullptr;
    uint64_t bytes = 0, used = 0;
};
struct Place {   // (where a draw's world points were on the probe frame before)
    rt_probe::Stats stats;
    uint64_t frame = 0;
};
struct State {
    std::mutex mu;
    Buffer buffers[2];
    int probes = 0;                   // probe frames begun (the buffer alternates)
    ProbeFrame cur;
    std::vector<ProbeFrame> pending;
    std::unordered_map<uint64_t, int> ordinals;       // (this probe frame: draws seen of each program)
    std::unordered_map<uint64_t, Place> places;        // (key * 64 + ordinal) -> where it was
    bool failed = false, told_native = false, told_failed = false, told_cap = false;
};
State& st() {
    static State s;
    return s;
}

uint64_t place_key(uint64_t key, int ordinal) { return key * 64 + (uint64_t)std::min(ordinal, 63); }

/// The frame's buffer, made on its first copy
bool buffer_ready(State& s, Buffer& b) {
    if (b.buffer) return true;
    if (s.failed) return false;
    if (!create_buffer_cached(frame_budget(), VK_BUFFER_USAGE_TRANSFER_DST_BIT, b.buffer, b.memory, &b.map) || !b.map) {
        s.failed = true;
        if (!s.told_failed) {
            s.told_failed = true;
            logf("vk: rt-probe: no host buffer of %llu MB for the read-back (RX_VK_RT_PROBE_MB): off", (unsigned long long)(frame_budget() >> 20));
        }
        return false;
    }
    b.bytes = frame_budget();
    return true;
}

/// The probe frame now recording, begun on its first mesh draw; the one before goes to the pending list
ProbeFrame& frame_now(State& s, uint64_t now) {
    if (s.cur.frame == now) return s.cur;
    if (s.cur.frame != ~0ull) s.pending.push_back(std::move(s.cur));
    s.cur = ProbeFrame{};
    s.cur.frame = now;
    s.cur.slot = s.probes++ & 1;
    s.buffers[s.cur.slot].used = 0;
    s.ordinals.clear();
    return s.cur;
}

/// The draw's camera block, from the uniform buffers it names, as the game wrote it for this submit
bool camera_of(const RtProbeDraw& d, float vp[16]) {
    float c[rt_probe::kCameraBytes / 4];
    for (int i = 0; i < d.n_cameras && i < 8; i++) {
        if (!d.cameras[i] || !memory_read_as_submitted(d.cameras[i], c, sizeof c)) continue;
        if (rt_probe::camera_block(c, d.width, d.height, vp)) return true;
    }
    return false;
}

const char* role_of(const RtProbeDraw& d) {
    if (d.colours && d.depth && d.colour_format == (int)VK_FORMAT_B10G11R11_UFLOAT_PACK32) return "scene";
    if (!d.colours && d.depth) return "depth-only";
    if (d.colours) return "colour";
    return "no-target";
}

void read_frame(State& s, ProbeFrame& f) {
    Buffer& b = s.buffers[f.slot];
    if (b.buffer) invalidate_mapped(b.memory, b.bytes);
    float inv_frame[16];
    const bool frame_camera = f.camera && rt_probe::invert(f.vp, inv_frame);
    uint32_t draws = 0, scene = 0, depth_only = 0, still = 0, moved = 0, fresh = 0, no_camera = 0, no_position = 0;
    uint64_t triangles = 0, valid = 0, finite = 0, still_triangles = 0;
    rt_probe::Stats all;
    int logged = 0;
    for (const Copy& c : f.copies) {
        draws++;
        const char* role = role_of(c.d);
        if (role[0] == 's') scene++;
        else if (role[0] == 'd') depth_only++;
        float inv_draw[16];
        const float* inv = c.camera && rt_probe::invert(c.vp, inv_draw) ? inv_draw : frame_camera ? inv_frame : nullptr;
        if (!inv) no_camera++;
        rt_probe::Layout l;
        l.words = c.d.record_words, l.corners = c.d.corners, l.position = c.d.position_lines;
        if (!rt_probe::has_position(l.position)) no_position++;
        rt_probe::Stats r;
        rt_probe::read_records((const uint32_t*)((const uint8_t*)b.map + c.offset), c.bytes / 4, l, inv, r);
        if (r.read < r.fit) f.cut++;   // (the draw cap left records behind: RX_VK_RT_PROBE_DRAW_MB)
        triangles += r.primitives, valid += r.valid, finite += r.finite;
        const char* motion = "new";
        auto it = s.places.find(place_key(c.d.key, c.ordinal));
        if (it != s.places.end()) {
            if (rt_probe::same_place(it->second.stats, r, tolerance())) motion = "still", still++, still_triangles += r.primitives;
            else motion = "moved", moved++;
        } else {
            fresh++;
        }
        s.places[place_key(c.d.key, c.ordinal)] = Place{r, f.frame};
        if (r.finite) {
            for (int k = 0; k < 3; k++) {
                all.box_min[k] = std::min(all.box_min[k], r.box_min[k]);
                all.box_max[k] = std::max(all.box_max[k], r.box_max[k]);
            }
            all.finite += r.finite;
        }
        if (logged < lines()) {
            logged++;
            char line[512];
            int n = snprintf(line, sizeof line, "vk: rt-probe f%llu draw %u prog %016llx %s%s%s g%d %ux%u: %u triangles (%u records taken, %u fit, %u read, %u valid)",
                             (unsigned long long)f.frame, draws - 1, (unsigned long long)c.d.key, role, c.d.task ? " task+mesh" : " mesh",
                             c.d.indirect ? " indirect" : "", c.d.groups, c.d.width, c.d.height, r.primitives, r.taken, r.fit, r.read, r.valid);
            if (r.valid && std::isfinite(r.clip_w_min))
                n += snprintf(line + n, sizeof line - n, " clip w %.3g..%.3g", r.clip_w_min, r.clip_w_max);
            if (r.finite)
                n += snprintf(line + n, sizeof line - n, " world [%.1f %.1f %.1f]..[%.1f %.1f %.1f] %s%s", r.box_min[0], r.box_min[1], r.box_min[2],
                              r.box_max[0], r.box_max[1], r.box_max[2], motion, c.camera ? "" : " (the frame's camera)");
            else
                n += snprintf(line + n, sizeof line - n, " %s", !inv ? "no camera" : !rt_probe::has_position(l.position) ? "no position lines" : "no finite points");
            logf("%s", line);
        }
    }
    char line[640];
    int n = snprintf(line, sizeof line, "vk: rt-probe f%llu: %u mesh draws read back (%u scene, %u depth-only), %u native mesh draws not read, %llu triangles (%llu records valid, %llu finite world points); %u still, %u moved, %u new since the probe before (%llu triangles still)",
                     (unsigned long long)f.frame, draws, scene, depth_only, f.natives, (unsigned long long)triangles, (unsigned long long)valid,
                     (unsigned long long)finite, still, moved, fresh, (unsigned long long)still_triangles);
    if (all.finite)
        n += snprintf(line + n, sizeof line - n, "; world [%.1f %.1f %.1f]..[%.1f %.1f %.1f]", all.box_min[0], all.box_min[1], all.box_min[2],
                      all.box_max[0], all.box_max[1], all.box_max[2]);
    if (no_camera || no_position || f.cut || f.no_room)
        n += snprintf(line + n, sizeof line - n, "; %u draws without a camera, %u without position lines, %u draws' records cut short by the %llu MB cap, %u draws past the frame's %llu MB",
                      no_camera, no_position, f.cut, (unsigned long long)(draw_cap() >> 20), f.no_room, (unsigned long long)(frame_budget() >> 20));
    logf("%s", line);
    if (f.natives && !draws && !s.told_native) {
        s.told_native = true;
        logf("vk: rt-probe: the mesh draws run natively on this GPU, so there are no records to read: run with RX_VK_MESH_SHADERS=compute "
             "for the geometry");
    }
}

}   // namespace

bool rt_probe_frame() { return rt_probe_on() && rt_probe::probe_frame(texture_frame_no(), every()); }

void rt_probe_mesh_draw(VkCommandBuffer cmd, const RtProbeDraw& d) {
    if (!rt_probe_on()) return;
    const uint64_t now = texture_frame_no();
    if (!rt_probe::probe_frame(now, every())) return;
    State& s = st();
    std::lock_guard lk(s.mu);
    ProbeFrame& f = frame_now(s, now);
    if (!d.records || !d.fallback) {
        f.natives++;
        return;
    }
    f.fallbacks++;
    Buffer& b = s.buffers[f.slot];
    if (!buffer_ready(s, b)) return;
    Copy c;
    c.d = d;
    c.ordinal = s.ordinals[d.key]++;
    c.bytes = rt_probe::copy_bytes(d.records_bytes, draw_cap()) & ~3ull;   // (whether the cap cut records short shows at the read: Stats::read < fit)
    if (b.used + c.bytes > b.bytes) {
        f.no_room++;
        return;
    }
    c.offset = b.used;
    c.camera = camera_of(d, c.vp);
    if (c.camera && !f.camera) {
        f.camera = true;
        std::copy(c.vp, c.vp + 16, f.vp);
    }
    VkBufferCopy region{0, c.offset, c.bytes};
    vkCmdCopyBuffer(cmd, d.records, b.buffer, 1, &region);
    b.used += c.bytes;
    f.copies.push_back(std::move(c));
}

void rt_probe_tick() {
    if (!rt_probe_on()) return;
    State& s = st();
    std::lock_guard lk(s.mu);
    const uint64_t now = texture_frame_no();
    // (a frame's copies are read once the GPU is past it: the same distance free_dead keeps, vk_temporal.cpp)
    if (s.cur.frame != ~0ull && now - s.cur.frame > 4) {
        s.pending.push_back(std::move(s.cur));
        s.cur = ProbeFrame{};
    }
    for (size_t i = 0; i < s.pending.size();) {
        if (now - s.pending[i].frame > 4) {
            read_frame(s, s.pending[i]);
            s.pending.erase(s.pending.begin() + (ptrdiff_t)i);
        } else {
            i++;
        }
    }
}

}   // namespace mkwvk
