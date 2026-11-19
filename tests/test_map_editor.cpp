// The map editor's logic (gpu/vk/map_editor.h) with invented data: the tags and their file, the pick maths, the match.
#include "../gpu/vk/map_editor.h"

#include <cstdio>
#include <cstring>

#define CHECK(name, condition) do { if (!(condition)) { std::fprintf(stderr, "FAIL %s at line %d\n", name, __LINE__); return 1; } } while (0)

using namespace mkwvk::map_editor;

static bool near(float a, float b, float eps = 1e-3f) { return std::fabs(a - b) <= eps * (1.0f + std::fabs(b)); }

static TagSet sample() {
    TagSet s;
    s.scene = "TestScene_A";
    s.made_against["lists_size"] = "12345";
    s.made_against["note"] = "quote \" back\\slash";
    Tag a;
    a.hash = 0xFEDCBA9876543210ull, a.actor = "Lamp_01", a.kind = "light", a.label = "quote \" and \\ and \n tab\t";
    Tag b;
    b.hash = 0x1ull, b.actor = "", b.kind = "emissive", b.label = "";
    Tag c;
    c.hash = 0, c.has_point = true, c.point[0] = 1.5f, c.point[1] = -0.1f, c.point[2] = 1e10f, c.kind = "note",
    c.label = "caf\xC3\xA9 \xE6\x97\xA5\xE6\x9C\xAC \xF0\x9F\x98\x80 \x01";
    s.tags = {a, b, c};
    return s;
}

static bool same(const Tag& a, const Tag& b) {
    return a.hash == b.hash && a.actor == b.actor && a.kind == b.kind && a.label == b.label && a.has_point == b.has_point &&
           (!a.has_point || (a.point[0] == b.point[0] && a.point[1] == b.point[1] && a.point[2] == b.point[2]));
}

static bool fails(const std::string& text) {
    TagSet s;
    LoadError e;
    return !read_tags(text, &s, &e) && !e.message.empty() && e.line >= 1 && e.column >= 1;
}

static int test_tags() {
    TagSet s;
    Tag t;
    t.hash = 7, t.label = "one";
    CHECK("add", !s.add_or_replace(t) && s.tags.size() == 1);
    t.label = "two";
    CHECK("replace by hash", s.add_or_replace(t) && s.tags.size() == 1 && s.find(7)->label == "two");
    Tag p;
    p.has_point = true;
    s.add_or_replace(p), s.add_or_replace(p);
    CHECK("point tags always added", s.tags.size() == 3 && !s.find(0));
    CHECK("find missing", !s.find(8));
    CHECK("remove", s.remove(7) && !s.remove(7) && !s.remove(0) && s.tags.size() == 2);
    CHECK("remove_at", s.remove_at(1) && !s.remove_at(5) && s.tags.size() == 1);
    return 0;
}

static int test_file() {
    const TagSet s = sample();
    const std::string text = write_tags(s);
    CHECK("lf only", text.find('\r') == std::string::npos && text.back() == '\n');
    CHECK("hash hex", text.find("\"fedcba9876543210\"") != std::string::npos && text.find("\"0000000000000001\"") != std::string::npos);
    TagSet r;
    LoadError e;
    CHECK("reads", read_tags(text, &r, &e));
    CHECK("scene", r.scene == s.scene && r.made_against == s.made_against && r.tags.size() == 3);
    // (written ordered by hash: the point tag (0), 1, then the big one)
    CHECK("order", same(r.tags[0], s.tags[2]) && same(r.tags[1], s.tags[1]) && same(r.tags[2], s.tags[0]));
    CHECK("byte-identical", write_tags(r) == text);
    CHECK("order independent", [&] { TagSet q = s; std::swap(q.tags[0], q.tags[2]); return write_tags(q) == text; }());
    TagSet empty;
    const std::string et = write_tags(empty);
    CHECK("empty", et == "{\n  \"format\": 1,\n  \"scene\": \"\",\n  \"made_against\": {},\n  \"tags\": []\n}\n");
    CHECK("empty reads", read_tags(et, &r, &e) && r.tags.empty() && r.scene.empty() && write_tags(r) == et);
    // (a hash with the top bit set, all ones, and floats' extremes lose nothing)
    TagSet x;
    Tag a;
    a.hash = ~0ull, a.has_point = true, a.point[0] = 3.4028235e38f, a.point[1] = 1.17549435e-38f, a.point[2] = -0.0f;
    x.tags = {a};
    CHECK("extremes", read_tags(write_tags(x), &r, &e) && r.tags[0].hash == ~0ull && r.tags[0].point[0] == a.point[0] &&
                          r.tags[0].point[1] == a.point[1]);
    // (invalid UTF-8 in a string is replaced, so the file is always valid)
    TagSet bad;
    bad.scene = "a\xFF" "b\xC0\xAF";
    CHECK("invalid utf-8 written valid", read_tags(write_tags(bad), &r, &e) && r.scene == "a\xEF\xBF\xBD" "b\xEF\xBF\xBD\xEF\xBF\xBD");
    // (a document written by hand: other whitespace, escapes, a byte order mark, unknown fields at every level)
    const std::string hand =
        "\xEF\xBB\xBF\r\n{ \"future\": {\"a\": [1, 2.5e3, null, true, {\"b\": \"c\"}]}, \"tags\": [ {\"extra\": 1, \"hash\": \"00000000000000AB\","
        " \"label\": \"\\u00e9\\uD83D\\uDE00\\/\\b\\f\"} ], \"scene\": \"S\", \"format\": 1, \"made_against\": {\"k\": \"v\"} }  \n";
    CHECK("by hand", read_tags(hand, &r, &e) && r.scene == "S" && r.tags.size() == 1 && r.tags[0].hash == 0xAB &&
                         r.tags[0].label == "\xC3\xA9\xF0\x9F\x98\x80/\b\f" && r.made_against["k"] == "v");
    // (a newer version is refused, with the reason, even when the rest does not fit)
    TagSet keep;
    keep.scene = "kept";
    CHECK("newer refused", !read_tags("{\"format\": 2, \"tags\": 5}", &keep, &e) && e.message.find("newer") != std::string::npos &&
                               keep.scene == "kept");
    CHECK("newer big", fails("{\"format\": 99999, \"scene\": \"\", \"tags\": []}") &&
                           !read_tags("{\"format\": 99999, \"scene\": \"\", \"tags\": []}", &keep, &e) && e.message.find("newer") != std::string::npos);
    // (every proper prefix of a valid document fails, apart from one that only lacks the final newline)
    for (size_t n = 0; n + 1 < text.size(); n++) CHECK("truncation", fails(text.substr(0, n)));
    CHECK("no final newline reads", read_tags(text.substr(0, text.size() - 1), &r, &e));
    for (size_t n = 0; n + 1 < hand.size() - 3; n++) CHECK("hand truncation", fails(hand.substr(0, n)) || n < 3);
    return 0;
}

static int test_malformed() {
    const char* const docs[] = {
        "", " ", "null", "[]", "5", "\"x\"", "{", "{}", "{\"format\":1}", "{\"format\":0,\"scene\":\"\",\"tags\":[]}",
        "{\"format\":-1,\"scene\":\"\",\"tags\":[]}", "{\"format\":1.0,\"scene\":\"\",\"tags\":[]}", "{\"format\":\"1\",\"scene\":\"\",\"tags\":[]}",
        "{\"format\":1,\"scene\":5,\"tags\":[]}", "{\"format\":1,\"scene\":\"\"}", "{\"format\":1,\"scene\":\"\",\"tags\":{}}",
        "{\"format\":1,\"scene\":\"\",\"tags\":[],}", "{\"format\":1,\"format\":1,\"scene\":\"\",\"tags\":[]}",
        "{\"format\":1,\"scene\":\"\",\"tags\":[]} x", "{\"format\":1,\"scene\":\"\",\"tags\":[]}{}",
        "{\"format\":1,\"scene\":\"\",\"tags\":[1]}", "{\"format\":1,\"scene\":\"\",\"tags\":[{}]}",
        "{\"format\":1,\"scene\":\"\",\"tags\":[{\"hash\":\"1\"}]}", "{\"format\":1,\"scene\":\"\",\"tags\":[{\"hash\":1}]}",
        "{\"format\":1,\"scene\":\"\",\"tags\":[{\"hash\":\"000000000000000g\"}]}",
        "{\"format\":1,\"scene\":\"\",\"tags\":[{\"hash\":\"0000000000000000\"}]}",
        "{\"format\":1,\"scene\":\"\",\"tags\":[{\"hash\":\"0000000000000001\"},{\"hash\":\"0000000000000001\"}]}",
        "{\"format\":1,\"scene\":\"\",\"tags\":[{\"point\":[1,2]}]}", "{\"format\":1,\"scene\":\"\",\"tags\":[{\"point\":[1,2,\"3\"]}]}",
        "{\"format\":1,\"scene\":\"\",\"tags\":[{\"point\":[1,2,1e999]}]}", "{\"format\":1,\"scene\":\"\",\"tags\":[{\"point\":[1,2,3],\"label\":5}]}",
        "{\"format\":1,\"scene\":\"\",\"made_against\":[],\"tags\":[]}", "{\"format\":1,\"scene\":\"\",\"made_against\":{\"a\":1},\"tags\":[]}",
        "{\"format\":1,\"scene\":\"a\nb\",\"tags\":[]}", "{\"format\":1,\"scene\":\"\\x\",\"tags\":[]}", "{\"format\":1,\"scene\":\"\\u12\",\"tags\":[]}",
        "{\"format\":1,\"scene\":\"\\uD800\",\"tags\":[]}", "{\"format\":1,\"scene\":\"\\uDC00\",\"tags\":[]}", "{\"format\":1,\"scene\":\"\\uD800\\u0041\",\"tags\":[]}",
        "{\"format\":1,\"scene\":\"\xC0\xAF\",\"tags\":[]}", "{\"format\":1,\"scene\":\"\xED\xA0\x80\",\"tags\":[]}", "{\"format\":1,\"scene\":\"\xF4\x90\x80\x80\",\"tags\":[]}",
        "{\"format\":1,\"scene\":\"\xE2\x82\",\"tags\":[]}", "{\"format\":01,\"scene\":\"\",\"tags\":[]}", "{\"format\":+1,\"scene\":\"\",\"tags\":[]}",
        "{\"format\":1.,\"scene\":\"\",\"tags\":[]}", "{\"format\":1e,\"scene\":\"\",\"tags\":[]}", "{\"format\":tru,\"scene\":\"\",\"tags\":[]}",
        "{'format':1}", "{\"format\" 1}", "{\"format\":1 \"scene\":\"\"}", "{\"a\":[1 2]}",
    };
    for (const char* d : docs) CHECK(d, fails(d));
    // (nesting far deeper than a stack takes: a clean failure, not a crash)
    CHECK("deep arrays", fails(std::string(200000, '[')));
    CHECK("deep objects", fails("{\"format\":1,\"x\":" + std::string(200000, '{')));
    CHECK("deep unknown field", fails("{\"format\":1,\"scene\":\"\",\"tags\":[],\"x\":" + std::string(100, '[') + std::string(100, ']') + "}"));
    // (the error's position)
    TagSet s;
    LoadError e;
    CHECK("position", !read_tags("{\n  \"format\": 1,\n  \"scene\": 5,\n  \"tags\": []\n}\n", &s, &e) && e.line == 3 && e.column == 12);
    CHECK("syntax position", !read_tags("{\n\n  oops", &s, &e) && e.line == 3 && e.column == 3);
    // (any bytes at all: every one-byte document, and a run of pseudo-random ones, never crash)
    for (int b = 0; b < 256; b++) { const std::string one(1, (char)b); read_tags(one, &s, &e); }
    unsigned long long seed = 12345;
    const std::string good = write_tags(sample());
    for (int round = 0; round < 3000; round++) {
        std::string m = good;
        for (int k = 0; k < 1 + round % 4; k++) {
            seed = seed * 6364136223846793005ull + 1442695040888963407ull;
            m[(seed >> 33) % m.size()] = (char)(seed >> 20);
        }
        if (read_tags(m, &s, &e)) CHECK("a mutated document that reads writes valid", read_tags(write_tags(s), &s, &e));
    }
    return 0;
}

// ---- the pick maths: an invented camera at the origin looking down -z, 90 degrees, aspect 1 (a square scene), near 1, far 101 ----
static Mat4 perspective(bool zero_to_one, float aspect = 1.0f, float n = 1.0f, float f = 101.0f) {
    Mat4 p;
    std::memset(p.m, 0, sizeof p.m);
    p.m[0] = 1.0f / aspect, p.m[5] = 1.0f;
    p.m[11] = zero_to_one ? -f * n / (f - n) : -2.0f * f * n / (f - n);
    p.m[10] = zero_to_one ? -f / (f - n) : -(f + n) / (f - n);
    p.m[14] = -1.0f;
    return p;
}
static Mat4 translate(const Mat4& a, float tx, float ty, float tz) {   // a * T(tx, ty, tz)
    Mat4 r = a;
    for (int row = 0; row < 4; row++) r.m[row * 4 + 3] = a.m[row * 4] * tx + a.m[row * 4 + 1] * ty + a.m[row * 4 + 2] * tz + a.m[row * 4 + 3];
    return r;
}
// the stored depth of a point at view distance z in front, by hand: OpenGL NDC z = (-(f+n) * -z... ) see below
static float stored_depth(float dist, bool zero_to_one, bool reversed, float n = 1.0f, float f = 101.0f) {
    const float zc = zero_to_one ? (-f * -dist - f * n) / (f - n) : ((f + n) * dist - 2 * f * n) / (f - n);   // clip z at view z = -dist
    const float ndc = zc / dist;
    const float s = zero_to_one ? ndc : (ndc + 1) * 0.5f;
    return reversed ? 1 - s : s;
}

static int test_pick() {
    for (int variant = 0; variant < 8; variant++) {
        const bool z01 = variant & 1, rev = variant & 2, flip = variant & 4;
        DepthConvention conv;
        conv.ndc_z_zero_to_one = z01, conv.reversed = rev, conv.flip_y = flip;
        PickInput in;
        in.rect = {0, 0, 200, 200}, in.scene_w = 100, in.scene_h = 100, in.conv = conv, in.view_proj = perspective(z01);
        // the centre: the ray is straight down -z from the near plane (z = -1)
        in.x = 100, in.y = 100;
        PickResult r = pick(in);
        CHECK("centre inside", r.inside && near(r.u, 0.5f) && near(r.v, 0.5f) && near(r.ndc_x, 0.0f) && near(r.ndc_y, 0.0f));
        CHECK("centre ray", r.has_ray && near(r.ray_origin.z, -1.0f) && near(r.ray_dir.z, -1.0f) && near(r.ray_dir.x, 0.0f));
        CHECK("centre scene pixel", r.scene_x == 50 && r.scene_y == 50 && !r.has_point);
        // a depth: the point at 10 in front, on the axis
        in.has_depth = true, in.depth = stored_depth(10, z01, rev);
        r = pick(in);
        CHECK("centre point", r.has_point && near(r.point.x, 0.0f, 1e-3f) && near(r.point.y, 0.0f, 1e-3f) && near(r.point.z, -10.0f, 2e-3f));
        // the corners: top-left pixel (0, 0) is ndc (-1, top); the ray goes through (-1, +-1, -1) at the near plane
        in.x = 0, in.y = 0, in.has_depth = false;
        r = pick(in);
        CHECK("top left", r.inside && r.u == 0 && r.v == 0 && near(r.ndc_x, -1.0f) && near(r.ndc_y, flip ? 1.0f : -1.0f) &&
                              near(r.ray_origin.x, -1.0f) && near(r.ray_origin.y, flip ? 1.0f : -1.0f) && r.scene_x == 0 && r.scene_y == 0);
        in.x = 199.5f, in.y = 199.5f;
        r = pick(in);
        CHECK("bottom right", r.inside && near(r.ndc_x, 0.995f) && near(r.ndc_y, flip ? -0.995f : 0.995f) && r.scene_x == 99 && r.scene_y == 99);
        in.x = 200, in.y = 100;
        CHECK("just outside", !pick(in).inside);
        in.x = -0.5f, in.y = 100;
        CHECK("left outside", !pick(in).inside);
        // the sky: the far depth gives no point
        in.x = 100, in.y = 100, in.has_depth = true, in.depth = rev ? 0.0f : 1.0f;
        CHECK("sky", !pick(in).has_point && pick(in).has_ray);
        in.depth = 2.0f;
        CHECK("depth out of range", !pick(in).has_point);
        in.depth = NAN;
        CHECK("depth NaN", !pick(in).has_point);
        // project a known world point and pick it back, with a moved camera (x 3 to the right, so the world is 3 to its left)
        in.view_proj = translate(perspective(z01), 3.0f, 0.0f, 0.0f);   // (the camera at x = -3: world x = 2 is view x = 5)
        const Vec3 w = {2.0f, 1.0f, -9.0f};                                  // (view distance 9, view x 5)
        const ProjectResult pr = project(in.view_proj, w, conv, in.rect);
        // by hand: ndc_x = 5 / 9, ndc_y = 1 / 9 -> u = (5 / 9 + 1) / 2, v = (1 +- 1 / 9) / 2
        CHECK("project ok", pr.status == ProjectStatus::kOk && near(pr.x, (5.0f / 9 + 1) / 2 * 200) &&
                                near(pr.y, (flip ? (1 - 1.0f / 9) : (1 + 1.0f / 9)) / 2 * 200));
        CHECK("project depth", near(pr.depth, stored_depth(9, z01, rev), 1e-5f));
        in.x = pr.x, in.y = pr.y, in.has_depth = true, in.depth = pr.depth;
        r = pick(in);
        CHECK("round trip", r.inside && r.has_point && near(r.point.x, w.x, 5e-3f) && near(r.point.y, w.y, 5e-3f) && near(r.point.z, w.z, 5e-3f));
        // (and the ray passes through it)
        const float k = (w.z - r.ray_origin.z) / r.ray_dir.z;
        CHECK("ray through", r.has_ray && near(r.ray_origin.x + k * r.ray_dir.x, w.x, 5e-3f) && near(r.ray_origin.y + k * r.ray_dir.y, w.y, 5e-3f));
    }
    return 0;
}

static int test_letterbox() {
    // a 16:9 scene (aspect 16/9) in a 1000 x 1000 window: the picture 1000 x 563 (rounded), bars above and below
    const mkwvk::PresentRect rect = mkwvk::present_rect(1920, 1080, nullptr, 1000, 1000);
    CHECK("rect", rect.x == 0 && rect.w == 1000 && rect.h == 562 && rect.y == 219);
    PickInput in;
    in.rect = rect, in.scene_w = 1920, in.scene_h = 1080, in.view_proj = perspective(false, 16.0f / 9.0f);
    in.x = 500, in.y = 219 + 281;
    PickResult r = pick(in);
    CHECK("letterbox centre", r.inside && near(r.u, 0.5f) && near(r.v, 0.5f) && r.scene_x == 960 && r.scene_y == 540);
    in.x = 500, in.y = 218.5f;
    CHECK("top bar", !pick(in).inside);
    in.y = 219.5f;
    CHECK("first row", pick(in).inside);
    in.y = 219 + 562;
    CHECK("bottom bar", !pick(in).inside);
    // pillarbox: a 4:3 picture in a 1600 x 600 window
    const mkwvk::PresentRect pil = mkwvk::present_rect(800, 600, nullptr, 1600, 600);
    CHECK("pillar rect", pil.x == 400 && pil.w == 800 && pil.y == 0);
    in.rect = pil, in.scene_w = 800, in.scene_h = 600, in.view_proj = perspective(false, 4.0f / 3.0f);
    in.x = 399, in.y = 300;
    CHECK("left bar", !pick(in).inside);
    in.x = 800, in.y = 300;
    r = pick(in);
    CHECK("pillar centre", r.inside && near(r.u, 0.5f) && r.scene_x == 400);
    // the world point at the corner, hand computed: aspect 4/3, point (4, 3, -3): ndc x = 4 / 3 / (4 / 3) = 1 (right edge)
    DepthConvention conv;
    const ProjectResult edge = project(perspective(false, 4.0f / 3.0f), {3.9f, 2.9f, -3.0f}, conv, pil);
    CHECK("project in letterbox", edge.status == ProjectStatus::kOk && near(edge.x, 400 + (3.9f / 4 + 1) / 2 * 800, 1e-3f) &&
                                      near(edge.y, (2.9f / 3 + 1) / 2 * 600, 1e-3f));
    CHECK("empty rect", !pick(PickInput{}).inside);
    return 0;
}

static int test_project_status() {
    DepthConvention conv;
    const mkwvk::PresentRect rect = {0, 0, 100, 100};
    const Mat4 vp = perspective(false);
    CHECK("behind", project(vp, {0, 0, 5}, conv, rect).status == ProjectStatus::kBehind);
    CHECK("at the camera", project(vp, {0, 0, 0}, conv, rect).status == ProjectStatus::kBehind);
    CHECK("before near", project(vp, {0, 0, -0.5f}, conv, rect).status == ProjectStatus::kBehind);
    CHECK("beyond far", project(vp, {0, 0, -200}, conv, rect).status == ProjectStatus::kBeyondFar);
    const ProjectResult off = project(vp, {50, 0, -10}, conv, rect);
    CHECK("outside", off.status == ProjectStatus::kOutside && off.x > 100);
    CHECK("edge is outside", project(vp, {10, 0, -10}, conv, rect).status == ProjectStatus::kOutside);
    CHECK("nan", project(vp, {NAN, 0, -10}, conv, rect).status == ProjectStatus::kBadMatrix);
    Mat4 zero;
    std::memset(zero.m, 0, sizeof zero.m);
    PickInput in;
    in.rect = {0, 0, 10, 10}, in.view_proj = zero, in.x = 5, in.y = 5, in.has_depth = true, in.depth = 0.5f;
    const PickResult r = pick(in);
    CHECK("singular matrix", r.inside && !r.has_ray && !r.has_point);
    return 0;
}

static int test_match() {
    const std::vector<Placed> none;
    CHECK("empty", !nearest_to_point(none, {0, 0, 0}, 5).found && !nearest_to_ray(none, {{0, 0, 0}, {0, 0, -1}}, 5).found);
    std::vector<Placed> list(4);
    list[0].hash = 30, list[0].pos[0] = 10;
    list[1].hash = 20, list[1].pos[0] = -10;
    list[2].hash = 40, list[2].pos[2] = -100, list[2].radius = 90;   // (a big one: its surface is at z = -10)
    list[3].hash = 50, list[3].pos[0] = 0, list[3].pos[1] = 50;
    Match m = nearest_to_point(list, {9, 0, 0}, 2);
    CHECK("nearest", m.found && m.hash == 30 && m.index == 0 && near(m.distance, 1.0f) && !m.tie);
    CHECK("tolerance", !nearest_to_point(list, {9, 0, 0}, 0.5f).found);
    CHECK("negative tolerance is 0", !nearest_to_point(list, {9, 0, 0}, -1).found && nearest_to_point(list, {10, 0, 0}, -1).found);
    CHECK("exact", nearest_to_point(list, {10, 0, 0}, 0).hash == 30);
    CHECK("nothing near", !nearest_to_point(list, {0, 0, 0}, 4).found);
    CHECK("radius", nearest_to_point(list, {0, 0, -10}, 0).hash == 40 && nearest_to_point(list, {0, 0, -10}, 0).distance == 0.0f &&
                     !nearest_to_point(list, {0, 0, -9}, 0.5f).found && near(nearest_to_point(list, {0, 0, -9}, 1).distance, 1.0f));
    m = nearest_to_point(list, {0, 0, 0}, 20);
    CHECK("tie goes to the lower hash", m.found && m.hash == 20 && m.tie);
    std::swap(list[0], list[1]);
    CHECK("tie ignores list order", nearest_to_point(list, {0, 0, 0}, 20).hash == 20);
    CHECK("not finite", !nearest_to_point(list, {NAN, 0, 0}, 20).found);
    // rays: from the origin along +x the object at x = 10 (the one at -10 is behind it, the big one far to the side)
    std::swap(list[0], list[1]);
    const Ray along = {{0, 0, 0}, {2, 0, 0}};
    m = nearest_to_ray(list, along, 0.5f);
    CHECK("ray: the nearest along it", m.found && m.hash == 30 && near(m.t, 10.0f) && m.distance == 0.0f && !m.tie);
    CHECK("ray: behind is not hit", nearest_to_ray(list, {{0, 0, 0}, {-1, 0, 0}}, 0.5f).hash == 20 &&
                                        !nearest_to_ray(list, {{50, 0, 0}, {1, 0, 0}}, 0.5f).found);
    CHECK("ray: a miss", !nearest_to_ray(list, {{0, 0, 0}, {0, 0, 1}}, 0.5f).found);
    CHECK("ray: off by less than tolerance", nearest_to_ray(list, {{0, 1, 0}, {1, 0, 0}}, 1.5f).hash == 30);
    CHECK("ray: off by more", !nearest_to_ray(list, {{0, 3, 0}, {1, 0, 0}}, 1.5f).found);
    CHECK("ray: zero direction", !nearest_to_ray(list, {{0, 0, 0}, {0, 0, 0}}, 5).found);
    CHECK("ray: a big one hit through its surface", nearest_to_ray(list, {{0, 0, 0}, {0, 0, -1}}, 0).hash == 40 &&
                                                      nearest_to_ray(list, {{0, 84, 0}, {0, 0, -1}}, 0).hash == 40 &&
                                                      !nearest_to_ray(list, {{0, 96, 0}, {0, 0, -1}}, 0).found);
    // two objects at the same distance along the ray and from it: a tie, the lower hash
    std::vector<Placed> two(2);
    two[0].hash = 9, two[0].pos[0] = 4, two[0].pos[1] = 1;
    two[1].hash = 3, two[1].pos[0] = 4, two[1].pos[1] = -1;
    m = nearest_to_ray(two, along, 1.5f);
    CHECK("ray tie", m.found && m.hash == 3 && m.tie);
    two[0].pos[1] = 0.5f;
    m = nearest_to_ray(two, along, 1.5f);
    CHECK("ray: the nearer to the ray breaks the tie", m.hash == 9 && !m.tie);
    // the origin inside an object's tolerance: found with t 0
    std::vector<Placed> here(1);
    here[0].hash = 5, here[0].pos[2] = 1, here[0].radius = 2;
    CHECK("ray from inside", nearest_to_ray(here, {{0, 0, 0}, {1, 0, 0}}, 0).found);
    return 0;
}

int main() {
    if (int rc = test_tags()) return rc;
    if (int rc = test_file()) return rc;
    if (int rc = test_malformed()) return rc;
    if (int rc = test_pick()) return rc;
    if (int rc = test_letterbox()) return rc;
    if (int rc = test_project_status()) return rc;
    if (int rc = test_match()) return rc;
    return 0;
}
