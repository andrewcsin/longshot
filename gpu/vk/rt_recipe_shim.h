// SPDX-License-Identifier: GPL-3.0-or-later
// What shaders/rt_recipe_eval.glsl needs to be read as C++: the GLSL names it uses, as C++. Included by rt_recipe_fold.h (and through it the test and
// the census); the shader includes the same .glsl text. Nothing of Vulkan here.
#pragma once

#include <cmath>
#include <cstdint>
#include <cstring>

namespace rt_recipe::gl {

using uint = uint32_t;
struct uvec2 {
    uint x = 0, y = 0;
};
struct vec3 {
    float x = 0, y = 0, z = 0;
    vec3(float a, float b, float c) : x(a), y(b), z(c) {}
};
inline float uintBitsToFloat(uint u) {
    float f;
    std::memcpy(&f, &u, sizeof f);
    return f;
}
using std::abs;
using std::ceil;
using std::exp2;
using std::floor;
using std::fma;
using std::log2;
using std::cos;
using std::pow;
using std::sin;
using std::sqrt;
using std::trunc;
/// GLSL's roundEven (halves to the even integer: the default rounding of nearbyint)
inline float roundEven(float a) { return std::nearbyint(a); }

#define RR_INLINE inline
#include "shaders/rt_recipe_eval.glsl"
#undef RR_INLINE

}   // namespace rt_recipe::gl
