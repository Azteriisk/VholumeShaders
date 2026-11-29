// @id: CRT
// @name: CRT SCANLINES
// @order: 40
// @default_enabled: false
// @param: Scanlines | SCANLINE INTENSITY | default=0.25 | min=0.00 | max=0.80 | step=0.05 | suffix= | decimals=2
// @param: Aberration | CHROMATIC SHIFT | default=1.5 | min=0.0 | max=6.0 | step=0.5 | suffix=px | decimals=1
// @param: Vignette | VIGNETTE | default=0.30 | min=0.00 | max=1.00 | step=0.05 | suffix= | decimals=2

cbuffer ShaderParams : register(b0) {
    float2 ViewportSize;
    float2 InvViewportSize;
    float  Time;
    float  Pad0;
    float  Pad1;
    float  Pad2;
    float4 Params0; // x=Scanlines, y=Aberration, z=Vignette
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
    float scanAmt = Params0.x;
    float shiftPx = Params0.y;
    float vigAmt  = Params0.z;

    float2 centered = input.uv - 0.5;
    float2 shift = centered * (shiftPx * InvViewportSize * 2.0);

    float r = SceneTex.Sample(LinearClamp, input.uv + shift).r;
    float4 centerSample = SceneTex.Sample(LinearClamp, input.uv);
    float b = SceneTex.Sample(LinearClamp, input.uv - shift).b;
    float3 col = float3(r, centerSample.g, b);

    // Horizontal scanlines
    float scan = 0.5 + 0.5 * sin(input.uv.y * ViewportSize.y * 3.14159265);
    col *= lerp(1.0, 1.0 - scanAmt * scan, scanAmt > 0.0 ? 1.0 : 0.0);

    // Subtle CRT corner vignette
    float distSq = dot(centered, centered) * 2.2;
    float vig = saturate(1.0 - distSq * vigAmt);
    col *= vig;

    return float4(saturate(col), centerSample.a);
}
