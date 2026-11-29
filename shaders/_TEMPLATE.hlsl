// ============================================================================
// VholumeShaders Custom HLSL Shader Template
// ============================================================================
// Drop any .hlsl file (not starting with '_') into:
//   <GameDir>\VHOLUME\Binaries\Win64\VholumeShaders\shaders\
//
// It will automatically appear under SETTINGS -> SHADERS in VHOLUME,
// persist to VholumeShaders.ini, and live hot-reload whenever you save!
//
// Directive reference (all optional):
//   // @id: MyShader                 Unique ID & INI section name (defaults to filename)
//   // @name: MY SHADER              Checkbox label shown in Settings (defaults to uppercase filename)
//   // @order: 100                   Sort & render order (Pixelation=10; lower runs earlier)
//   // @default_enabled: false       Initial state before user toggles it
//   // @param: <Id> | <LABEL> | default=<f> | min=<f> | max=<f> | step=<f> | suffix=<str> | decimals=<int>
//      Up to 8 params:
//        param 0..3 -> Params0.x, Params0.y, Params0.z, Params0.w
//        param 4..7 -> Params1.x, Params1.y, Params1.z, Params1.w
// ============================================================================

// @id: MyShader
// @name: MY SHADER
// @order: 100
// @default_enabled: false
// @param: Intensity | EFFECT INTENSITY | default=0.50 | min=0.00 | max=1.00 | step=0.05 | suffix= | decimals=2

cbuffer ShaderParams : register(b0) {
    float2 ViewportSize;
    float2 InvViewportSize;
    float  Time;
    float  Pad0;
    float  Pad1;
    float  Pad2;
    float4 Params0; // x, y, z, w -> first 4 @param sliders
    float4 Params1; // x, y, z, w -> next 4 @param sliders
};

Texture2D    SceneTex    : register(t0);
SamplerState PointClamp  : register(s0);
SamplerState LinearClamp : register(s1);

struct VSOut {
    float4 pos : SV_POSITION;
    float2 uv  : TEXCOORD0;
};

float4 PSMain(VSOut input) : SV_TARGET {
    float4 col = SceneTex.Sample(LinearClamp, input.uv);
    float intensity = Params0.x;

    // Example: subtle cool monochrome tint controlled by Params0.x
    float luma = dot(col.rgb, float3(0.299, 0.587, 0.114));
    float3 styled = lerp(col.rgb, float3(luma * 0.92, luma * 0.97, luma * 1.05), intensity);

    return float4(styled, col.a);
}
