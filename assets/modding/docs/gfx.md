# Screen effects

> **Preview.** The renderer draws them, and it is tested without the game (the template's check, the game side's list,
> the renderer's taking of it, the fake game); not yet seen in a game run. What a run must confirm is at the end of this
> page.

A mod can run **its own GLSL fragment shader over the picture**: a colour grade, a sepia print for photos, a vignette, a
CRT look, an underwater tint. The renderer draws it as one full-screen pass at the point the mod names, before or after
the upscaler, and always before the game's HUD. The shader sees the picture and its own params, nothing else, and
nothing reads its output back into a script. This is `longshot/gfx` (the Modding API spec's 10.3), with the permission
`gfx.shader`. Shapes and the mod's own glTF models drawn inside the scene (lines, boxes, billboards, `model`) are its
world layer: [World drawing](world.md).

```js
import gfx from "longshot/gfx";

using tone = gfx.effect({
  shader: "effects/tone.glsl",          // in the mod's folder, compiled beside it by `Longshot.exe mod shaders`
  at: "afterUpscale",                   // or "beforeUpscale", "beforeHud"
  params: { amount: 0.6, tint: [1.07, 0.74, 0.43] },
});
tone.set({ amount: 0.8 });              // some params, by name, from the next frame
tone.setEnabled(false);                 // off: it costs nothing then
tone.info();                            // { at, enabled, state, reason, gpuMs }
```

The example mod [sepia-photo](../examples/sepia-photo) is all of this in thirty lines, with its tests.

## The template

A shader is an ordinary GLSL 4.50 fragment shader with this interface, and only this:

```glsl
#version 450
layout(set = 0, binding = 0) uniform sampler2D scene;   // the picture: linear colour, 0 to 1 (past 1 with native HDR)
layout(location = 0) in vec2 uv;                        // 0 to 1 across the picture, 0 at its top left
layout(location = 0) out vec4 color;                    // what the pixel becomes (its alpha is not kept)
layout(push_constant) uniform Params {                  // the params, by name: float, vec2, vec3, vec4; 128 bytes in all
    float amount;
    vec3 tint;
} params;

void main() {
    vec3 c = texture(scene, uv).rgb;
    float y = dot(c, vec3(0.2126, 0.7152, 0.0722));
    color = vec4(mix(c, y * params.tint, params.amount), 1.0);
}
```

- **`scene`** is the picture at the effect's point, in **linear colour** at both points: the renderer squares the upscale's
  input (which the game keeps square-root encoded) before your shader and encodes it again after. Sample it with
  `texture` (a linear filter, edges clamped) or `texelFetch`; `textureSize(scene, 0)` is the picture's size in pixels.
  `gl_FragCoord` is there too.
- **`params`** is optional: a `push_constant` block of `float`, `vec2`, `vec3` and `vec4` members, at most 16 of them and
  128 bytes laid out as GLSL lays them (a `vec3` starts on 16 bytes). A mod sets them by the members' names: a number for
  a `float`, a list of 2 to 4 numbers for a vector. Those never set are 0.
- **Nothing else**: no other sampler, no uniform or storage buffer, no storage image, no specialization constant, no
  `discard`, no atomics, no barriers, no second output. Whatever you write to `color` is the pixel (the picture keeps no
  alpha: B10G11R11, or RGBA16F with native HDR).
- **Loops are counted**: each is a `for` loop over a whole-number counter with constant bounds, as
  `for (int i = 0; i < 16; i++)` (`<`, `<=`, `>`, `>=` or `!=`; `++`, `--`, `+=` or `-=` a constant), whose counter the
  body leaves alone (`break` and `continue` are fine). At most 1,024 turns a loop, and 1,024 in all through loops inside
  each other, a function's loops counted where it is called. `while`, `do`, a float counter or a bound read from a param
  is refused. No recursion (the compiler refuses it already).
- One `main`, as many functions of your own as you like, and every built-in function of GLSL.std.450 but `modf` and
  `frexp` with an `out` parameter (their struct-returning forms are fine).

The check is on the compiled SPIR-V (`gpu/vk/fx_spirv.h`), in the host when you call `gfx.effect()` (an `ArgumentError`
says what broke the template, in words) and again in the renderer before any driver sees it.

## Compiling

`Longshot.exe mod shaders [folder]` compiles every `.glsl` in the mod's folder into a `.glsl.spv` beside it
([shaders](tools.md#shaders)), with glslang built into the builder: nothing to install. A shader error is reported
with its file and line, and a shader the effect template refuses is reported with the game's reason. `--check`
compiles without writing and fails when a `.spv` is not what its `.glsl` compiles to now.

The SPIR-V keeps the GLSL
inside it, and the game compares it with the `.glsl` beside it: **a `.spv` made from another version of its
`.glsl` is refused**: compile it again. Ship both files. The game does not compile GLSL itself: the
player's PC has no shader compiler, and the check of the SPIR-V is what protects it, whoever made the file. The portal
will compile every shader again from its `.glsl` with the same compiler (spec 15.4).

## Where it runs

| `at` | The picture | Size | Notes |
|---|---|---|---|
| `afterUpscale` (default) | The upscaled scene | Output | After DLSS, FSR, XeSS, the game's own network or Off, before the HUD. Frame generation's made frames carry it |
| `beforeHud` | The same | Output | The last moment before the game's HUD. In this game the HUD is drawn right after the upscale, so this is `afterUpscale`'s moment, after the `afterUpscale` effects |
| `beforeUpscale` | The 3D scene, before any upscaler takes it | Render size | What the upscaler then sharpens and keeps from frame to frame: a grade here is upscaled, a grain or a scanline is smeared by a temporal upscaler, so those go after |

- Effects of one point run in the mods' load order, then the order they were made in; `beforeUpscale` ones first.
- They run only where the game draws its 3D scene through the gameplay upscale: not over menus, movies or loading
  screens (`info().state` is `waiting` there).
- **`beforeUpscale` is not reached everywhere**: where the scene is kept in a format the renderer cannot write back (the
  Render resolution row's 67%, 58%, 50% and 33% networks read it as RGB9E5 bits), and on a GPU whose upscale network
  does not translate (the renderer's own stand-in then draws it). `info()` says `unsupported` with the reason, and the
  effect runs when the path changes. `afterUpscale` has no such limit.

## Cost, and the budget

Each effect is one full-screen triangle at its point's size, plus, once a point has any effect on, two copies of the
picture (into the effects' own image and back). Its GPU time is measured each frame with timestamps and shown by
`info().gpuMs`; **an effect over 2 ms a frame (averaged over 8 frames, or 16 ms in one frame) is stopped for the
session** (`state: "stopped"`, `reason` saying so, and the log). Making a new effect starts it again. With no effect on,
the renderer does nothing extra. A GPU without timestamps runs effects unmeasured (`gpuMs` null).

Limits: 8 effects a mod at once (`LimitError`), 64 of all mods, 256 KB of SPIR-V a shader.

## The player's switch

A mod's page in the Mods tab lists its effects under **Screen effects**, each with its state (running, waiting, stopped,
not drawn here) and a switch of the player's. Its help gives the effect's GPU time a frame, and the mod's line gives its
effects' GPU time beside its script's. Switched off there, the effect is not drawn until the player switches it on again
or the game closes (the switch is not saved), and `info().state` says `waiting`: a mod should not make its effect again
to get round it.

## The permission

`gfx.shader` is **medium**: *Can run its own graphics effects on your GPU*. It is not higher because a shader can only
change the picture: it reads the picture and its own params, writes the picture, and no script ever sees its output, so
it cannot copy your screen anywhere. What it adds is exposure to the GPU driver's shader compiler, checked first against
the template (as a browser checks WebGL's shaders), and GPU time, which the renderer measures and caps.

## Testing in the fake game

`gfx.effect()` in the fake game checks what the host checks at the call (the options, the path, the `.spv` beside the
`.glsl`, the kept source, the params by name and size); the template's other rules are the game's alone. A test reads
`game.gfx.effects` (each effect's `shader`, `at`, `params` by name as lists, `enabled`, in the order the renderer runs
them) and plays the renderer with `game.gfx.report(effect, { state, reason, gpuMs })`, which `info()` then returns
(`game.gfx.info(effect.id)` reads it as the mod's handle would).

## For contributors

The game side's half is `api::services::gfx` (`game/crates/api/src/services/gfx.rs`: the list, its checks), published
to the renderer by `longshot-game::post` (`game_post_passes`, `game_post_report`) and checked against the template by
`longshot-game::spirv`; the renderer takes the shader passes with `gpu/vk/fx_list.h`, checks them again with the template
`gpu/vk/fx_spirv.h` and draws them in `gpu/vk/vk_effects.cpp`; the renderer's rules are
[architecture: screen effects](../../../docs/dev/reference/architecture.md#screen-effects). Checked by
`api::services::gfx`'s tests and `tests/test_gfx_effects.py`. `RX_VK_FX=0` draws no mod's effect, for an A/B.

### What a game run must confirm

None of this has been seen in a game run yet. One run on each upscaler path (the game's own network, Off, DLSS, FSR 3.1, FSR 4, XeSS;
a 75% and a 50% Render resolution), with [sepia-photo](../examples/sepia-photo) and a second effect at
`beforeUpscale`:

1. **The pass order**: `beforeUpscale`'s grade is upscaled (sharp, no shimmer), `afterUpscale`'s sits on the upscaled
   picture, and both stay under the HUD (hearts and buttons in their own colours).
2. **The HUD's place**: nothing drawn after the upscale and before the HUD is lost or doubled; with FSR 3.1 frame
   interpolation, made frames carry the effect and the HUD stays still.
3. **The cost on each upscaler**: `info().gpuMs` and the frame time with and without the effect, at 1080p and 4K output,
   and that the copies add well under a millisecond; with no effect, a frame time inside the 2% band against `main`.
4. **`beforeUpscale` where it is refused** (50%) says `unsupported` and draws nothing wrong; with native HDR (PsychoV35),
   both points on the RGBA16F picture.
5. **The Mods tab**: the mod's page lists the effect with its state and GPU time; its switch turns it off and on at once,
   and `info().state` follows.
