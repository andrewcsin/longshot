// The screen effects before the upscale on the input the game keeps as RGB9E5 bits (tests/test_fx_rgb9e5.py cuts the real
// functions out of the sources into fx_rgb9e5_cut.inc and fx_rgb9e5_pack.inc):
// - vk_effects.cpp's not_drawable (and packed_e5) over stand-ins of Texture and the effects' State: the input read as RGB9E5
//   from a MUTABLE_FORMAT B10G11R11 image is drawn on; the same without MUTABLE_FORMAT, with its channels moved, on a device
//   without the formats, or read in another format is not;
// - fx_store.comp's pack_rgb9e5 (HAVE_PACK), its GLSL text over a few GLSL stand-ins, against the Vulkan specification's
//   decode of E5B9G9R9_UFLOAT_PACK32 and its shared exponent conversion written apart here.
// CUT_OLD: not_drawable as main had it (no State, no swizzle), so the check runs, and fails for its reason, on main.
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <random>

namespace glsl {
typedef unsigned uint;
struct vec3 {
    float r, g, b;
    vec3() : r(0), g(0), b(0) {}
    explicit vec3(float v) : r(v), g(v), b(v) {}
    vec3(float x, float y, float z) : r(x), g(y), b(z) {}
};
struct uvec3 {
    uint r, g, b;
    explicit uvec3(const vec3& v) : r((uint)v.r), g((uint)v.g), b((uint)v.b) {}
};
inline vec3 operator/(const vec3& a, float d) { return vec3(a.r / d, a.g / d, a.b / d); }
inline vec3 operator+(const vec3& a, float d) { return vec3(a.r + d, a.g + d, a.b + d); }
inline float floor(float x) { return std::floor(x); }
inline vec3 floor(const vec3& v) { return vec3(std::floor(v.r), std::floor(v.g), std::floor(v.b)); }
inline float exp2(float x) { return std::exp2(x); }
inline float max(float a, float b) { return a > b ? a : b; }
inline int max(int a, int b) { return a > b ? a : b; }
inline uint min(uint a, uint b) { return a < b ? a : b; }
inline vec3 min(const vec3& a, const vec3& b) {
    return vec3(a.r < b.r ? a.r : b.r, a.g < b.g ? a.g : b.g, a.b < b.b ? a.b : b.b);
}
inline uint floatBitsToUint(float f) {
    uint u;
    std::memcpy(&u, &f, 4);
    return u;
}
#ifdef HAVE_PACK
#include "fx_rgb9e5_pack.inc"
#endif
}  // namespace glsl

// (vk_effects.cpp's types and Vulkan's numbers, as far as not_drawable reads them)
typedef int VkFormat;
enum : int {
    VK_FORMAT_UNDEFINED = 0,
    VK_FORMAT_R16G16B16A16_SFLOAT = 97,
    VK_FORMAT_R32_UINT = 98,
    VK_FORMAT_B10G11R11_UFLOAT_PACK32 = 122,
    VK_FORMAT_E5B9G9R9_UFLOAT_PACK32 = 123,
    VK_IMAGE_TYPE_2D = 1,
    VK_SAMPLE_COUNT_1_BIT = 1,
    VK_IMAGE_USAGE_SAMPLED_BIT = 4,
    VK_IMAGE_USAGE_STORAGE_BIT = 8,
    VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT = 8,
};
struct Texture {
    void* image = nullptr;
    int type = VK_IMAGE_TYPE_2D;
    unsigned levels = 1, layers = 1;
    int samples = VK_SAMPLE_COUNT_1_BIT;
    VkFormat format = VK_FORMAT_B10G11R11_UFLOAT_PACK32;
    unsigned usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_STORAGE_BIT;
    unsigned create_flags = VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT;
};
struct State {
    bool e5 = true;
};
#include "fx_rgb9e5_cut.inc"

namespace {

int failures = 0;

/// not_drawable as the source has it now (State, swizzled) or had it (CUT_OLD)
const char* why_not(const State& s, const Texture& t, VkFormat view, bool swizzled) {
#ifdef CUT_OLD
    (void)s, (void)swizzled;
    return not_drawable(&t, view);
#else
    return not_drawable(s, &t, view, swizzled);
#endif
}

void drawn(bool want, const char* what, const State& s, const Texture& t, VkFormat view, bool swizzled = false) {
    const char* why = why_not(s, t, view, swizzled);
    if ((why == nullptr) != want && failures++ < 20) std::printf("FAIL: %s: %s\n", what, why ? why : "drawn");
}

#ifdef HAVE_PACK
void fail(const char* what, uint32_t a, uint32_t b, double x, double y, double z) {
    if (failures++ < 20) std::printf("FAIL: %s: %08x, wanted %08x (from %.9g %.9g %.9g)\n", what, a, b, x, y, z);
}

/// The specification's decode: each channel's 9 bits times 2^(exponent - 15 - 9)
void decode(uint32_t v, double out[3]) {
    const int e = (int)(v >> 27);
    for (int i = 0; i < 3; i++) out[i] = (double)((v >> (9 * i)) & 511u) * std::ldexp(1.0, e - 24);
}

/// The specification's shared exponent conversion, apart from the shader's: exact in doubles, floor(log2) by frexp
uint32_t reference(double r, double g, double b) {
    const double kMax = 511.0 / 512.0 * 65536.0;
    double c[3] = {r, g, b};
    double m = 0;
    for (double& x : c) x = x < 0 ? 0 : x > kMax ? kMax : x, m = x > m ? x : m;
    int fl = -200;
    if (m > 0) std::frexp(m, &fl), fl -= 1;   // (m = f * 2^fl with f in [1, 2))
    int e = (fl < -16 ? -16 : fl) + 16;
    if (std::floor(m / std::ldexp(1.0, e - 24) + 0.5) == 512.0) e++;
    uint32_t out = (uint32_t)e << 27;
    for (int i = 0; i < 3; i++) out |= (uint32_t)std::floor(c[i] / std::ldexp(1.0, e - 24) + 0.5) << (9 * i);
    return out;
}

uint32_t pack(float r, float g, float b) { return glsl::pack_rgb9e5(glsl::vec3(r, g, b)); }
#endif

}  // namespace

int main() {
    // 0. Which inputs the effects take (not_drawable, cut from vk_effects.cpp)
    {
        int image = 0;
        State s;
        Texture t;
        t.image = &image;
        drawn(true, "the upscale's input read as RGB9E5 from its B10G11R11 image is drawn on", s, t,
              VK_FORMAT_E5B9G9R9_UFLOAT_PACK32);
        drawn(true, "an input read in its own format is drawn on", s, t, VK_FORMAT_B10G11R11_UFLOAT_PACK32);
        drawn(true, "a picture with no view of the upscale's is drawn on", s, t, VK_FORMAT_UNDEFINED);
        Texture fixed = t;
        fixed.create_flags = 0;
        drawn(false, "an image that cannot be viewed in another format is not written as RGB9E5", s, fixed,
              VK_FORMAT_E5B9G9R9_UFLOAT_PACK32);
        drawn(false, "an RGB9E5 view that moves the colour channels is not undone, so not drawn on", s, t,
              VK_FORMAT_E5B9G9R9_UFLOAT_PACK32, true);
        State none;
        none.e5 = false;
        drawn(false, "a device without RGB9E5 sampling or R32UI storage does not take the packed input", none, t,
              VK_FORMAT_E5B9G9R9_UFLOAT_PACK32);
        drawn(false, "an input read in another format than RGB9E5 is still refused", s, t, VK_FORMAT_R32_UINT);
        Texture rgba = t;
        rgba.format = VK_FORMAT_R16G16B16A16_SFLOAT;
        drawn(false, "RGB9E5 bits are read from a B10G11R11 image only", s, rgba, VK_FORMAT_E5B9G9R9_UFLOAT_PACK32);
        drawn(true, "the RGBA16F scene read as itself is drawn on", s, rgba, VK_FORMAT_R16G16B16A16_SFLOAT);
        Texture plain = t;
        plain.usage = VK_IMAGE_USAGE_SAMPLED_BIT;
        drawn(false, "an image that cannot be stored into is not drawn on", s, plain, VK_FORMAT_E5B9G9R9_UFLOAT_PACK32);
    }
#ifndef HAVE_PACK
    std::printf("FAIL: fx_store.comp has no pack_rgb9e5: the effects cannot write the input back as RGB9E5\n");
    return 1;
#else
    // 1. Every exponent with mantissas at the edges and at random: a canonical code (its largest channel 256 or more, or
    // the exponent 0) decoded and packed again is itself, bit for bit
    std::mt19937 rng(9);
    int canon = 0;
    for (uint32_t e = 0; e < 32; e++)
        for (int k = 0; k < 4000; k++) {
            uint32_t ch[3];
            for (uint32_t& x : ch) x = rng() % 512;
            if (k < 3) ch[k] = 511;
            if (k == 3) ch[0] = 256, ch[1] = ch[2] = 0;
            if (k == 4) ch[0] = ch[1] = ch[2] = 0;
            const uint32_t m = ch[0] > ch[1] ? (ch[0] > ch[2] ? ch[0] : ch[2]) : (ch[1] > ch[2] ? ch[1] : ch[2]);
            if (e && m < 256) continue;
            const uint32_t code = ch[0] | ch[1] << 9 | ch[2] << 18 | e << 27;
            double d[3];
            decode(code, d);
            const uint32_t got = pack((float)d[0], (float)d[1], (float)d[2]);
            if (got != code) fail("a code decoded and packed again", got, code, d[0], d[1], d[2]);
            canon++;
        }
    // 2. Values of every size (0, subnormal, the square-root scene's 0 to 255, past the format's largest), against the
    // specification's conversion, and each decoded back within half a step of its exponent
    std::uniform_real_distribution<double> ex(-30.0, 17.0);
    int values = 0;
    for (int k = 0; k < 200000; k++) {
        float c[3];
        for (float& x : c) x = (rng() % 16 == 0) ? 0.0f : (float)(std::exp2(ex(rng)) * (1.0 + (rng() % 1000) / 1000.0));
        if (k == 0) c[0] = c[1] = c[2] = 0.0f;
        if (k == 1) c[0] = 1e-45f, c[1] = 0.0f, c[2] = 3e-39f;
        if (k == 2) c[0] = 65000.0f, c[1] = 1e9f, c[2] = 1.0f;
        if (k == 3) c[0] = 65408.0f, c[1] = 0.5f, c[2] = 255.0f;
        if (k == 4) c[0] = std::nextafter(256.0f, 0.0f), c[1] = 1.0f, c[2] = 0.0f;   // (just under a power of 2)
        if (k == 5) c[0] = 511.75f / 512.0f, c[1] = 0.0f, c[2] = 0.0f;              // (rounds up a step: exponent + 1)
        const uint32_t got = pack(c[0], c[1], c[2]), want = reference(c[0], c[1], c[2]);
        if (got != want) fail("the specification's conversion", got, want, c[0], c[1], c[2]);
        double d[3];
        decode(got, d);
        const double half = std::ldexp(1.0, (int)(got >> 27) - 25);
        for (int i = 0; i < 3; i++) {
            const double in = c[i] > 65408.0f ? 65408.0 : c[i];
            if (std::fabs(d[i] - in) > half * 1.000001) fail("decoded back within half a step", got, want, c[0], c[1], c[2]);
        }
        values++;
    }
    const uint32_t top = 511u | 511u << 9 | 511u << 18 | 31u << 27;
    if (pack(1e9f, 1e9f, 1e9f) != top) fail("past the largest value: the largest code", pack(1e9f, 1e9f, 1e9f), top, 1e9, 1e9, 1e9);
    if (failures) {
        std::printf("FAIL: %d checks\n", failures);
        return 1;
    }
    std::printf("PASS: the RGB9E5 input drawn on; pack_rgb9e5: %d codes packed back to themselves, %d values as the "
                "specification converts them\n", canon, values);
    return 0;
#endif
}
