// The map editor's filters (gpu/vk/vk_editor_filter.h): the defaults (shadow-only and capture-only surfaces off, the rest on), a surface shown only when its object's kind, its
// material's class and (under "only glowing") its glow all say so, an object shown when one of its surfaces is, the classes' numbers the host's.
#include "../gpu/vk/vk_editor_filter.h"

#include <cstdio>
#include <fstream>
#include <sstream>
#include <string>

#define CHECK(name, cond) do { if (!(cond)) { std::fprintf(stderr, "FAIL %s at line %d\n", name, __LINE__); return 1; } } while (0)

using namespace mkwvk::editor_filter;

int main() {
    // the numbers are the host's (host/oot_model_class.h)
    std::string here = __FILE__;   // (this file's folder: the host header sits beside tests/)
    here = here.substr(0, here.find_last_of("/\\") + 1);
    std::ifstream in(here + "../host/oot_model_class.h");
    std::stringstream ss;
    ss << in.rdbuf();
    const std::string h = ss.str();
    CHECK("header read", !h.empty());
    const struct { const char* define; int value; } nums[] = {
        {"#define MODEL_MAT_SHADOW_ONLY ", kShadowOnly}, {"#define MODEL_MAT_CAPTURE_ONLY ", kCaptureOnly}, {"#define MODEL_MAT_SPECIAL ", kSpecial}, {"#define MODEL_MAT_WATER ", kWater},
        {"#define MODEL_MAT_DECAL ", kDecal}, {"#define MODEL_MAT_TRANSLUCENT ", kTranslucent}, {"#define MODEL_MAT_CUTOUT ", kCutout}, {"#define MODEL_MAT_SOLID ", kSolid},
        {"#define MODEL_OBJ_SCENERY ", kScenery}, {"#define MODEL_OBJ_ENEMY ", kEnemy}, {"#define MODEL_OBJ_CHARACTER ", kCharacter}, {"#define MODEL_OBJ_PROP ", kProp},
        {"#define MODEL_OBJ_EFFECT ", kNoModelFirst}, {"#define MODEL_OBJ_CLASS_COUNT ", kObjCount}, {"#define MODEL_MAT_CLASS_COUNT ", kMatCount}};
    for (const auto& n : nums) {
        const size_t at = h.find(n.define);
        CHECK(n.define, at != std::string::npos && std::stoi(h.substr(at + std::string(n.define).size())) == n.value);
    }
    // the defaults
    const Filters d;
    CHECK("default", d.is_default() && !d.material[kShadowOnly] && !d.material[kCaptureOnly] && d.material[kSolid] && d.material[kCutout] && d.material[kTranslucent] && d.material[kWater] && d.material[kDecal]);
    CHECK("default kinds", d.kind[0] && d.kind[1] && d.kind[2] && d.kind[3] && d.without_model && !d.only_emissive);
    // a surface
    CHECK("solid scenery", shape_shown(d, kScenery, kSolid, false));
    CHECK("shadow-only hidden", !shape_shown(d, kScenery, kShadowOnly, false));
    CHECK("capture-only hidden", !shape_shown(d, kProp, kCaptureOnly, true));
    Filters f;
    f.kind[kEnemy] = false;
    CHECK("enemy hidden", !shape_shown(f, kEnemy, kSolid, false) && shape_shown(f, kProp, kSolid, false));
    f = Filters();
    f.only_emissive = true;
    CHECK("only glowing", shape_shown(f, kScenery, kSolid, true) && !shape_shown(f, kScenery, kSolid, false) && !shape_shown(f, kScenery, kShadowOnly, true));
    // an object
    CHECK("object: one surface shown", object_shown(d, kScenery, true, true) && !object_shown(d, kScenery, true, false));
    CHECK("object without shapes by kind", object_shown(d, kProp, false, false));
    f = Filters();
    f.without_model = false;
    CHECK("no model hidden", !object_shown(f, 4, false, false) && !object_shown(f, 10, false, false) && object_shown(f, kProp, false, false));
    f = Filters();
    f.only_emissive = true;
    CHECK("only glowing hides what has nothing to glow", !object_shown(f, 4, false, false) && !object_shown(f, kProp, false, false) && object_shown(f, kProp, true, true));
    // out-of-range classes do not hide (a host newer than the editor)
    CHECK("unknown classes shown", shape_shown(d, 99, 99, false) && object_class_shown(d, -1));
    std::printf("PASS: the map editor's filters\n");
    return 0;
}
