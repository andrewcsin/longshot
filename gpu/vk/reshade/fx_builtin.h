#pragma once

namespace mkwvk::reshade {

inline constexpr const char* color_fx = R"FX(
texture BackBuffer : COLOR;
sampler BackBufferSampler { Texture = BackBuffer; };
uniform float3 Tint = float3(1.0, 1.0, 1.0);
uniform float Saturation = 1.0;

void Fullscreen(uint id : SV_VertexID, out float4 position : SV_Position, out float2 uv : TEXCOORD0)
{
    uv = float2((id << 1) & 2, id & 2);
    position = float4(uv * float2(2.0, -2.0) + float2(-1.0, 1.0), 0.0, 1.0);
}

float4 Grade(float4 position : SV_Position, float2 uv : TEXCOORD0) : SV_Target
{
    float4 color = tex2D(BackBufferSampler, uv);
    float luma = dot(color.rgb, float3(0.2126, 0.7152, 0.0722));
    color.rgb = saturate(lerp(luma.xxx, color.rgb, Saturation) * Tint);
    return color;
}

technique LongshotColor
{
    pass { VertexShader = Fullscreen; PixelShader = Grade; }
}
)FX";

inline constexpr const char* color_presets[] = {
    "Techniques=LongshotColor@LongshotColor.fx\n[LongshotColor.fx]\nTint=1.04,1.0,0.94\nSaturation=1.12\n",
    "Techniques=LongshotColor@LongshotColor.fx\n[LongshotColor.fx]\nTint=0.95,1.0,1.04\nSaturation=0.88\n",
};

}  // namespace mkwvk::reshade
