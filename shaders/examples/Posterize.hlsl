// @id: Posterize
// @name: POSTERIZATION
// @order: 20
// @default_enabled: false
// @param: ColorSteps | COLOR LEVELS | default=12 | min=2 | max=64 | step=1 | suffix= | decimals=0
// @param: Dither | BAYER DITHER | default=0.35 | min=0.00 | max=1.00 | step=0.05 | suffix= | decimals=2

cbuffer ShaderParams : register(b0) {
    float2 ViewportSize;
    float2 InvViewportSize;
    float  Time;
    float  Pad0;
    float  Pad1;
    float  Pad2;
    float4 Params0; // x=ColorSteps, y=Dither
    float4 Params1;
};

Texture2D    SceneTex    : register(t0);
SamplerState PointClamp  : register(s0);
SamplerState LinearClamp : register(s1);

struct VSOut {
    float4 pos : SV_POSITION;
    float2 uv  : TEXCOORD0;
};

float Bayer4x4(float2 pixelPos) {
    int x = int(pixelPos.x) & 3;
    int y = int(pixelPos.y) & 3;
    int idx = x + y * 4;
    static const float m[16] = {
         0.0 / 16.0,  8.0 / 16.0,  2.0 / 16.0, 10.0 / 16.0,
        12.0 / 16.0,  4.0 / 16.0, 14.0 / 16.0,  6.0 / 16.0,
         3.0 / 16.0, 11.0 / 16.0,  1.0 / 16.0,  9.0 / 16.0,
        15.0 / 16.0,  7.0 / 16.0, 13.0 / 16.0,  5.0 / 16.0
    };
    return m[idx] - 0.5;
}

float4 PSMain(VSOut input) : SV_TARGET {
    float4 col = SceneTex.Sample(PointClamp, input.uv);
    float steps = max(Params0.x, 2.0);
    float ditherAmt = Params0.y;

    float2 px = floor(input.uv * ViewportSize);
    float bayer = Bayer4x4(px) * ditherAmt / steps;

    float3 quantized = floor(saturate(col.rgb + bayer) * steps + 0.5) / steps;
    return float4(saturate(quantized), col.a);
}
