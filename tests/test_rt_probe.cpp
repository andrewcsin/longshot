// The ray-tracing geometry probe's rules (gpu/vk/rt_probe_policy.h), run: which frames it reads back, how a mesh program's
// fallback records are read as triangles and world points, and when a draw counts as standing still. tests/test_rt_probe.py builds
// and runs this. No Vulkan, no game.
#include "../gpu/vk/rt_probe_policy.h"

#include <cmath>
#include <cstdio>
#include <cstring>
#include <vector>

#define CHECK(name, condition) do { if (!(condition)) { std::fprintf(stderr, "FAIL %s at line %d\n", name, __LINE__); return 1; } } while (0)

namespace rp = mkwvk::rt_probe;

static uint32_t bits(float f) {
    uint32_t w;
    std::memcpy(&w, &f, sizeof w);
    return w;
}

/// row-major a * b
static void mul(const float a[16], const float b[16], float out[16]) {
    for (int r = 0; r < 4; r++)
        for (int c = 0; c < 4; c++) {
            double v = 0;
            for (int k = 0; k < 4; k++) v += (double)a[r * 4 + k] * b[k * 4 + c];
            out[r * 4 + c] = (float)v;
        }
}

int main() {
    // the probe frames: in the middle of the period, never under 8 frames apart
    CHECK("period 8 at least", rp::period(1) == 8 && rp::period(0) == 8 && rp::period(60) == 60);
    CHECK("frame 4 of a period of 8", rp::probe_frame(4, 8) && !rp::probe_frame(0, 8) && !rp::probe_frame(5, 8) && rp::probe_frame(12, 8));
    CHECK("frame 30 of a period of 60", rp::probe_frame(30, 60) && !rp::probe_frame(31, 60) && rp::probe_frame(90, 60));
    CHECK("a period asked under 8 is 8", rp::probe_frame(4, 2) && !rp::probe_frame(1, 2));

    // the position lines packed: PositionX..W by their line, a generic line left out, missing ones 0xFF
    const uint32_t pos_x = 0x70;   // (any attribute number: the test's PositionX)
    const uint32_t lines[] = {0x20, pos_x + 1, pos_x, 0x21, pos_x + 2, pos_x + 3};
    const uint32_t packed = rp::pack_position_lines(lines, 6, pos_x);
    CHECK("X at line 2, Y at 1, Z at 4, W at 5", rp::position_line(packed, 0) == 2 && rp::position_line(packed, 1) == 1 &&
                                                    rp::position_line(packed, 2) == 4 && rp::position_line(packed, 3) == 5);
    CHECK("all four there", rp::has_position(packed));
    const uint32_t partial = rp::pack_position_lines(lines, 4, pos_x);
    CHECK("Z and W missing", !rp::has_position(partial) && rp::position_line(partial, 2) == rp::kNoLine && rp::position_line(partial, 0) == 2);
    CHECK("none", rp::pack_position_lines(lines, 0, pos_x) == rp::kNoPosition && !rp::has_position(rp::kNoPosition));

    // the inverse: identity, a perspective view-projection round trip, a singular matrix refused
    const float identity[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
    float inv[16];
    CHECK("identity inverts", rp::invert(identity, inv) && std::memcmp(inv, identity, sizeof inv) == 0);
    // an OpenGL-style projection (near 1, far 1000, 90 degrees) after a view that moves the camera to (10, 20, 30)
    const float n = 1.0f, f = 1000.0f;
    const float proj[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, -(f + n) / (f - n), -2 * f * n / (f - n), 0, 0, -1, 0};
    const float view[16] = {1, 0, 0, -10, 0, 1, 0, -20, 0, 0, 1, -30, 0, 0, 0, 1};
    float vp[16];
    mul(proj, view, vp);
    CHECK("the view-projection inverts", rp::invert(vp, inv));
    float check[16];
    mul(vp, inv, check);
    for (int i = 0; i < 16; i++) CHECK("M * inverse(M) is the identity", std::fabs(check[i] - identity[i]) < 1e-4f);
    const float world[4] = {3.0f, -7.0f, -50.0f, 1.0f};   // (in front of the camera at z 30: 80 units away)
    float clip[4];
    for (int r = 0; r < 4; r++) {
        clip[r] = 0;
        for (int c = 0; c < 4; c++) clip[r] += vp[r * 4 + c] * world[c];
    }
    CHECK("clip w is the view depth", std::fabs(clip[3] - 80.0f) < 1e-3f);
    float back[3];
    CHECK("the clip point comes back to the world point", rp::unproject(inv, clip, back) && std::fabs(back[0] - 3.0f) < 1e-3f &&
                                                             std::fabs(back[1] + 7.0f) < 1e-3f && std::fabs(back[2] + 50.0f) < 1e-2f);
    const float zero_w[4] = {1, 1, 1, 0};
    float dummy[3];
    const float at_infinity[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 0};   // (w row 0: w' is 0)
    CHECK("a point with no finite world position", !rp::unproject(at_infinity, zero_w, dummy));
    float singular[16] = {0};
    CHECK("a singular matrix is refused", !rp::invert(singular, inv));
    singular[0] = INFINITY;
    CHECK("a non-finite matrix is refused", !rp::invert(singular, inv));

    // the records: a header and records of 6 words (validity, a generic, then X Y Z W), two triangles taken, a third not fitting
    rp::Layout l;
    l.words = 6, l.corners = 3;
    const uint32_t rec_lines[] = {0x20, pos_x, pos_x + 1, pos_x + 2, pos_x + 3};
    l.position = rp::pack_position_lines(rec_lines, 5, pos_x);
    std::vector<uint32_t> buf(rp::kHeaderWords + 6 * 6, 0);
    buf[rp::kDrawWord] = 6;    // (the vertex count: records that fit)
    buf[1] = 1;                // (instanceCount)
    buf[rp::kAllocWord] = 9;   // (taken: a third triangle did not fit)
    const float corners[6][3] = {{0, 0, -40}, {4, 0, -40}, {0, 4, -40}, {10, 10, -60}, {14, 10, -60}, {10, 14, -60}};
    for (int r = 0; r < 6; r++) {
        uint32_t* rec = buf.data() + rp::kHeaderWords + r * 6;
        rec[0] = 1;
        rec[1] = 0xDEADBEEF;   // (the generic line: not a position)
        const float w4[4] = {corners[r][0], corners[r][1], corners[r][2], 1.0f};
        float c4[4];
        for (int i = 0; i < 4; i++) {
            c4[i] = 0;
            for (int k = 0; k < 4; k++) c4[i] += vp[i * 4 + k] * w4[k];
        }
        for (int i = 0; i < 4; i++) rec[2 + i] = bits(c4[i]);
    }
    rp::Stats s;
    rp::read_records(buf.data(), buf.size(), l, inv, s);
    CHECK("two triangles drawn, three taken", s.primitives == 2 && s.fit == 6 && s.taken == 9 && s.read == 6 && s.valid == 6);
    CHECK("six finite world points", s.finite == 6);
    CHECK("their box", std::fabs(s.box_min[0]) < 1e-2f && std::fabs(s.box_max[0] - 14) < 1e-2f && std::fabs(s.box_min[2] + 60) < 1e-2f &&
                       std::fabs(s.box_max[2] + 40) < 1e-2f);
    CHECK("their clip w", std::fabs(s.clip_w_min - 70) < 1e-2f && std::fabs(s.clip_w_max - 90) < 1e-2f);
    // without a camera: the clip w still, no world points
    rp::Stats no_cam;
    rp::read_records(buf.data(), buf.size(), l, nullptr, no_cam);
    CHECK("no camera: no world points, the clip w read", no_cam.finite == 0 && no_cam.valid == 6 && std::fabs(no_cam.clip_w_min - 70) < 1e-2f);
    // without position lines: counted, nothing read of the positions
    rp::Layout blind = l;
    blind.position = rp::kNoPosition;
    rp::Stats no_pos;
    rp::read_records(buf.data(), buf.size(), blind, inv, no_pos);
    CHECK("no position lines: the counts only", no_pos.valid == 6 && no_pos.finite == 0 && !std::isfinite(no_pos.clip_w_min));
    // a copy cut short holds four records; an unwritten record is not valid; a header alone says the counts
    rp::Stats cut;
    rp::read_records(buf.data(), rp::kHeaderWords + 6 * 4 + 3, l, inv, cut);
    CHECK("a cut copy reads what it holds", cut.read == 4 && cut.valid == 4 && cut.finite == 4 && cut.primitives == 2);
    buf[rp::kHeaderWords + 6 * 5] = 0;
    rp::Stats unwritten;
    rp::read_records(buf.data(), buf.size(), l, inv, unwritten);
    CHECK("an unwritten record is left out", unwritten.read == 6 && unwritten.valid == 5 && unwritten.finite == 5);
    rp::Stats head_only;
    rp::read_records(buf.data(), rp::kHeaderWords, l, inv, head_only);
    CHECK("the header alone", head_only.read == 0 && head_only.primitives == 2 && head_only.taken == 9);
    rp::Stats none;
    rp::read_records(buf.data(), 3, l, inv, none);
    CHECK("less than a header: nothing", none.primitives == 0 && none.fit == 0);

    // standing still: the same points through another camera (a rounding apart) are the same place; a move or another count is not
    rp::Stats again = s;
    again.sum[0] += 0.001 * s.finite, again.box_max[1] += 0.002f;
    CHECK("a rounding apart: still", rp::same_place(s, again, 0.5f));
    rp::Stats moved = s;
    moved.sum[2] += 3.0 * s.finite;
    CHECK("a centroid 3 units off: moved", !rp::same_place(s, moved, 0.5f));
    rp::Stats fewer = s;
    fewer.finite = 5;
    CHECK("another count: not the same", !rp::same_place(s, fewer, 0.5f) && !rp::same_place(no_cam, no_cam, 0.5f));

    // the camera block: the size at 0x120, the w row at 0xa0, the view-projection at 0x30
    float block[rp::kCameraBytes / 4] = {0};
    block[0x120 / 4] = 1920, block[0x124 / 4] = 1080;
    block[0xa8 / 4] = -1.0f;
    for (int i = 0; i < 16; i++) block[0x30 / 4 + i] = vp[i];
    float got[16];
    CHECK("the block read", rp::camera_block(block, 1920, 1080, got) && std::memcmp(got, vp, sizeof got) == 0);
    CHECK("another target's size: not this draw's camera", !rp::camera_block(block, 1280, 720, got));
    block[0xa8 / 4] = 0.0f;
    CHECK("no perspective w row: not a camera block", !rp::camera_block(block, 1920, 1080, got));
    block[0xa8 / 4] = -1.0f, block[0x30 / 4] = NAN;
    CHECK("a non-finite view-projection: refused", !rp::camera_block(block, 1920, 1080, got));

    // the copy: the header and up to the cap of records, never past the buffer
    CHECK("capped", rp::copy_bytes(32 + (64u << 20), 16u << 20) == 32 + (16u << 20));
    CHECK("a small buffer whole", rp::copy_bytes(32 + 4096, 16u << 20) == 32 + 4096 && rp::copy_bytes(16, 16u << 20) == 16);

    std::puts("rt_probe: ok");
    return 0;
}
