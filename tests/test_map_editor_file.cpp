// The map editor's per-scene file, format 2 (gpu/vk/map_editor_file.h), with invented data: the writer's bytes, the round trip, every
// truncation, a set of malformed documents, the version 1 upgrade, a newer version refused, unknown fields tolerated, and a run of
// mutated documents that must read or fail but never hang or write an invalid text.
#include "../gpu/vk/map_editor_file.h"

#include <cstdio>
#include <cstring>

#define CHECK(name, condition) do { if (!(condition)) { std::fprintf(stderr, "FAIL %s at line %d\n", name, __LINE__); return 1; } } while (0)

using namespace mkwvk::map_editor;

static TagSet sample_tags() {
    TagSet s;
    s.scene = "TestScene_A";
    s.made_against["objects"] = "12";
    Tag a;
    a.hash = 0xFEDCBA9876543210ull, a.actor = "Lamp_01", a.kind = "light", a.label = "a \"quoted\" label";
    s.tags = {a};
    return s;
}

static SceneEdits sample_edits() {
    SceneEdits e;
    UserLight w;
    w.id = "u2", w.kind = LightKind::kSpot, w.position[0] = 1.5f, w.position[1] = 2, w.position[2] = -3.25f, w.direction[0] = 0, w.direction[1] = 0,
    w.direction[2] = 1, w.color[0] = 1, w.color[1] = 0.5f, w.color[2] = 0.25f, w.intensity = 40, w.range = 12.5f, w.inner = 10, w.outer = 35,
    w.label = "window \xC3\xA9", w.condition = "night";
    UserLight o;
    o.id = "u10", o.kind = LightKind::kRectangle, o.anchor.world = false, o.anchor.object = 0x00000000000000ABull, o.anchor.bone = "Head", o.extent[0] = 0.5f,
    o.extent[1] = 2, o.roll = 15, o.enabled = false;
    w.rt.size = 0.25f, w.rt.strength = 2, w.rt.shadows = false;
    o.rt.beam.spread = 30, o.rt.beam.mode = EmitMode::kTilted, o.rt.beam.tilt[0] = 20, o.rt.beam.tilt[1] = -10, o.rt.beam.side = EmitSide::kBoth, o.rt.beam.reach = 4;
    UserLight p;
    p.id = "u1";
    e.lights = {w, o, p};
    Override placed;
    placed.key.source = LightKey::kPlaced, placed.key.group = "Group A", placed.key.key = "Lamp_3";
    placed.intensity = 7.5f, placed.color = std::array<float, 3>{1, 0, 0};
    Override rig;
    rig.key.source = LightKey::kRig, rig.key.key = "actor:Obj_Torch", rig.key.bone = "flame", rig.key.slot = 1, rig.disabled = true;
    Override baked;
    baked.key.source = LightKey::kBaked, baked.key.baked_kind = "rectangle", baked.key.index = 4, baked.key.checksum = 0xDEADBEEFu;
    baked.extent = std::array<float, 2>{3, 4}, baked.direction = std::array<float, 3>{0, 1, 0};
    baked.rt = RtLight{};
    baked.rt->size = 0.5f;
    e.overrides = {placed, rig, baked};
    Emissive m;
    m.object = 0xABull, m.material = "Mat_Glass", m.strength = 3, m.color = std::array<float, 3>{0.1f, 0.2f, 0.3f}, m.texture = "Tex_Pane_em";
    Emissive n;
    n.actor = "Obj_Lamp", n.material = "Mat_Flame", n.enabled = false;
    m.blur = 0.25f, m.beam.mode = EmitMode::kTilted, m.beam.tilt[0] = 15, m.beam.tilt[1] = 5, m.beam.spread = 30, m.beam.side = EmitSide::kBack, m.beam.reach = 6,
    m.condition = "night";
    n.beam.mode = EmitMode::kSun;
    e.emissive = {m, n};
    e.ambient.mode = AmbientMode::kFixed, e.ambient.top[0] = 0.5f, e.ambient.top[1] = 0.25f, e.ambient.top[2] = 0.125f, e.ambient.bottom[0] = 0.0625f,
    e.ambient.bottom[1] = 0.03125f, e.ambient.bottom[2] = 1, e.ambient.intensity = 2;
    return e;
}

static bool fails(const std::string& text) {
    TagSet t;
    SceneEdits e;
    LoadError err;
    return !read_scene(text, &t, &e, &err) && !err.message.empty() && err.line >= 1 && err.column >= 1;
}

static int test_round_trip() {
    const TagSet tags = sample_tags();
    const SceneEdits edits = sample_edits();
    const std::string text = write_scene(tags, edits);
    TagSet t;
    SceneEdits e;
    LoadError err;
    CHECK("reads", read_scene(text, &t, &e, &err));
    CHECK("tags", t.scene == "TestScene_A" && t.tags.size() == 1 && t.tags[0].label == "a \"quoted\" label" && t.made_against["objects"] == "12");
    CHECK("lights", e.lights.size() == 3 && e.find_light("u2")->kind == LightKind::kSpot && e.find_light("u2")->outer == 35 && e.find_light("u2")->label == "window \xC3\xA9" &&
                        e.find_light("u2")->condition == "night" && e.find_light("u2")->position[2] == -3.25f);
    const UserLight* o = e.find_light("u10");
    CHECK("anchor", o && !o->anchor.world && o->anchor.object == 0xAB && o->anchor.bone == "Head" && !o->enabled && o->roll == 15 && o->extent[1] == 2);
    {   // a point has no range of its own: it is not written (the reader still accepts the key); a spot's near-fade distance is
        SceneEdits pe;
        UserLight pl;
        pl.id = "u7", pl.kind = LightKind::kPoint, pl.range = 99;
        UserLight sl;
        sl.id = "u8", sl.kind = LightKind::kSpot, sl.range = 12.5f;
        pe.lights = {pl, sl};
        const std::string ptext = write_scene(TagSet{}, pe);
        const size_t pa = ptext.find("\"u7\""), pb = ptext.find("\"u8\"");
        CHECK("a point's range is not written", pa != std::string::npos && pb != std::string::npos && ptext.substr(pa, pb - pa).find("\"range\"") == std::string::npos && ptext.substr(pb).find("\"range\"") != std::string::npos);
    }
    CHECK("a light with all defaults", e.find_light("u1") && e.find_light("u1")->anchor.world && e.find_light("u1")->color[0] == 1 && e.find_light("u1")->range == 10);
    CHECK("overrides", e.overrides.size() == 3 && e.find_override(edits.overrides[0].key)->intensity == 7.5f && !e.find_override(edits.overrides[0].key)->range);
    CHECK("rig override", e.find_override(edits.overrides[1].key)->disabled && e.find_override(edits.overrides[1].key)->key.slot == 1);
    const Override* b = e.find_override(edits.overrides[2].key);
    CHECK("baked override", b && b->key.checksum == 0xDEADBEEFu && (*b->extent)[1] == 4 && (*b->direction)[1] == 1 && !b->intensity);
    CHECK("emissive", e.emissive.size() == 2 && e.find_emissive(0xAB, "", "Mat_Glass")->texture == "Tex_Pane_em" && (*e.find_emissive(0xAB, "", "Mat_Glass")->color)[2] == 0.3f &&
                          !e.find_emissive(0, "Obj_Lamp", "Mat_Flame")->enabled);
    CHECK("ambient", e.ambient.mode == AmbientMode::kFixed && e.ambient.top[2] == 0.125f && e.ambient.bottom[0] == 0.0625f && e.ambient.bottom[2] == 1 && e.ambient.intensity == 2);
    CHECK("byte-identical", write_scene(t, e) == text);
    // (the order of the entries does not matter to the bytes: ids by number, the rest by identity)
    SceneEdits shuffled = edits;
    std::swap(shuffled.lights[0], shuffled.lights[2]), std::swap(shuffled.overrides[0], shuffled.overrides[2]), std::swap(shuffled.emissive[0], shuffled.emissive[1]);
    CHECK("order independent", write_scene(tags, shuffled) == text);
    CHECK("ids in natural order", text.find("\"u1\"") < text.find("\"u2\"") && text.find("\"u2\"") < text.find("\"u10\""));
    CHECK("version 2", text.rfind("{\n  \"format\": 2,\n  \"scene\": \"TestScene_A\"", 0) == 0 && text.back() == '\n');
    // (empty: the minimum)
    const std::string empty = write_scene(TagSet{}, SceneEdits{});
    CHECK("empty", empty == "{\n  \"format\": 2,\n  \"scene\": \"\",\n  \"made_against\": {},\n  \"tags\": [],\n  \"lights\": [],\n  \"overrides\": [],\n  \"emissive\": [],\n"
                            "  \"ambient\": {\n    \"mode\": \"palette\",\n    \"top\": [0.2, 0.2, 0.2],\n    \"bottom\": [0.2, 0.2, 0.2],\n    \"intensity\": 1\n  }\n}\n");
    CHECK("empty reads", read_scene(empty, &t, &e, &err) && e.empty() && write_scene(t, e) == empty);
    CHECK("empty is empty", SceneEdits{}.empty() && !edits.empty());
    // (numbers are plain decimals where they can be: 20 is not 2e+01)
    CHECK("plain numbers", detail::number_text(20) == "20" && detail::number_text(0.25f) == "0.25" && detail::number_text(1500) == "1500" && detail::number_text(-0.5f) == "-0.5" &&
                               detail::number_text(0.1f) == "0.1" && detail::number_text(0) == "0" && detail::number_text(-0.0f) == "0" && detail::number_text(12345.678f) == "12345.678" &&
                               detail::number_text(1e10f) == "1e+10" && detail::number_text(1e-6f) == "1e-06" && detail::number_text(INFINITY) == "0");
    CHECK("they read back", [] {
        for (float f : {20.0f, 0.3f, 1.0f / 3.0f, 123456.79f, 99999.9f, 5.7e6f, 1.5e-4f, 3.4e38f, 1.2e-30f, -7.25f}) {
            const std::string t = detail::number_text(f);
            if (std::strtof(t.c_str(), nullptr) != f) return false;
        }
        return true;
    }());
    CHECK("written plain", text.find("\"intensity\": 40,") != std::string::npos && text.find("2e+01") == std::string::npos);
    return 0;
}

static int test_ambient_color_reads_as_both() {
    TagSet t;
    SceneEdits e;
    LoadError err;
    CHECK("color", read_scene(R"({"format":2,"scene":"S","tags":[],"ambient":{"mode":"fixed","color":[0.5,0.25,0.125],"intensity":3}})", &t, &e, &err) &&
                        e.ambient.mode == AmbientMode::kFixed && e.ambient.top[0] == 0.5f && e.ambient.bottom[0] == 0.5f && e.ambient.bottom[2] == 0.125f && e.ambient.intensity == 3);   // (before the hemisphere: both)
    const std::string again = write_scene(t, e);
    CHECK("written as top and bottom", again.find("\"color\"") == std::string::npos && again.find("\"top\": [0.5, 0.25, 0.125]") != std::string::npos && again.find("\"bottom\": [0.5, 0.25, 0.125]") != std::string::npos);
    CHECK("top and bottom win", read_scene(R"({"format":2,"scene":"S","tags":[],"ambient":{"color":[1,1,1],"top":[0.5,0,0],"bottom":[0,0,0.5]}})", &t, &e, &err) &&
                                    e.ambient.top[0] == 0.5f && e.ambient.top[1] == 0 && e.ambient.bottom[2] == 0.5f && e.ambient.bottom[0] == 0);
    CHECK("only a top", read_scene(R"({"format":2,"scene":"S","tags":[],"ambient":{"top":[0.9,0.8,0.7]}})", &t, &e, &err) && e.ambient.top[0] == 0.9f && e.ambient.bottom[0] == 0.2f);
    return 0;
}

static int test_version_1() {
    const TagSet tags = sample_tags();
    const std::string v1 = write_tags(tags);
    TagSet t;
    SceneEdits e;
    LoadError err;
    CHECK("v1 reads", read_scene(v1, &t, &e, &err) && t.tags.size() == 1 && e.empty());
    const std::string up = write_scene(t, e);
    CHECK("upgraded in memory: the next write is version 2", up.rfind("{\n  \"format\": 2,", 0) == 0 && up.find("\"tags\": [") != std::string::npos);
    TagSet again;
    SceneEdits more;
    CHECK("the upgrade reads back", read_scene(up, &again, &more, &err) && again.tags.size() == 1 && again.tags[0].hash == tags.tags[0].hash && write_scene(again, more) == up);
    // (a version 1 file that has the version 2 sections: they are not part of version 1, so they are not read)
    CHECK("v1 ignores v2 sections", read_scene("{\"format\":1,\"scene\":\"S\",\"tags\":[],\"lights\":[{\"id\":\"u1\",\"kind\":\"point\"}]}", &t, &e, &err) && e.lights.empty());
    // (a newer version is refused, saying so, and the outputs are left alone)
    TagSet keep;
    keep.scene = "kept";
    SceneEdits keep_e;
    keep_e.lights.resize(1);
    CHECK("newer refused", !read_scene("{\"format\": 3, \"tags\": 5}", &keep, &keep_e, &err) && err.message.find("newer") != std::string::npos && keep.scene == "kept" &&
                               keep_e.lights.size() == 1);
    CHECK("newer big", !read_scene("{\"format\": 99999, \"scene\": \"\", \"tags\": []}", &keep, &keep_e, &err) && err.message.find("newer") != std::string::npos);
    // (a failed read leaves the outputs alone)
    CHECK("failed read keeps outputs", !read_scene("{\"format\": 2, \"scene\": \"\", \"tags\": [], \"lights\": 5}", &keep, &keep_e, &err) && keep.scene == "kept" && keep_e.lights.size() == 1);
    return 0;
}

static int test_tolerance() {
    TagSet t;
    SceneEdits e;
    LoadError err;
    // (unknown fields at every level, any order, a byte order mark)
    const std::string text =
        "\xEF\xBB\xBF{\"future\": {\"a\": [1, 2, {\"b\": null}]}, \"ambient\": {\"mode\": \"sky_average\", \"extra\": 1}, \"emissive\": [], \"overrides\": [{\"extra\": [], "
        "\"source\": \"placed\", \"key\": \"K\", \"set\": {\"intensity\": 2, \"unknown\": 5}}], \"lights\": [{\"id\": \"u3\", \"kind\": \"point\", \"future\": true, "
        "\"fixed\": {\"to\": \"world\", \"future\": 1}}], \"tags\": [{\"hash\": \"0000000000000009\", \"future\": 1}], \"scene\": \"S\", \"format\": 2}";
    CHECK("tolerant", read_scene(text, &t, &e, &err) && e.ambient.mode == AmbientMode::kSkyAverage && e.overrides.size() == 1 && *e.overrides[0].intensity == 2 && e.overrides[0].key.group.empty() &&
                          e.lights.size() == 1 && t.tags.size() == 1);
    CHECK("next id", e.next_id() == "u4" && SceneEdits{}.next_id() == "u1");
    return 0;
}

static int test_malformed() {
    const char* const base = "{\"format\":2,\"scene\":\"S\",\"tags\":[],";
    const char* const bad[] = {
        "\"lights\":[5]}", "\"lights\":{}}", "\"lights\":[{}]}", "\"lights\":[{\"id\":\"\",\"kind\":\"point\"}]}", "\"lights\":[{\"id\":3,\"kind\":\"point\"}]}",
        "\"lights\":[{\"id\":\"a\",\"kind\":\"cone\"}]}", "\"lights\":[{\"id\":\"a\",\"kind\":\"point\"},{\"id\":\"a\",\"kind\":\"spot\"}]}",
        "\"lights\":[{\"id\":\"a\",\"kind\":\"point\",\"position\":[1,2]}]}", "\"lights\":[{\"id\":\"a\",\"kind\":\"point\",\"position\":[1,2,\"3\"]}]}",
        "\"lights\":[{\"id\":\"a\",\"kind\":\"point\",\"position\":[1,2,1e999]}]}", "\"lights\":[{\"id\":\"a\",\"kind\":\"point\",\"intensity\":\"5\"}]}",
        "\"lights\":[{\"id\":\"a\",\"kind\":\"point\",\"enabled\":1}]}", "\"lights\":[{\"id\":\"a\",\"kind\":\"point\",\"fixed\":{\"to\":\"moon\"}}]}",
        "\"lights\":[{\"id\":\"a\",\"kind\":\"point\",\"fixed\":{\"to\":\"object\"}}]}", "\"lights\":[{\"id\":\"a\",\"kind\":\"point\",\"fixed\":{\"to\":\"object\",\"hash\":\"12\"}}]}",
        "\"lights\":[{\"id\":\"a\",\"kind\":\"point\",\"fixed\":{\"to\":\"object\",\"hash\":\"0000000000000000\"}}]}", "\"lights\":[{\"id\":\"a\",\"kind\":\"point\",\"label\":4}]}",
        "\"overrides\":[{\"source\":\"placed\"}]}", "\"overrides\":[{\"source\":\"sun\",\"key\":\"k\"}]}", "\"overrides\":[{\"key\":\"k\"}]}", "\"overrides\":[{\"source\":\"rig\"}]}",
        "\"overrides\":[{\"source\":\"rig\",\"key\":\"k\",\"slot\":3}]}", "\"overrides\":[{\"source\":\"rig\",\"key\":\"k\",\"slot\":0.5}]}", "\"overrides\":[{\"source\":\"baked\",\"kind\":\"cone\",\"index\":1}]}",
        "\"overrides\":[{\"source\":\"baked\",\"kind\":\"spot\"}]}", "\"overrides\":[{\"source\":\"baked\",\"kind\":\"spot\",\"index\":-1}]}",
        "\"overrides\":[{\"source\":\"baked\",\"kind\":\"spot\",\"index\":1,\"checksum\":\"123\"}]}", "\"overrides\":[{\"source\":\"baked\",\"kind\":\"spot\",\"index\":1,\"checksum\":\"1234567g\"}]}",
        "\"overrides\":[{\"source\":\"placed\",\"key\":\"k\",\"set\":[]}]}", "\"overrides\":[{\"source\":\"placed\",\"key\":\"k\",\"set\":{\"color\":[1,2]}}]}",
        "\"overrides\":[{\"source\":\"placed\",\"key\":\"k\",\"set\":{\"intensity\":\"x\"}}]}", "\"overrides\":[{\"source\":\"placed\",\"key\":\"k\",\"disabled\":0}]}",
        "\"overrides\":[{\"source\":\"placed\",\"key\":\"k\"},{\"source\":\"placed\",\"key\":\"k\"}]}", "\"emissive\":[{\"material\":\"m\"}]}",
        "\"emissive\":[{\"object\":\"00000000000000ab\",\"actor\":\"a\",\"material\":\"m\"}]}", "\"emissive\":[{\"object\":\"00000000000000ab\"}]}",
        "\"emissive\":[{\"object\":\"0000000000000000\",\"material\":\"m\"}]}", "\"emissive\":[{\"actor\":\"\",\"material\":\"m\"}]}", "\"emissive\":[{\"actor\":\"a\",\"material\":\"m\",\"color\":[1]}]}",
        "\"emissive\":[{\"actor\":\"a\",\"material\":\"m\"},{\"actor\":\"a\",\"material\":\"m\"}]}", "\"emissive\":{}}", "\"ambient\":5}", "\"ambient\":{\"mode\":\"sun\"}}",
        "\"ambient\":{\"color\":[1,1]}}", "\"ambient\":{\"top\":[1,1,1,1]}}", "\"ambient\":{\"bottom\":\"x\"}}", "\"ambient\":{\"intensity\":\"1\"}}"};
    for (const char* tail : bad) CHECK(tail, fails(std::string(base) + tail));
    const char* const whole[] = {"", " ", "null", "[]", "5", "{", "{}", "{\"format\":2}", "{\"format\":0,\"scene\":\"\",\"tags\":[]}", "{\"format\":2.0,\"scene\":\"\",\"tags\":[]}",
                                 "{\"format\":\"2\",\"scene\":\"\",\"tags\":[]}", "{\"format\":2,\"scene\":5,\"tags\":[]}", "{\"format\":2,\"scene\":\"\"}", "{\"format\":2,\"scene\":\"\",\"tags\":[],}",
                                 "{\"format\":2,\"format\":2,\"scene\":\"\",\"tags\":[]}", "{\"format\":2,\"scene\":\"\",\"tags\":[]} x"};
    for (const char* w : whole) CHECK(w, fails(w));
    return 0;
}

static int test_truncation_and_mutation() {
    const std::string text = write_scene(sample_tags(), sample_edits());
    for (size_t n = 0; n + 1 < text.size(); n++) CHECK("truncation", fails(text.substr(0, n)));
    TagSet t;
    SceneEdits e;
    LoadError err;
    CHECK("no final newline reads", read_scene(text.substr(0, text.size() - 1), &t, &e, &err));
    uint64_t seed = 88172645463325252ull;
    int read = 0;
    for (int round = 0; round < 6000; round++) {
        std::string m = text;
        for (int k = 0; k < 1 + round % 4; k++) {
            seed = seed * 6364136223846793005ull + 1442695040888963407ull;
            m[(seed >> 33) % m.size()] = (char)(seed >> 20);
        }
        if (read_scene(m, &t, &e, &err)) {
            read++;
            CHECK("a mutated document that reads writes valid", read_scene(write_scene(t, e), &t, &e, &err));
        } else {
            CHECK("a failure says where", !err.message.empty() && err.line >= 1);
        }
    }
    CHECK("some mutations still read", read > 0);
    // (position of an error in the new sections)
    CHECK("position", !read_scene("{\n  \"format\": 2,\n  \"scene\": \"S\",\n  \"tags\": [],\n  \"lights\": [\n    {\"id\": \"a\", \"kind\": \"cone\"}\n  ]\n}\n", &t, &e, &err) &&
                          err.line == 6 && err.column == 25);
    return 0;
}

static const char* kHead = "{\n  \"format\": 2,\n  \"scene\": \"S\",\n  \"tags\": [],\n";

static bool reads(const std::string& body, SceneEdits* e) {
    TagSet t;
    LoadError err;
    return read_scene(std::string(kHead) + body + "}\n", &t, e, &err);
}

/// The ray tracing values: defaults, every field, clamping with a note, a bad enum named, the stable writer, a file without the blocks
static int test_rt_fields() {
    SceneEdits e;
    // a file without any of the blocks reads with the defaults
    CHECK("no blocks", reads("  \"lights\": [{\"id\": \"a\", \"kind\": \"point\"}],\n  \"emissive\": [{\"actor\": \"A\", \"material\": \"M\"}]\n", &e));
    CHECK("light default", e.lights[0].rt.is_default() && e.lights[0].rt.size == 0 && e.lights[0].rt.strength == 1 && e.lights[0].rt.shadows && e.lights[0].rt.beam.spread == 90);
    const Emissive& d = e.emissive[0];
    CHECK("emissive defaults", d.blur == 1 && d.beam.spread == 90 && d.beam.mode == EmitMode::kNormal && d.beam.tilt[0] == 0 && d.beam.tilt[1] == 0 &&
                                   d.beam.side == EmitSide::kFront && d.beam.reach == 0 && d.condition.empty() && e.notes.empty());
    // the writer leaves out every block that is all defaults: no rt, no blur, no spread, no direction, no side, no reach
    TagSet t;
    const std::string plain = write_scene(t, e);
    for (const char* word : {"\"rt\"", "\"blur\"", "\"spread\"", "\"direction\": {", "\"side\"", "\"reach\""})
        CHECK("defaults are not written", plain.find(word) == std::string::npos);
    // every field of a light's rt, and of an emissive mark
    CHECK("all fields", reads("  \"lights\": [{\"id\": \"a\", \"kind\": \"rectangle\", \"rt\": {\"size\": 0.3, \"strength\": 4, \"shadows\": false, \"spread\": 45, "
                              "\"direction\": {\"mode\": \"tilted\", \"tilt\": [30, -20]}, \"side\": \"back\", \"reach\": 7.5}}],\n"
                              "  \"emissive\": [{\"actor\": \"A\", \"material\": \"M\", \"blur\": 0.5, \"spread\": 10, \"direction\": {\"mode\": \"sun\"}, \"side\": \"both\", "
                              "\"reach\": 2, \"condition\": \"day\"}]\n", &e));
    const RtLight& r = e.lights[0].rt;
    CHECK("light rt", r.size == 0.3f && r.strength == 4 && !r.shadows && r.beam.spread == 45 && r.beam.mode == EmitMode::kTilted && r.beam.tilt[0] == 30 &&
                          r.beam.tilt[1] == -20 && r.beam.side == EmitSide::kBack && r.beam.reach == 7.5f);
    const Emissive& m = e.emissive[0];
    CHECK("emissive rt", m.blur == 0.5f && m.beam.spread == 10 && m.beam.mode == EmitMode::kSun && m.beam.side == EmitSide::kBoth && m.beam.reach == 2 && m.condition == "day");
    // the writer's text reads back to the same, and writes the same bytes again
    const std::string text = write_scene(t, e);
    SceneEdits back;
    TagSet t2;
    LoadError err;
    CHECK("round trip", read_scene(text, &t2, &back, &err) && write_scene(t2, back) == text);
    CHECK("written fields", text.find("\"rt\": {") != std::string::npos && text.find("\"blur\": 0.5") != std::string::npos && text.find("\"mode\": \"sun\"") != std::string::npos);
    // out of range: clamped, a note each, not an error
    CHECK("clamped", reads("  \"lights\": [{\"id\": \"a\", \"kind\": \"point\", \"rt\": {\"size\": -1, \"spread\": 120, \"direction\": {\"tilt\": [100, -95]}}}],\n"
                           "  \"emissive\": [{\"actor\": \"A\", \"material\": \"M\", \"blur\": 2, \"spread\": -5, \"reach\": -3}]\n", &e));
    CHECK("clamped values", e.lights[0].rt.size == 0 && e.lights[0].rt.beam.spread == 90 && e.lights[0].rt.beam.tilt[0] == 90 && e.lights[0].rt.beam.tilt[1] == -90 &&
                                e.emissive[0].blur == 1 && e.emissive[0].beam.spread == 0 && e.emissive[0].beam.reach == 0);
    CHECK("a note each", e.notes.size() == 7);
    CHECK("the note names the field", e.notes[0].find("light a") != std::string::npos && e.notes[0].find("size") != std::string::npos);
    // a bad enum is an error that names the field
    for (const char* bad : {"\"rt\": {\"side\": \"left\"}", "\"rt\": {\"direction\": {\"mode\": \"up\"}}", "\"rt\": {\"shadows\": 1}", "\"rt\": 3", "\"rt\": {\"size\": \"big\"}"}) {
        TagSet bt;
        SceneEdits be;
        LoadError berr;
        const std::string doc = std::string(kHead) + "  \"lights\": [{\"id\": \"a\", \"kind\": \"point\", " + bad + "}]\n}\n";
        CHECK("a bad rt fails", !read_scene(doc, &bt, &be, &berr) && !berr.message.empty());
    }
    TagSet bt;
    SceneEdits be;
    LoadError berr;
    CHECK("the error names the field", !read_scene(std::string(kHead) + "  \"emissive\": [{\"actor\": \"A\", \"material\": \"M\", \"side\": \"left\"}]\n}\n", &bt, &be, &berr) &&
                                           berr.message.find("side") != std::string::npos);
    // an override's rt: kept when it differs, dropped when it is all defaults
    CHECK("override rt", reads("  \"overrides\": [{\"source\": \"baked\", \"kind\": \"point\", \"index\": 1, \"rt\": {\"size\": 0.2}}, "
                              "{\"source\": \"baked\", \"kind\": \"point\", \"index\": 2, \"rt\": {}}]\n", &e));
    CHECK("override rt values", e.overrides[0].rt && e.overrides[0].rt->size == 0.2f && !e.overrides[1].rt);
    // unknown fields inside the blocks are tolerated
    CHECK("unknown tolerated", reads("  \"lights\": [{\"id\": \"a\", \"kind\": \"point\", \"rt\": {\"later\": [1, 2]}}]\n", &e));
    return 0;
}

/// The emissive mark's three scopes: a piece of a material on an object ("piece"), the whole material on the object (no piece), every object of a kind (an actor, no object): each its own
/// entry; a piece the scene no longer has is kept (the reader never drops one); a file without pieces is written as before
static int test_emissive_scopes() {
    SceneEdits e;
    Emissive piece, material, kind;
    piece.object = 0xAB, piece.material = "Mat_Glass", piece.piece = "1200,3400,-50:12";
    material.object = 0xAB, material.material = "Mat_Glass";
    kind.actor = "Obj_House", kind.material = "Mat_Glass";
    e.emissive = {piece, material, kind};
    CHECK("find by scope", e.find_emissive(0xAB, "", "Mat_Glass", "1200,3400,-50:12") == &e.emissive[0] && e.find_emissive(0xAB, "", "Mat_Glass") == &e.emissive[1] &&
                               e.find_emissive(0, "Obj_House", "Mat_Glass") == &e.emissive[2] && !e.find_emissive(0xAB, "", "Mat_Glass", "other:3"));
    TagSet t = sample_tags();
    const std::string text = write_scene(t, e);
    CHECK("the piece is written", text.find("\"piece\": \"1200,3400,-50:12\"") != std::string::npos);
    CHECK("written once per piece", text.find("\"piece\"") == text.rfind("\"piece\""));
    SceneEdits back;
    TagSet t2;
    LoadError err;
    CHECK("round trip", read_scene(text, &t2, &back, &err) && back.emissive.size() == 3 && write_scene(t2, back) == text);
    CHECK("scopes kept apart", back.find_emissive(0xAB, "", "Mat_Glass", "1200,3400,-50:12") && back.find_emissive(0xAB, "", "Mat_Glass") && back.find_emissive(0, "Obj_House", "Mat_Glass"));
    // a file without any piece reads with none and writes no "piece"
    SceneEdits plain;
    plain.emissive = {material};
    CHECK("no piece, none written", write_scene(t, plain).find("\"piece\"") == std::string::npos);
    // the same material twice at one scope is an error; at two scopes it is not
    CHECK("twice at one scope", !read_scene(std::string(kHead) + "  \"emissive\": [{\"object\": \"00000000000000ab\", \"material\": \"M\", \"piece\": \"1,2,3:4\"}, {\"object\": \"00000000000000ab\", \"material\": \"M\", \"piece\": \"1,2,3:4\"}]\n}\n", &t2, &back, &err));
    CHECK("two scopes", read_scene(std::string(kHead) + "  \"emissive\": [{\"object\": \"00000000000000ab\", \"material\": \"M\", \"piece\": \"1,2,3:4\"}, {\"object\": \"00000000000000ab\", \"material\": \"M\"}]\n}\n", &t2, &back, &err) && back.emissive.size() == 2);
    // the surface level: an optional `shape` (the shape's name) beside the material: its own entry, written when set, kept when the scene has no such shape
    Emissive shape;
    shape.object = 0xAB, shape.material = "Mat_Glass", shape.shape = "pane_01__Mt_Glass";
    SceneEdits withshape;
    withshape.emissive = {shape, material};
    const std::string st = write_scene(t, withshape);
    SceneEdits sb;
    CHECK("shape written and read", st.find("\"shape\": \"pane_01__Mt_Glass\"") != std::string::npos && read_scene(st, &t2, &sb, &err) && sb.emissive.size() == 2 &&
                                        sb.find_emissive(0xAB, "", "Mat_Glass", "", "pane_01__Mt_Glass") && sb.find_emissive(0xAB, "", "Mat_Glass") && write_scene(t2, sb) == st);
    CHECK("no shape, none written", write_scene(t, plain).find("\"shape\"") == std::string::npos);
    // a piece that is not a string is an error naming the field
    CHECK("a bad piece", !read_scene(std::string(kHead) + "  \"emissive\": [{\"actor\": \"A\", \"material\": \"M\", \"piece\": 3}]\n}\n", &t2, &back, &err) && err.message.find("piece") != std::string::npos);
    return 0;
}

int main() {
    if (int r = test_round_trip()) return r;
    if (int r = test_version_1()) return r;
    if (int r = test_ambient_color_reads_as_both()) return r;
    if (int r = test_tolerance()) return r;
    if (int r = test_rt_fields()) return r;
    if (int r = test_emissive_scopes()) return r;
    if (int r = test_malformed()) return r;
    if (int r = test_truncation_and_mutation()) return r;
    std::puts("ok");
    return 0;
}
