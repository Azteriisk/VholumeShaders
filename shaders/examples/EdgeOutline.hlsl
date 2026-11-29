// @id: EdgeOutline
// @name: EDGE OUTLINES
// @order: 30
// @default_enabled: false
// @param: Strength | OUTLINE STRENGTH | default=0.75 | min=0.00 | max=1.00 | step=0.05 | suffix= | decimals=2
// @param: Threshold | EDGE THRESHOLD | default=0.18 | min=0.02 | max=0.60 | step=0.02 | suffix= | decimals=2

cbuffer ShaderParams : register(b0) {
    float2 ViewportSize;
    float2 InvViewportSize;
    float  Time;
    float  Pad0;
    float  Pad1;
    float  Pad2;
    float4 Params0; // x=Strength, y=Threshold
    float4 Params1;
};

Texture2D    SceneTex    : register(t0);
SamplerState PointClamp  : register(s0);
SamplerState LinearClamp : register(s1);

struct VSOut {
    float4 pos : SV_POSITION;
    float2 uv  : TEXCOORD0;
};

float SampleLuma(float2 uv) {
    float3 c = SceneTex.Sample(LinearClamp, uv).rgb;
    return dot(c, float3(0.299, 0.587, 0.114));
}

float4 PSMain(VSOut input) : SV_TARGET {
    float4 baseCol = SceneTex.Sample(PointClamp, input.uv);
    float strength = Params0.x;
    float thresh   = max(Params0.y, 0.01);

    float2 d = InvViewportSize;
    float tl = SampleLuma(input.uv + float2(-d.x, -d.y));
    float t  = SampleLuma(input.uv + float2( 0.0, -d.y));
    float tr = SampleLuma(input.uv + float2( d.x, -d.y));
    float l  = SampleLuma(input.uv + float2(-d.x,  0.0));
    float r  = SampleLuma(input.uv + float2( d.x,  0.0));
    float bl = SampleLuma(input.uv + float2(-d.x,  d.y));
    float b  = SampleLuma(input.uv + float2( 0.0,  d.y));
    float br = SampleLuma(input.uv + float2( d.x,  d.y));

    float gx = -tl - 2.0 * l - bl + tr + 2.0 * r + br;
    float gy = -tl - 2.0 * t - tr + bl + 2.0 * b + br;
    float edge = smoothstep(thresh * 0.5, thresh * 1.5, sqrt(gx * gx + gy * gy));

    float3 outRgb = baseCol.rgb * (1.0 - edge * strength);
    return float4(outRgb, baseCol.a);
}
