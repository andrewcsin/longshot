// The map editor's merged light list and its edits (gpu/vk/vk_editor_light_logic.h, vk_editor_light_edit.h, vk_editor_snapshot.h,
// vk_editor_verbs.h) with invented data: overrides applied to the game's lights, missing and stale targets kept and reported, lights of
// the user's on objects and bones, the edits, the markers, the lists, the windows' cover, the scripted verbs, and a snapshot made by
// hand (MkwVkMapSnapshot, version 38) flattened.
#include "../gpu/vk/vk_editor_light_edit.h"
#include "../gpu/vk/vk_editor_commands.h"
#include "../gpu/vk/vk_editor_snapshot.h"

#include <cstdio>
#include <cstring>
#include <filesystem>

#define CHECK(name, condition) do { if (!(condition)) { std::fprintf(stderr, "FAIL %s at line %d\n", name, __LINE__); return 1; } } while (0)

using namespace mkwvk::editor_lights;
namespace el = mkwvk::editor_logic;

static constexpr float kHalfPi = 1.57079632679490f;
static bool near(float a, float b, float eps = 1e-4f) { return std::fabs(a - b) <= eps * (1.0f + std::fabs(b)); }
static bool near3(const float* a, float x, float y, float z, float eps = 1e-4f) { return near(a[0], x, eps) && near(a[1], y, eps) && near(a[2], z, eps); }

static GameLight placed(const char* group, const char* key, float x, float y, float z, float intensity) {
    GameLight g;
    g.source = Source::kPlaced, g.kind = Kind::kPoint;
    g.key.source = me::LightKey::kPlaced, g.key.group = group, g.key.key = key;
    g.name = std::string(group) + " / " + key;
    g.v.position[0] = x, g.v.position[1] = y, g.v.position[2] = z, g.v.intensity = intensity, g.v.range = 8;
    return g;
}

static GameLight rig(const char* key, const char* bone, int slot, uint64_t hash, eg::Pose pose, bool has_bone) {
    GameLight g;
    g.source = Source::kRig, g.kind = Kind::kSpot;
    g.key.source = me::LightKey::kRig, g.key.key = key, g.key.bone = bone, g.key.slot = slot;
    g.name = key;
    g.object = hash, g.object_index = 0, g.pose = pose, g.has_bone_pose = has_bone, g.bone = bone;
    const float w[12] = {1, 0, 0, 0, 0, 1, 0, 1, 0, 0, 1, 0};   // (a bone 1 up)
    std::memcpy(g.bone_world, w, sizeof w);
    g.has_direction = true, g.v.direction[0] = 1, g.v.direction[1] = 0, g.v.direction[2] = 0;
    g.v.position[0] = 1, g.v.intensity = 3;
    return g;
}

static GameLight baked_rect(uint32_t index, float x, float y, float z) {
    GameLight g;
    g.source = Source::kBakedRect, g.kind = Kind::kRect, g.has_axes = true, g.has_direction = true;
    g.key.source = me::LightKey::kBaked, g.key.baked_kind = "rectangle", g.key.index = index;
    g.v.position[0] = x, g.v.position[1] = y, g.v.position[2] = z;
    g.key.checksum = baked_checksum(g.v.position);
    g.name = "#" + std::to_string(index);
    g.axis_u[0] = 1, g.axis_u[1] = 0, g.axis_u[2] = 0, g.axis_v[0] = 0, g.axis_v[1] = 0, g.axis_v[2] = 1;
    g.v.extent[0] = 2, g.v.extent[1] = 1, g.v.direction[1] = -1, g.v.intensity = 1;
    return g;
}

static ObjectTable objects() {
    ObjectTable t;
    ObjectInfo a;
    a.actor = "Obj_Lamp", a.pose.position[0] = 10, a.pose.rotation[1] = kHalfPi, a.has_bound = true;
    const float mn[3] = {-1, 0, -1}, mx[3] = {1, 2, 1};
    std::memcpy(a.bound_min, mn, sizeof mn), std::memcpy(a.bound_max, mx, sizeof mx);
    static const float bone[12] = {1, 0, 0, 0, 0, 1, 0, 1, 0, 0, 1, 0};
    a.bone = [](const std::string& n) -> const float* { return n == "Head" ? bone : nullptr; };
    t.info.push_back(a);
    t.by_hash[0xA1] = 0;
    return t;
}

static MergeInput input(const std::vector<GameLight>& game, const me::SceneEdits& edits, const ObjectTable& t) {
    MergeInput in;
    in.game = &game, in.edits = &edits;
    in.objects = [&t](uint64_t h) { return t.find(h); };
    return in;
}

static const ResolvedLight* by_id(const std::vector<ResolvedLight>& v, const std::string& id) {
    for (const ResolvedLight& l : v)
        if (l.id == id) return &l;
    return nullptr;
}

static std::vector<GameLight> game_set() {
    eg::Pose pose;
    pose.position[0] = 1, pose.position[1] = 2, pose.position[2] = 3, pose.rotation[1] = kHalfPi;
    return {placed("G", "A", 1, 2, 3, 5), placed("G", "B", 4, 5, 6, 6), rig("actor:Obj_X", "Head", 1, 0xA1, pose, true), baked_rect(7, 0, 5, 0)};
}

static int test_merge_plain() {
    const ObjectTable t = objects();
    const std::vector<GameLight> game = game_set();
    me::SceneEdits edits;
    const std::vector<ResolvedLight> out = merge(input(game, edits, t), nullptr);
    CHECK("all four", out.size() == 4 && out[0].source == Source::kPlaced && out[1].source == Source::kPlaced && out[2].source == Source::kRig && out[3].source == Source::kBakedRect);
    CHECK("source indices", out[0].source_index == 0 && out[1].source_index == 1 && out[2].source_index == 0 && out[3].source_index == 0);
    CHECK("placed in the world", near3(out[0].position, 1, 2, 3) && out[0].frame == "world" && !out[0].changed && out[0].enabled && !out[0].user && out[0].local.intensity == 5);
    // (the rig light: offset (1,0,0) in the bone's space; the bone is 1 up: (1,1,0) in the model; the object's Ry(90) takes x to -z and z to x:
    // (0,1,-1); plus the object's position (1,2,3): (1,3,2). The direction (1,0,0) goes to (0,0,-1))
    CHECK("rig light resolved", near3(out[2].position, 1, 3, 2) && near3(out[2].direction, 0, 0, -1) && out[2].placed && out[2].frame == "bone Head of object");
    // (the rectangle: half extents by default, the normal x cross z = -y)
    CHECK("rectangle", near(out[3].half_extent[0], 2) && near(out[3].half_extent[1], 1) && near3(out[3].direction, 0, -1, 0) && near3(out[3].axis_u, 1, 0, 0));
    MergeInput whole = input(game, edits, t);
    whole.rect.whole_extent = true, whole.rect.flip_normal = true;
    const std::vector<ResolvedLight> w = merge(whole, nullptr);
    CHECK("rectangle, whole extents and the other normal", near(w[3].half_extent[0], 1) && near(w[3].half_extent[1], 0.5f) && near3(w[3].direction, 0, 1, 0));
    CHECK("other lights unaffected by the rectangle's conventions", near3(w[0].position, 1, 2, 3) && w[0].half_extent[0] == 0);
    return 0;
}

static int test_rotation_candidate_on_rig() {
    const ObjectTable t = objects();
    eg::Pose pose;
    pose.rotation[0] = kHalfPi, pose.rotation[1] = kHalfPi;
    GameLight g = rig("k", "", 0, 0xA1, pose, false);
    g.has_bone_pose = false;
    const std::vector<GameLight> game = {g};
    me::SceneEdits edits;
    // (offset (1,0,0), no bone, Rotate (90, 90, 0): ZYX turns about x first: (1,0,0), then Ry: (0,0,-1); XYZ turns about y first: (0,0,-1), then Rx: (0,1,0))
    MergeInput in = input(game, edits, t);
    in.rot.order = eg::RotOrder::kZYX;
    CHECK("ZYX", near3(merge(in, nullptr)[0].position, 0, 0, -1));
    in.rot.order = eg::RotOrder::kXYZ;
    CHECK("XYZ", near3(merge(in, nullptr)[0].position, 0, 1, 0));
    in.rot.negate = true;   // (-90, -90: XYZ: Ry(-90) takes (1,0,0) to (0,0,1), then Rx(-90): (0,1,0)... y' = c y - s z = 0 - (-1)(1) = 1, z' = 0)
    CHECK("XYZ negated", near3(merge(in, nullptr)[0].position, 0, 1, 0));
    in.rot.order = eg::RotOrder::kZYX;   // (ZYX negated: Rx(-90) leaves (1,0,0), Ry(-90) takes it to (0,0,1))
    CHECK("ZYX negated", near3(merge(in, nullptr)[0].position, 0, 0, 1));
    return 0;
}

static int test_overrides() {
    const ObjectTable t = objects();
    const std::vector<GameLight> game = game_set();
    me::SceneEdits edits;
    me::Override a;
    a.key = game[0].key, a.intensity = 9.0f, a.color = std::array<float, 3>{1, 0, 0};
    me::Override b;
    b.key = game[1].key, b.disabled = true;
    me::Override r;
    r.key = game[2].key, r.position = std::array<float, 3>{0, 0, 2};
    me::Override gone;
    gone.key.source = me::LightKey::kPlaced, gone.key.group = "G", gone.key.key = "Zzz", gone.intensity = 1.0f;
    me::Override stale;
    stale.key = game[3].key, stale.key.checksum ^= 1u, stale.intensity = 4.0f;
    edits.overrides = {a, b, r, gone, stale};
    MergeReport rep;
    const std::vector<ResolvedLight> out = merge(input(game, edits, t), &rep);
    CHECK("intensity and colour", out[0].local.intensity == 9.0f && out[0].local.color[0] == 1 && out[0].local.color[1] == 0 && out[0].changed && out[0].enabled);
    CHECK("range kept from the game", out[0].local.range == 8.0f);
    CHECK("disabled", out[1].disabled_by_user && !out[1].enabled && out[1].changed && out[1].local.intensity == 6);
    CHECK("untouched light is not changed", !out[0].stale);
    // (the rig light's offset (0,0,2): the bone's (0,1,2); Ry(90): x' = z = 2, z' = -x = 0: (2,1,0) + (1,2,3) = (3,3,3))
    CHECK("offset override of a rig light", near3(out[2].position, 3, 3, 3) && out[2].changed && near3(out[2].local.position, 0, 0, 2));
    CHECK("missing target kept and reported", rep.missing.size() == 1 && rep.missing[0].find("placed|G|Zzz") != std::string::npos && edits.overrides.size() == 5);
    CHECK("stale baked override not applied, and said", out[3].stale && !out[3].changed && out[3].local.intensity == 1 && rep.stale.size() == 1 && rep.stale[0].find("baked|rectangle|7") != std::string::npos);
    // (the right checksum applies)
    edits.overrides[4].key.checksum = game[3].key.checksum;
    const std::vector<ResolvedLight> ok = merge(input(game, edits, t), &rep);
    CHECK("the matching checksum applies", !ok[3].stale && ok[3].local.intensity == 4 && ok[3].changed && rep.stale.empty());
    // (an override of a baked rectangle's direction: the axes follow, the normal is as given whatever the normal's calibration)
    me::Override d;
    d.key = game[3].key, d.direction = std::array<float, 3>{1, 0, 0};
    edits.overrides = {d};
    MergeInput in = input(game, edits, t);
    in.rect.flip_normal = true;
    const std::vector<ResolvedLight> dir = merge(in, nullptr);
    CHECK("direction override", near3(dir[3].direction, 1, 0, 0) && near(eg::dot(eg::from(dir[3].axis_u), eg::from(dir[3].direction)), 0));
    return 0;
}

static int test_user_lights() {
    const ObjectTable t = objects();
    const std::vector<GameLight> game = game_set();
    me::SceneEdits edits;
    me::UserLight world;
    world.id = "u10", world.position[0] = 5, world.position[1] = 6, world.position[2] = 7, world.label = "far";
    me::UserLight on_object;
    on_object.id = "u2", on_object.anchor = {false, 0xA1, ""}, on_object.position[1] = 1;   // (the model's centre: the bound's)
    me::UserLight on_bone;
    on_bone.id = "u3", on_bone.anchor = {false, 0xA1, "Head"}, on_bone.kind = me::LightKind::kSpot, on_bone.direction[0] = 1, on_bone.direction[1] = 0;
    me::UserLight missing_object;
    missing_object.id = "u4", missing_object.anchor = {false, 0xFF, ""};
    me::UserLight missing_bone;
    missing_bone.id = "u5", missing_bone.anchor = {false, 0xA1, "Nope"};
    me::UserLight rect;
    rect.id = "u6", rect.kind = me::LightKind::kRectangle, rect.extent[0] = 3, rect.extent[1] = 1;
    edits.lights = {world, on_object, on_bone, missing_object, missing_bone, rect};
    me::Emissive e1, e2;
    e1.object = 0xA1, e1.material = "M", e2.actor = "Obj_Lamp", e2.material = "Gone";
    edits.emissive = {e1, e2};
    MergeInput in = input(game, edits, t);
    in.emissive_exists = [](const me::Emissive& e) { return e.material == "M"; };
    MergeReport rep;
    const std::vector<ResolvedLight> out = merge(in, &rep);
    CHECK("the user's lights follow the game's, by id", out.size() == 10 && out[4].id == "u2" && out[5].id == "u3" && out[6].id == "u4" && out[9].id == "u10");
    CHECK("source and index", out[4].source == Source::kUser && out[4].user && out[4].changed && out[4].user_index == 1 && out[4].source_index == 0 && out[9].source_index == 5);
    CHECK("world light", near3(out[9].position, 5, 6, 7) && out[9].frame == "world" && out[9].name == "u10 far");
    // (the object at (10,0,0) turned 90 about y; the model's centre (0,1,0): (10,1,0))
    CHECK("on an object", near3(out[4].position, 10, 1, 0) && out[4].frame == "object Obj_Lamp" && out[4].object == 0xA1);
    // (on the bone: the bone's origin is (0,1,0) in the model: the same; the spot's direction (1,0,0) goes to (0,0,-1))
    CHECK("on a bone", near3(out[5].position, 10, 1, 0) && near3(out[5].direction, 0, 0, -1) && out[5].frame == "bone Head of Obj_Lamp");
    CHECK("on a missing object", !out[6].placed && rep.missing.size() >= 1);
    CHECK("on a missing bone", out[7].placed && near3(out[7].position, 10, 0, 0));
    bool a = false, b = false, c = false;
    for (const std::string& m : rep.missing)
        a = a || m.find("light u4: object 00000000000000ff is not in the scene") != std::string::npos,
        b = b || m.find("light u5: no bone Nope") != std::string::npos, c = c || m.find("emissive actor:Obj_Lamp / Gone") != std::string::npos;
    CHECK("reported, and kept", a && b && c && rep.missing.size() == 3 && edits.lights.size() == 6 && edits.emissive.size() == 2);
    // (a rectangle of the user's: the normal (0,-1,0), the axes from it, the extents as given)
    CHECK("user rectangle", near(out[8].half_extent[0], 3) && near(eg::length(eg::from(out[8].axis_u)), 1) &&
                                near3(out[8].direction, 0, -1, 0) &&
                                near(eg::dot(eg::cross(eg::from(out[8].axis_u), eg::from(out[8].axis_v)), eg::from(out[8].direction)), 1));
    {   // resolved world position = the object's transform x the offset, for an object turned about all three axes and scaled (invented numbers)
        ObjectTable t3;
        ObjectInfo o;
        o.actor = "Obj_Turned", o.pose.position[0] = 3, o.pose.position[1] = 4, o.pose.position[2] = 5, o.pose.rotation[0] = 0.3f, o.pose.rotation[1] = -1.2f, o.pose.rotation[2] = 2.5f;
        o.pose.scale[0] = o.pose.scale[1] = o.pose.scale[2] = 1.5f;
        t3.info.push_back(o);
        t3.by_hash[0xB1] = 0;
        me::SceneEdits e3;
        me::UserLight u;
        u.id = "u1", u.anchor = {false, 0xB1, ""}, u.position[0] = 0.2f, u.position[1] = 0.5f, u.position[2] = -0.3f;
        e3.lights = {u};
        for (int order = 0; order < eg::kRotOrders; order++) {
            MergeInput in3 = input({}, e3, t3);
            in3.rot.order = (eg::RotOrder)order;
            const auto out3 = merge(in3, nullptr);
            const eg::V want = eg::object_point(o.pose, in3.rot, {0.2f, 0.5f, -0.3f});
            CHECK("resolved = transform x offset", out3.size() == 1 && near3(out3[0].position, want.x, want.y, want.z, 1e-5f));
            // (by hand for the pure scale and the position when the angles are 0: 3 + 1.5 * 0.2, 4 + 1.5 * 0.5, 5 + 1.5 * -0.3)
        }
        eg::Pose flat;
        flat.position[0] = 3, flat.position[1] = 4, flat.position[2] = 5, flat.scale[0] = flat.scale[1] = flat.scale[2] = 1.5f;
        const eg::V plain = eg::object_point(flat, eg::RotationConv{}, {0.2f, 0.5f, -0.3f});
        CHECK("by hand with no turn", near(plain.x, 3.3f) && near(plain.y, 4.75f) && near(plain.z, 4.55f));
    }
    // (a light turned off: still in the list, not enabled)
    edits.lights[0].enabled = false;
    CHECK("disabled user light", !by_id(merge(in, nullptr), "u10")->enabled);
    return 0;
}

static int test_edits() {
    const ObjectTable t = objects();
    const std::vector<GameLight> game = game_set();
    me::SceneEdits edits;
    EditValue v;
    std::vector<ResolvedLight> out = merge(input(game, edits, t), nullptr);
    // ---- a shipped light: an override of only what changed ----
    v.f[0] = 12;
    CHECK("edit", edit_field(&edits, out[0], game, Field::kIntensity, v) == EditResult::kOk && edits.overrides.size() == 1);
    CHECK("only the intensity", *edits.overrides[0].intensity == 12 && !edits.overrides[0].color && !edits.overrides[0].position && !edits.overrides[0].disabled);
    out = merge(input(game, edits, t), nullptr);
    CHECK("shows", out[0].local.intensity == 12 && out[0].changed);
    v.f[0] = 1, v.f[1] = 2, v.f[2] = 3;
    edit_field(&edits, out[0], game, Field::kColor, v);
    CHECK("two fields", edits.overrides.size() == 1 && edits.overrides[0].color && edits.overrides[0].intensity);
    // (back to the game's value: the field leaves the override; an override with nothing in it is removed)
    v.f[0] = 5;
    edit_field(&edits, out[0], game, Field::kIntensity, v);
    CHECK("back to the game's value", !edits.overrides[0].intensity && edits.overrides.size() == 1);
    v.f[0] = game[0].v.color[0], v.f[1] = game[0].v.color[1], v.f[2] = game[0].v.color[2];
    edit_field(&edits, out[0], game, Field::kColor, v);
    CHECK("an empty override is removed", edits.overrides.empty());
    v.f[0] = 5;
    edit_field(&edits, out[0], game, Field::kIntensity, v);
    CHECK("no override made for the game's own value", edits.overrides.empty());
    // ---- disable, and enable again ----
    v.on = false;
    edit_field(&edits, out[1], game, Field::kEnabled, v);
    CHECK("disable", edits.overrides.size() == 1 && edits.overrides[0].disabled);
    out = merge(input(game, edits, t), nullptr);
    CHECK("disabled shows", !out[1].enabled && out[1].disabled_by_user);
    v.on = true;
    edit_field(&edits, out[1], game, Field::kEnabled, v);
    CHECK("enable again removes it", edits.overrides.empty());
    // ---- a label of a shipped light has no use; a stale index is refused ----
    v.text = "x";
    CHECK("not applicable", edit_field(&edits, out[0], game, Field::kLabel, v) == EditResult::kNotApplicable && edit_field(&edits, out[0], game, Field::kRoll, v) == EditResult::kNotApplicable);
    ResolvedLight bad;
    bad.game_index = 99;
    CHECK("no such light", edit_field(&edits, bad, game, Field::kIntensity, v) == EditResult::kNoSuchLight);
    // ---- reset ----
    v.f[0] = 99;
    edit_field(&edits, out[0], game, Field::kRange, v), edit_field(&edits, out[0], game, Field::kRadius, v);
    CHECK("reset", reset_override(&edits, game[0].key) && edits.overrides.empty() && !reset_override(&edits, game[0].key));
    // ---- the baked light's override carries the checksum ----
    v.f[0] = 1, v.f[1] = 2;
    edit_field(&edits, out[3], game, Field::kExtent, v);
    CHECK("baked key", edits.overrides.size() == 1 && edits.overrides[0].key.checksum == game[3].key.checksum && edits.overrides[0].key.baked_kind == "rectangle" && edits.overrides[0].key.index == 7);
    edits.overrides.clear();
    // ---- a user's light: added on an object, edited, duplicated, deleted ----
    const std::string id1 = add_user_light(&edits, me::LightKind::kPoint, 0xA1, "", t.find(0xA1), nullptr);
    const std::string id2 = add_user_light(&edits, me::LightKind::kSpot, 0xA1, "Head", t.find(0xA1), nullptr);
    const std::string id3 = add_user_light(&edits, me::LightKind::kPoint, 0, "", nullptr, (const float[3]){1, 2, 3});
    CHECK("ids", id1 == "u1" && id2 == "u2" && id3 == "u3");
    CHECK("at the bound's centre", edits.lights[0].position[1] == 1 && edits.lights[0].anchor.object == 0xA1 && !edits.lights[0].anchor.world);
    CHECK("at the bone's origin", edits.lights[1].position[1] == 0 && edits.lights[1].anchor.bone == "Head" && edits.lights[1].kind == me::LightKind::kSpot && edits.lights[1].outer == 40);
    CHECK("in the world", edits.lights[2].anchor.world && edits.lights[2].position[2] == 3);
    out = merge(input(game, edits, t), nullptr);
    v.f[0] = 0.5f, v.f[1] = 0.25f, v.f[2] = 0;
    CHECK("user colour", edit_field(&edits, *by_id(out, "u1"), game, Field::kColor, v) == EditResult::kOk && edits.lights[0].color[1] == 0.25f && edits.overrides.empty());
    v.f[0] = 77;
    edit_field(&edits, *by_id(out, "u1"), game, Field::kIntensity, v);
    v.text = "pane", v.on = false;
    edit_field(&edits, *by_id(out, "u1"), game, Field::kLabel, v), edit_field(&edits, *by_id(out, "u1"), game, Field::kEnabled, v);
    CHECK("user fields", edits.lights[0].intensity == 77 && edits.lights[0].label == "pane" && !edits.lights[0].enabled);
    const std::string dup = duplicate_user_light(&edits, "u1");
    CHECK("duplicate", dup == "u4" && edits.find_light("u4")->label == "pane copy" && edits.find_light("u4")->intensity == 77 && duplicate_user_light(&edits, "u99").empty());
    CHECK("delete", delete_user_light(&edits, "u2") && !delete_user_light(&edits, "u2") && edits.lights.size() == 3 && edits.next_id() == "u5");
    // ---- emissive and ambient ----
    CHECK("emissive made", set_emissive(&edits, 0xA1, "", "Mat", true, 4, std::array<float, 3>{1, 1, 0}, "") && edits.emissive.size() == 1);
    CHECK("emissive changed", !set_emissive(&edits, 0xA1, "ignored", "Mat", false, 2, std::nullopt, "tex") && edits.emissive.size() == 1 && !edits.emissive[0].enabled &&
                                  edits.emissive[0].strength == 2 && !edits.emissive[0].color && edits.emissive[0].actor.empty());
    CHECK("emissive of an actor", set_emissive(&edits, 0, "Obj_Lamp", "Mat", true, 1, std::nullopt, "") && edits.emissive.size() == 2);
    CHECK("emissive removed", remove_emissive(&edits, 0xA1, "", "Mat") && !remove_emissive(&edits, 0xA1, "", "Mat") && edits.emissive.size() == 1);
    // the shape level: an entry for one shape of the object, apart from the material's own and from another shape's (names as long as the game's)
    const std::string shape_a = "group3_group2_pCube5_1__Mt_Land_Castle_Wall_Brick_A_Low", shape_b = "Box_12__Mt_Land_Castle_Props_A1";
    CHECK("shape entry made", set_emissive(&edits, 0xB2, "", "Mat", true, 1, std::nullopt, "", "", shape_a) && set_emissive(&edits, 0xB2, "", "Mat", true, 1, std::nullopt, "", "", shape_b) && edits.emissive.size() == 3);
    CHECK("shape entry found by its shape", edits.find_emissive(0xB2, "", "Mat", "", shape_a) && edits.find_emissive(0xB2, "", "Mat", "", shape_a)->shape == shape_a && !edits.find_emissive(0xB2, "", "Mat"));
    CHECK("shape entry removed alone", remove_emissive(&edits, 0xB2, "", "Mat", "", shape_a) && edits.emissive.size() == 2 && edits.find_emissive(0xB2, "", "Mat", "", shape_b));
    // a new light is visible at once: about 8 m of reach at the exposure, a 0.2 m source, a warm white
    {
        me::SceneEdits fresh;
        const float at[3] = {1, 2, 3};
        const std::string id = add_user_light(&fresh, me::LightKind::kPoint, 0, "", nullptr, at, 0.00534f);
        const me::UserLight* made = fresh.find_light(id);
        CHECK("new light: the default reach", made && std::fabs(std::sqrt(made->intensity * 0.00534f / 0.3f) - mkwvk::editor_light_scale::kDefaultReach) < 0.01f);
        CHECK("new light: 0.2 m source, warm white", made && made->radius == 0.2f && made->color[0] == 1.0f && made->color[2] < made->color[0] && made->color[2] > 0.0f);
        const std::string id2 = add_user_light(&fresh, me::LightKind::kSpot, 0, "", nullptr, at);
        CHECK("new light without an exposure: the stand-in, still visible", fresh.find_light(id2) && fresh.find_light(id2)->intensity > 3000.0f);
    }
    return 0;
}

static me::Mat4 perspective() {
    me::Mat4 p;
    std::memset(p.m, 0, sizeof p.m);
    const float n = 1, f = 101;
    p.m[0] = 1, p.m[5] = 1, p.m[10] = -(f + n) / (f - n), p.m[11] = -2 * f * n / (f - n), p.m[14] = -1;
    return p;
}

/// The ray tracing values: edits of a user's light and of a shipped one (an override holding the whole rt block, removed when it is all defaults),
/// held to their ranges, an emissive mark's fields, and the verbs
static int test_rt_values() {
    const ObjectTable t = objects();
    const std::vector<GameLight> game = game_set();
    me::SceneEdits edits;
    std::vector<ResolvedLight> out = merge(input(game, edits, t), nullptr);
    CHECK("defaults", out[0].rt.is_default());
    EditValue v;
    v.f[0] = 0.4f;
    CHECK("size on a shipped light", edit_field(&edits, out[0], game, Field::kRtSize, v) == EditResult::kOk && edits.overrides.size() == 1 && edits.overrides[0].rt && edits.overrides[0].rt->size == 0.4f &&
                                         !edits.overrides[0].intensity);
    v.f[0] = 200;
    edit_field(&edits, out[0], game, Field::kRtSpread, v);
    CHECK("spread held to 90", edits.overrides[0].rt->beam.spread == 90 && edits.overrides[0].rt->size == 0.4f);
    v.f[0] = -3;
    edit_field(&edits, out[0], game, Field::kRtReach, v);
    CHECK("reach held to 0", edits.overrides[0].rt->beam.reach == 0);
    out = merge(input(game, edits, t), nullptr);
    CHECK("merged", out[0].rt.size == 0.4f && out[0].changed);
    // (back to every default: the override is removed)
    v.f[0] = 0;
    edit_field(&edits, out[0], game, Field::kRtSize, v);
    CHECK("all defaults removes the override", edits.overrides.empty());
    // a user's light
    const std::string id = add_user_light(&edits, me::LightKind::kRectangle, 0, "", nullptr, (const float[3]){0, 0, 0});
    out = merge(input(game, edits, t), nullptr);
    const ResolvedLight& u = *by_id(out, id);
    v.text = "tilted";
    CHECK("mode", edit_field(&edits, u, game, Field::kRtMode, v) == EditResult::kOk && edits.lights[0].rt.beam.mode == me::EmitMode::kTilted);
    v.text = "left";
    CHECK("a bad side", edit_field(&edits, u, game, Field::kRtSide, v) == EditResult::kNotApplicable && edits.lights[0].rt.beam.side == me::EmitSide::kFront);
    v.text = "both";
    edit_field(&edits, u, game, Field::kRtSide, v);
    v.f[0] = 120, v.f[1] = -10;
    edit_field(&edits, u, game, Field::kRtTilt, v);
    v.on = false;
    edit_field(&edits, u, game, Field::kRtShadows, v);
    v.f[0] = 2.5f;
    edit_field(&edits, u, game, Field::kRtStrength, v);
    const me::RtLight& r = edits.lights[0].rt;
    CHECK("user values", r.beam.side == me::EmitSide::kBoth && r.beam.tilt[0] == 90 && r.beam.tilt[1] == -10 && !r.shadows && r.strength == 2.5f);
    // an emissive mark
    me::Emissive e;
    e.actor = "A", e.material = "M";
    const float two[2] = {20, -5};
    CHECK("blur", set_emissive_field(&e, "blur", two, "") && e.blur == 1 && set_emissive_field(&e, "blur", (const float[2]){0.25f, 0}, "") && e.blur == 0.25f);
    CHECK("emissive beam", set_emissive_field(&e, "rt-tilt", two, "") && e.beam.tilt[0] == 20 && e.beam.tilt[1] == -5 && set_emissive_field(&e, "rt-mode", two, "sun") && e.beam.mode == me::EmitMode::kSun &&
                               set_emissive_field(&e, "rt-spread", (const float[2]){30, 0}, "") && e.beam.spread == 30 && set_emissive_field(&e, "rt-side", two, "back") && e.beam.side == me::EmitSide::kBack &&
                               set_emissive_field(&e, "condition", two, "night") && e.condition == "night");
    CHECK("not emissive fields", !set_emissive_field(&e, "rt-size", two, "") && !set_emissive_field(&e, "rt-mode", two, "up") && !set_emissive_field(&e, "nonsense", two, ""));
    // the verbs
    std::vector<el::ScriptAction> a;
    std::string err;
    CHECK("rt verbs", el::parse_script("1:set rt-size 0.3; 2:set rt-strength 2; 3:set rt-shadows off; 4:set rt-spread 45; 5:set rt-mode tilted; 6:set rt-tilt 10 20; 7:set rt-side both; 8:set rt-reach 3; "
                                       "9:emissive-set Mat blur 0.5; 10:emissive-set Mat rt-tilt 5 6; 11:emissive-set Mat rt-mode sun; 12:emissive-set Mat condition by night; 13:rt-report; 14:set-kind spot; 15:ui-click reload; 16:show-rt; 17:reload-map",
                                       &a, &err) && a.size() == 17);
    for (const char* b : {"1:set rt-size", "1:set rt-shadows maybe", "1:set rt-mode up", "1:set rt-tilt 1", "1:set rt-side left", "1:emissive-set Mat", "1:emissive-set Mat blur x", "1:emissive-set Mat rt-tilt 1",
                          "1:emissive-set Mat rt-mode up", "1:emissive-set Mat colour 1", "1:rt-report now", "1:set-kind cone", "1:set-kind", "1:ui-click save", "1:ui-click", "1:show-rt now", "1:reload-map now"})
        CHECK(b, !el::parse_script(b, &a, &err) && !err.empty());
    return 0;
}

static int test_markers_and_lists() {
    const ObjectTable t = objects();
    std::vector<GameLight> game = {placed("G", "near", 0, 0, -10, 1), placed("G", "far", 0, 0, -20, 1), placed("G", "behind", 0, 0, 5, 1), placed("G", "side", 100, 0, -10, 1),
                                   baked_rect(0, 0, 1, -12)};
    me::SceneEdits edits;
    const std::vector<ResolvedLight> lights = merge(input(game, edits, t), nullptr);
    bool kinds[kSources] = {true, true, true, true, true, true};
    LightMarkerCounts counts;
    const me::Vec3 eye{0, 0, 0};
    const mkwvk::PresentRect rect{0, 0, 200, 200};
    me::DepthConvention conv;
    auto m = select_light_markers(lights, kinds, perspective(), eye, 100, conv, rect, 100, &counts);
    CHECK("inside the picture and in front", m.size() == 3 && m[0].index == 0 && m[1].index == 4 && m[2].index == 1);
    CHECK("sorted nearest first", m[0].distance == 10 && near(m[0].x, 100) && near(m[0].y, 100));
    CHECK("counts", counts.in_range[0] == 3 && counts.drawn[0] == 2 && counts.in_range[4] == 1 && counts.drawn[4] == 1);
    m = select_light_markers(lights, kinds, perspective(), eye, 15, conv, rect, 100, &counts);
    CHECK("the marker distance", m.size() == 2 && counts.in_range[0] == 2);
    kinds[(int)Source::kBakedRect] = false;
    m = select_light_markers(lights, kinds, perspective(), eye, 100, conv, rect, 100, &counts);
    CHECK("a source off", m.size() == 2 && counts.in_range[4] == 0 && counts.drawn[4] == 0);
    kinds[(int)Source::kBakedRect] = true;
    m = select_light_markers(lights, kinds, perspective(), eye, 100, conv, rect, 1, &counts);
    CHECK("capped to the nearest", m.size() == 1 && m[0].index == 0);
    // ---- clicking ----
    m = select_light_markers(lights, kinds, perspective(), eye, 100, conv, rect, 100, nullptr);
    CHECK("pick", pick_light_marker(m, 102, 101, 14) == 0 && pick_light_marker(m, 150, 150, 14) == -1 && pick_light_marker({}, 0, 0, 14) == -1);
    // ---- the lists ----
    const auto rows = list_lights(lights, Source::kPlaced, "", &eye, 10);
    CHECK("sorted by distance", rows.size() == 4 && rows[0].index == 2 && rows[0].distance == 5 && rows[1].index == 0 && rows[3].index == 3);
    CHECK("filtered", list_lights(lights, Source::kPlaced, "FAR", &eye, 10).size() == 1 && list_lights(lights, Source::kPlaced, "zzz", &eye, 10).empty());
    const auto blind = list_lights(lights, Source::kPlaced, "", nullptr, 10);
    CHECK("no camera: the source's order", blind.size() == 4 && blind[0].index == 0 && blind[1].index == 1 && blind[0].distance < 0);
    CHECK("capped", list_lights(lights, Source::kPlaced, "", &eye, 2).size() == 2);
    const auto n = count_by_source(lights);
    CHECK("counts by source", n[0] == 4 && n[4] == 1 && n[5] == 0);
    CHECK("find", find_light(lights, Source::kPlaced, "2") == 2 && find_light(lights, Source::kPlaced, "far") == 1 && find_light(lights, Source::kBakedRect, "0") == 4 &&
                      find_light(lights, Source::kPlaced, "9") == -1 && find_light(lights, Source::kUser, "0") == -1 && find_light(lights, Source::kPlaced, "nothing") == -1);
    Source s;
    CHECK("tokens", source_from_token("baked-spot", &s) && s == Source::kBakedSpot && !source_from_token("sun", &s) && std::string(source_token(Source::kRig)) == "object");
    // ---- labels: one that would overlap a placed one is left out; touching is not overlapping; the forced one stays ----
    LabelPlacer lp;
    CHECK("first label", lp.place(10, 10, 50, 12));
    CHECK("overlapping: left out", !lp.place(40, 15, 50, 12) && !lp.place(10, 10, 5, 5));
    CHECK("touching: placed", lp.place(60, 10, 30, 12) && lp.place(10, 22, 50, 12));
    CHECK("forced", lp.place(20, 12, 10, 10, true) && !lp.place(22, 14, 3, 3));
    lp.reset();
    CHECK("reset", lp.place(10, 10, 50, 12));
    // ---- the windows cover markers ----
    const std::vector<ScreenRect> windows = {{0, 0, 50, 200}, {150, 150, 200, 200}};
    CHECK("covered", covered(windows, 10, 10) && covered(windows, 160, 160) && !covered(windows, 100, 100) && !covered(windows, 50, 10) && !covered({}, 0, 0));
    return 0;
}

static int test_verbs() {
    std::vector<el::ScriptAction> a;
    std::string err;
    CHECK("all verbs", el::parse_script("5:select-light placed 3; 6:select-light baked-rect window; 7:set intensity 4; 8:set color 1 0.5 0; 9:set label a b c; 10:add-light; "
                                         "11:add-light spot Head; 12:disable-light; 13:enable-light; 14:reset-light; 15:duplicate-light; 16:delete-light; 17:markers baked-point off; "
                                         "18:calibrate rotation-order YZX; 19:calibrate rect-extent whole; 20:calibrate boxes on; 20:calibrate box-distance 12.5; 21:emissive Mat 3 1 0.5 0.2; 22:emissive Mat off; "
                                         "23:ambient fixed 0.2 0.3 0.4 2; 23:ambient fixed 0.5 0.5 0.6 0.1 0.1 0.2; 23:ambient fixed 0.5 0.5 0.6 0.1 0.1 0.2 3; 24:ambient palette; 25:windows off; 26:drag x 0.5; 26:drag z -2 frame fine; 27:tab lights; 27:hover-actor Obj_Bed; 27:click-actor Obj_Lamp 24 0; 27:hover 640,360; 28:hover off; 29:report",
                                         &a, &err) && a.size() == 32 && a[2].args == "intensity 4" && a[5].verb == "add-light" && a[5].args.empty() && a[4].args == "label a b c");
    const char* const bad[] = {"1:select-light", "1:select-light sun 3", "1:select-light placed", "1:set", "1:set intensity", "1:set intensity x", "1:set position 1 2", "1:set weight 3",
                               "1:set enabled maybe", "1:set label", "1:markers placed", "1:markers moon on", "1:markers placed maybe", "1:calibrate rotation-order QQQ",
                               "1:calibrate rect-extent big", "1:calibrate rect-normal", "1:calibrate unknown 1", "1:calibrate boxes 2", "1:calibrate box-distance 0", "1:calibrate box-distance x", "1:emissive", "1:emissive Mat 1 2",
                               "1:emissive Mat x", "1:ambient", "1:ambient fixed 1 2", "1:ambient fixed 1 2 3 4 5", "1:ambient fixed 1 2 3 4 5 6 7 8", "1:ambient palette 1", "1:ambient sky_average 1 2", "1:ambient dusk", "1:disable-light now",
                               "1:set intensity nan", "1:windows", "1:windows maybe", "1:drag", "1:drag w 1", "1:drag x", "1:drag x far", "1:drag x 1 slow", "1:drag x 1 frame fine extra", "1:hover", "1:hover 5", "1:hover 1,2,3 4", "1:hover now", "1:tab", "1:tab maps", "1:click-actor", "1:click-actor A 1", "1:hover-actor A x y"};
    for (const char* b : bad) CHECK(b, !el::parse_script(b, &a, &err) && !err.empty());
    CHECK("old verbs still parse", el::parse_script("1:click 3,4; 2:select-name Lamp; 3:report", &a, &err) && a.size() == 3);
    CHECK("an unknown verb", !el::parse_script("1:fly", &a, &err) && err.find("unknown verb") != std::string::npos);
    // ---- the command file of a check: items with no times, run at once, the file taken ----
    CHECK("commands to script", el::commands_to_script(" set intensity 3 ;\n select-light user 0;; \n", 12) == "12:set intensity 3;12:select-light user 0" && el::commands_to_script(" ; \n", 5).empty());
    CHECK("they parse", el::parse_script(el::commands_to_script("select-light placed 1\nset intensity 9\nreport", 40), &a, &err) && a.size() == 3 && a[0].at == 40);
    const std::string path = (std::filesystem::temp_directory_path() / "longshot_editor_commands_test.txt").string();
    std::string text;
    CHECK("no file", !el::take_commands(path, &text) && !el::take_commands("", &text));
    {
        FILE* f = std::fopen(path.c_str(), "wb");
        std::fputs("windows off; report", f);
        std::fclose(f);
    }
    CHECK("taken, and gone", el::take_commands(path, &text) && text == "windows off; report" && !el::take_commands(path, &text));
    CHECK("words", split_words("  a  bb\tc ").size() == 3 && rest_after_words("set label  two  words ", 2) == "two  words" && rest_after_words("a", 1).empty());
    return 0;
}

// ---- a snapshot made by hand (what host/map_editor_light_snap.h makes), flattened ----
static int test_snapshot() {
    static MkwVkMapObject objs[2];
    std::memset(objs, 0, sizeof objs);
    objs[0].hash = 0xA1, objs[0].actor = "Obj_Lamp", objs[0].position[0] = 10, objs[0].rotation[1] = kHalfPi, objs[0].scale[0] = objs[0].scale[1] = objs[0].scale[2] = 1;
    objs[1].hash = 0xB2, objs[1].actor = "Obj_Rock", objs[1].scale[0] = objs[1].scale[1] = objs[1].scale[2] = 1;
    static MkwVkMapBone bones[2];
    std::memset(bones, 0, sizeof bones);
    bones[0].name = "Root", bones[0].parent = -1, bones[0].world[0] = bones[0].world[5] = bones[0].world[10] = 1;
    bones[1].name = "Head", bones[1].parent = 0, bones[1].world[0] = bones[1].world[5] = bones[1].world[10] = 1, bones[1].world[7] = 1;
    static MkwVkMapMaterial mats[1];
    std::memset(mats, 0, sizeof mats);
    mats[0].name = "Mat_Glass";
    static MkwVkMapModel model;
    std::memset(&model, 0, sizeof model);
    model.project = "P", model.name = "M", model.actor = "Obj_Lamp", model.reason = "", model.has_bound = 1;
    model.bound_min[0] = model.bound_min[2] = -1, model.bound_max[0] = model.bound_max[2] = 1, model.bound_max[1] = 2;
    static MkwVkMapShape shapes[2];
    std::memset(shapes, 0, sizeof shapes);
    shapes[0].name = "Frame", shapes[0].material = 0, shapes[0].bone = 1, shapes[0].has_box = 1, shapes[0].box_center[1] = 1, shapes[0].box_extent[0] = shapes[0].box_extent[1] = shapes[0].box_extent[2] = 1;
    shapes[1].name = "Skinned", shapes[1].bone = 0, shapes[1].skinned = 1, shapes[1].has_box = 1, shapes[1].box_center[0] = 5, shapes[1].box_extent[0] = 2;
    model.shape_count = 2, model.shapes = shapes;
    model.bone_count = 2, model.bones = bones, model.material_count = 1, model.materials = mats;
    static int32_t object_models[2] = {0, -1};
    static MkwVkMapModels models;
    std::memset(&models, 0, sizeof models);
    models.count = 1, models.models = &model, models.object_model = object_models;
    static MkwVkMapPlacedLight pl[4];
    std::memset(pl, 0, sizeof pl);
    pl[0].group = "Grp", pl[0].key = "Lamp", pl[0].kind = HOS_LIGHT_SPOT, pl[0].has_direction = 1, pl[0].direction[1] = -1, pl[0].position[1] = 3;
    pl[0].p.found = 1, pl[0].p.color[0] = 1, pl[0].p.color[1] = 0.5f, pl[0].p.intensity = 20, pl[0].p.attenuation_distance = 9, pl[0].p.inner_angle = 15, pl[0].p.outer_angle = 30, pl[0].p.source_radius = 0.2f;
    // (the feed's own: a light of the user and two spares, under the names header's names of scene "Scene": not the game's, left out; a name of another scene, or a shipped light that
    // merely starts with ML_, is)
    for (int k = 1; k < 4; k++) pl[k] = pl[0];
    pl[1].key = "ML_Scene_u3", pl[2].key = "ML_Scene_SpareSpot00", pl[3].key = "ML_Other_u3";
    static MkwVkMapRigLight rg[3];
    std::memset(rg, 0, sizeof rg);
    rg[0].object = 0, rg[0].key = "actor:Obj_Lamp", rg[0].bone = "Head", rg[0].bone_found = "Head", rg[0].slot = 0, rg[0].has_bone_pose = 1;
    std::memcpy(rg[0].bone_world, bones[1].world, sizeof rg[0].bone_world);
    rg[0].p.has = HOS_LP_OFFSET, rg[0].p.offset[0] = 1, rg[0].p.intensity = 4, rg[0].p.found = 1;
    rg[1].object = 0, rg[1].key = "actor:Obj_Lamp", rg[1].bone = "Gone", rg[1].bone_found = "", rg[1].slot = 1;
    rg[1].object = 77;   // (an object that is not there: the entry is skipped, not trusted)
    rg[2].object = 0, rg[2].key = "actor:Obj_Lamp", rg[2].bone = "Root", rg[2].bone_found = "Root", rg[2].slot = 0, rg[2].has_bone_pose = 1;   // (on Root: no bone pose)
    rg[2].bone_world[0] = rg[2].bone_world[5] = rg[2].bone_world[10] = 1, rg[2].bone_world[7] = 9;   // (a pose that would show if it were applied)
    static MkwVkMapBakedLight bk[1];
    std::memset(bk, 0, sizeof bk);
    bk[0].kind = HOS_BAKED_RECT, bk[0].position[1] = 5, bk[0].axis_u[0] = 1, bk[0].axis_v[2] = 1, bk[0].direction[1] = -1, bk[0].extent[0] = 2, bk[0].extent[1] = 1, bk[0].color[0] = 7;
    static MkwVkMapLighting light;
    std::memset(&light, 0, sizeof light);
    light.reason = "", light.placed_count = 4, light.placed = pl, light.rig_count = 3, light.rig = rg, light.baked_count[HOS_BAKED_RECT] = 1, light.baked[HOS_BAKED_RECT] = bk;
    static MkwVkMapSnapshot snap;
    std::memset(&snap, 0, sizeof snap);
    snap.scene = "Scene", snap.generation = 1, snap.count = 2, snap.objects = objs, snap.lighting = &light, snap.models = &models;
    CHECK("has lighting", snapshot_has_lighting(&snap) && !snapshot_has_lighting(nullptr));
    const std::vector<GameLight> game = game_lights(&snap);
    CHECK("five lights (our own placed lights are left out, the rig entry for an object that is not there is skipped)", game.size() == 5 && game[0].key.key == "Lamp" && game[1].key.key == "ML_Other_u3");
    CHECK("placed", game[0].source == Source::kPlaced && game[0].kind == Kind::kSpot && game[0].key.group == "Grp" && game[0].key.key == "Lamp" && game[0].v.intensity == 20 && game[0].v.range == 9 &&
                        game[0].v.inner == 15 && game[0].v.outer == 30 && game[0].has_direction && game[0].v.direction[1] == -1 && game[0].name == "Grp / Lamp");
    CHECK("rig", game[2].source == Source::kRig && game[2].object == 0xA1 && game[2].key.bone == "Head" && game[2].key.slot == 0 && game[2].has_bone_pose && game[2].bone_world[7] == 1 &&
                      game[2].v.position[0] == 1 && game[2].pose.position[0] == 10 && game[2].pose.rotation[1] == kHalfPi && game[2].name == "Obj_Lamp / actor:Obj_Lamp @ Head");
    CHECK("on Root: no bone pose", game[3].source == Source::kRig && game[3].bone == "Root" && !game[3].has_bone_pose);
    CHECK("baked rectangle", game[4].source == Source::kBakedRect && game[4].has_axes && game[4].key.baked_kind == "rectangle" && game[4].key.index == 0 &&
                                 game[4].key.checksum == baked_checksum(bk[0].position) && game[4].v.extent[0] == 2 && game[4].v.color[0] == 7 && game[4].v.intensity == 1);
    const ObjectTable table = object_table(&snap);
    CHECK("object table", table.info.size() == 2 && table.find(0xA1) && table.find(0xA1)->has_bound && table.find(0xA1)->bound_max[1] == 2 && !table.find(0xB2)->has_bound && !table.find(0xCC));
    // (shape boxes: the first hangs on bone 1, which is 1 up: its centre (0,1,0) becomes (0,2,0); the skinned one stays in the model's space)
    CHECK("shape boxes", table.find(0xA1)->shapes.size() == 2 && table.find(0xA1)->shape_names[0] == "Frame" && near(table.find(0xA1)->shapes[0].center.y, 2) && near(table.find(0xA1)->shapes[0].half.x, 1) &&
                             near(table.find(0xA1)->shapes[1].center.x, 5) && near(table.find(0xA1)->shapes[1].half.x, 2) && table.find(0xB2)->shapes.empty());
    {   // the emitting face of a material: of two shapes that use it, the larger face's (here the shapes are boxes of an object turned 90 degrees about y)
        ObjectInfo o;
        o.pose.rotation[1] = kHalfPi;
        eg::ModelBox small, big;
        small.center = {0, 0, 0}, small.half = {0.5f, 0.5f, 0.05f};
        big.center = {1, 0, 0}, big.half = {2, 1, 0.1f};
        o.shapes = {small, big, small}, o.shape_names = {"a", "b", "c"}, o.shape_materials = {"Glass", "Glass", "Wood"};
        eg::EmitFace f;
        std::string shape;
        CHECK("emissive face found", emissive_face(o, "Glass", eg::RotationConv{}, &f, &shape) && shape == "b" && near(f.hu, 2) && near(f.hv, 1));
        // (the box's +z normal turned 90 degrees about y under ZYX is +x; its centre (1,0,0) becomes (0,0,-1))
        CHECK("emissive face in the world", near(f.normal.x, 1) && near(f.normal.z, 0) && near(f.centre.z, -1));
        CHECK("no such material", !emissive_face(o, "Nope", eg::RotationConv{}, &f, &shape));
    }
    CHECK("bone lookup", table.find(0xA1)->bone("Head") && table.find(0xA1)->bone("Head")[7] == 1 && !table.find(0xA1)->bone("Nope") && !table.find(0xB2)->bone);
    me::Emissive glass, wrong, actor;
    glass.object = 0xA1, glass.material = "Mat_Glass", wrong.object = 0xA1, wrong.material = "Nope", actor.actor = "Obj_Lamp", actor.material = "Mat_Glass";
    CHECK("emissive targets", emissive_target_exists(&snap, table, glass) && !emissive_target_exists(&snap, table, wrong) && emissive_target_exists(&snap, table, actor) &&
                                  !emissive_target_exists(nullptr, table, glass));
    CHECK("model of an object", object_model(&snap, 0) == &model && !object_model(&snap, 1) && !object_model(&snap, 5));
    // ---- a snapshot from a host without the lighting: nothing, no crash ----
    snap.lighting = nullptr, snap.models = nullptr;
    CHECK("no lighting", game_lights(&snap).empty() && object_table(&snap).info.size() == 2 && !object_table(&snap).find(0xA1)->has_bound);
    // ---- the whole way: the snapshot's lights merged, on the object, with a user's light and an override ----
    snap.lighting = &light, snap.models = &models;
    const std::vector<GameLight> g2 = game_lights(&snap);
    me::SceneEdits edits;
    me::Override o;
    o.key = g2[0].key, o.intensity = 50.0f;
    edits.overrides = {o};
    const ObjectTable t2 = object_table(&snap);
    const std::vector<ResolvedLight> out = merge(input(g2, edits, t2), nullptr);
    CHECK("merged", out.size() == 5 && out[0].local.intensity == 50 && out[0].changed && out[4].source == Source::kBakedRect);
    // (the rig light: offset (1,0,0), the bone 1 up: (1,1,0); Ry(90): (0,1,-1); plus (10,0,0))
    CHECK("rig light in the world", near3(out[2].position, 10, 1, -1));
    return 0;
}

int main() {
    if (int r = test_merge_plain()) return r;
    if (int r = test_rotation_candidate_on_rig()) return r;
    if (int r = test_overrides()) return r;
    if (int r = test_user_lights()) return r;
    if (int r = test_edits()) return r;
    if (int r = test_rt_values()) return r;
    if (int r = test_markers_and_lists()) return r;
    if (int r = test_verbs()) return r;
    if (int r = test_snapshot()) return r;
    std::puts("ok");
    return 0;
}
