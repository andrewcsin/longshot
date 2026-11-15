// The game's local lights (lamps, torches, the fairy) for the ray tracing passes: vk_rt_lights.cpp's buffer, as rt::lights() hands it
// over. Included by a compute shader (glslang: GL_GOOGLE_include_directive) that binds it to RT_LIGHTS_SET / RT_LIGHTS_BINDING (define
// them before the include; 0 and 0 here when they are not). The records are rt_lights_policy.h's GpuLight, 64 bytes each.
#ifndef RT_LIGHTS_SET
#define RT_LIGHTS_SET 0
#endif
#ifndef RT_LIGHTS_BINDING
#define RT_LIGHTS_BINDING 0
#endif

// (the game's units, world space as the frame's view has it; kind: 0 shines all round, 2 points along `direction`; number: the game's,
// 100 is the fairy; cone: the record's words 11 and 15 as they are, not interpreted; the last two floats are padding)
struct RtLight {
    vec3 position;
    float range;       // (the range its record gives it: 1 / word 7)
    vec3 colour;
    uint kind;
    vec3 direction;    // (unit length for kind 2, zero for kind 0)
    uint number;
    vec2 cone;
    vec2 pad;
};

layout(std430, set = RT_LIGHTS_SET, binding = RT_LIGHTS_BINDING) readonly buffer RtLights {
    uvec4 rt_lights_head;   // (x: how many records follow, 64 at most; yzw: zero)
    RtLight rt_lights[];
};
