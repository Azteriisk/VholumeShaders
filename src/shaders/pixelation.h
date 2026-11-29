#pragma once
#include "../shader_registry.h"

namespace vs_shaders {

// Shared fullscreen-triangle vertex shader used by all post-process passes.
inline constexpr const char* kFullscreenVS = R"HLSL(
struct VSOut {
    float4 pos : SV_POSITION;
    float2 uv  : TEXCOORD0;
};

VSOut VSMain(uint vid : SV_VertexID) {
    VSOut o;
    float2 uv = float2((vid << 1) & 2, vid & 2);
    o.uv  = uv;
    o.pos = float4(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0, 0.0, 1.0);
    return o;
}
)HLSL";

// Built-in Shader #1: Lethal Company-style Crisp Pixelation
// Renders the 3D scene onto a resolution-independent low-res pixel grid using
// crisp nearest-neighbor cell-center sampling (zero bilinear blur).
inline constexpr const char* kPixelationPS = R"HLSL(
cbuffer ShaderParams : register(b0) {
    float2 ViewportSize;
    float2 InvViewportSize;
    float  Time;
    float  Pad0;
    float  Pad1;
    float  Pad2;
    float4 Params0; // x=TargetHeight (144..720), y/z/w unused
    float4 Params1;
};

Texture2D    SceneTex    : register(t0);
SamplerState PointClamp  : register(s0);
SamplerState LinearClamp : register(s1);

struct VSOut {
    float4 pos : SV_POSITION;
    float2 uv  : TEXCOORD0;
};

float4 PSMain(VSOut input) : SV_TARGET {
    float targetH = clamp(Params0.x, 64.0, ViewportSize.y);
    float aspect  = ViewportSize.x / max(ViewportSize.y, 1.0);
    float2 grid   = max(floor(float2(targetH * aspect, targetH) + 0.5), float2(1.0, 1.0));

    // Snap UV to exact virtual pixel center and point-sample for crisp retro blocks.
    float2 cell   = floor(input.uv * grid);
    float2 uvSnap = (cell + 0.5) / grid;

    return SceneTex.Sample(PointClamp, uvSnap);
}
)HLSL";

inline ShaderEffect MakePixelationShader() {
    ShaderEffect fx;
    fx.id = "Pixelation";
    fx.toggleLabel = "PIXELATION";
    fx.hlslSource = kPixelationPS;
    fx.defaultEnabled = false;
    fx.enabled = false;

    ShaderFloatParam res;
    res.id = "PixelResolution";
    res.label = "PIXEL RESOLUTION";
    res.defaultValue = 480.0f; // ~853x480 on 16:9 (very close to Lethal Company's 860x520)
    res.minValue = 144.0f;     // chunky PS1 / retro
    res.maxValue = 720.0f;     // crisp subtle pixelation
    res.stepSize = 12.0f;
    res.unitSuffix = "p";
    res.decimals = 0;
    res.value = res.defaultValue;
    fx.params.push_back(res);

    return fx;
}

} // namespace vs_shaders
