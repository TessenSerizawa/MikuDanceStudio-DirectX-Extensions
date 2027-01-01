// ===========================================================================
// sm5_compute_histogram.fx - effect buffers sample (DX11 / DX12)
// ===========================================================================
// Post effect that draws a luminance histogram of the scene in the lower-left
// corner.  It shows the effect resources of compute passes:
//   * `RWByteAddressBuffer Histogram < int Size = ...; >` and
//     `RWStructuredBuffer<float> Peak < int Count = 1; >` are owned by the
//     effect (no `Texture` annotation) and keep their contents between frames;
//   * compute passes write them, the pixel shader reads them through
//     `ByteAddressBuffer` / `StructuredBuffer` declarations naming them with
//     `string Resource`;
//   * `string Dispatch = "ScnMap"` runs one thread per texel of ScnMap,
//     `"1,1,1"` an explicit number of thread groups.
// Load it on an accessory (.x) as a post effect.
// ===========================================================================

float Script : STANDARDSGLOBAL <
    string ScriptOutput = "color";
    string ScriptClass = "scene";
    string ScriptOrder = "postprocess";
> = 0.8;

float4 ClearColor = {1, 1, 1, 0};   // background; {0, 0, 0, 0} for a black one
float ClearDepth = 1.0;

Texture2D DepthBuffer : RENDERDEPTHSTENCILTARGET <
    float2 ViewPortRatio = {1.0, 1.0};
    string Format = "D24S8";
>;
Texture2D<float4> ScnMap : RENDERCOLORTARGET <
    float2 ViewPortRatio = {1.0, 1.0};
    int MipLevels = 1;
    string Format = "A8R8G8B8";
>;

#define BINS 64
RWByteAddressBuffer Histogram < int Size = BINS * 4; >;
ByteAddressBuffer HistogramRead < string Resource = "Histogram"; >;
RWStructuredBuffer<float> Peak < int Count = 1; >;
StructuredBuffer<float> PeakRead < string Resource = "Peak"; >;

[numthreads(64, 1, 1)]
void ClearCS(uint3 id : SV_DispatchThreadID) {
    if (id.x < BINS)
        Histogram.Store(id.x * 4, 0);
}

[numthreads(16, 16, 1)]
void CountCS(uint3 id : SV_DispatchThreadID) {
    uint width, height;
    ScnMap.GetDimensions(width, height);
    if (id.x >= width || id.y >= height)
        return;
    const float3 color = ScnMap.Load(int3(id.xy, 0)).rgb;
    const float luminance = dot(color, float3(0.2126, 0.7152, 0.0722));
    const uint bin = min((uint)(saturate(luminance) * BINS), BINS - 1);
    uint previous;
    Histogram.InterlockedAdd(bin * 4, 1, previous);
}

[numthreads(1, 1, 1)]
void PeakCS() {
    uint highest = 1;
    for (uint i = 0; i < BINS; ++i)
        highest = max(highest, Histogram.Load(i * 4));
    Peak[0] = (float)highest;
}

// The picture does not start at pixel 0 of the window when there are black bars
// beside it, so the pixel comes from the position in the picture, not SV_Position.
struct SCREEN {
    float4 pos : SV_Position;
    float2 uv : TEXCOORD0;
};
SCREEN VS(float4 pos : POSITION) {
    SCREEN o;
    o.pos = pos;
    o.uv = pos.xy * float2(0.5, -0.5) + 0.5;
    return o;
}

float4 PS(SCREEN In) : SV_Target {
    uint width, height;
    ScnMap.GetDimensions(width, height);
    const float2 pixel = In.uv * float2(width, height);
    float3 color = ScnMap.Load(int3(pixel, 0)).rgb;
    const float2 size = float2(256, 120);
    const float2 p = pixel - float2(16, height - 16 - size.y);
    if (all(p >= 0) && all(p < size)) {
        const uint bin = (uint)(p.x / size.x * BINS);
        const float value = HistogramRead.Load(bin * 4) / PeakRead[0];
        const bool bar = 1 - p.y / size.y < value;
        color = lerp(color * 0.35, bar ? float3(1, 1, 1) : float3(0, 0, 0), 0.7);
    }
    return float4(color, 1);
}

technique HistogramTec <
    string Script =
        "RenderColorTarget0=ScnMap;"
        "RenderDepthStencilTarget=DepthBuffer;"
        "ClearSetColor=ClearColor;"
        "ClearSetDepth=ClearDepth;"
        "Clear=Color;"
        "Clear=Depth;"
        "ScriptExternal=Color;"
        "RenderColorTarget0=;"
        "RenderDepthStencilTarget=;"
        "Pass=Clear;"
        "Pass=Count;"
        "Pass=FindPeak;"
        "Pass=Present;";
> {
    pass Clear < string Script = "Draw=Buffer;"; string Dispatch = "1,1,1"; > {
        ComputeShader = compile cs_5_0 ClearCS();
    }
    pass Count < string Script = "Draw=Buffer;"; string Dispatch = "ScnMap"; > {
        ComputeShader = compile cs_5_0 CountCS();
    }
    pass FindPeak < string Script = "Draw=Buffer;"; string Dispatch = "1,1,1"; > {
        ComputeShader = compile cs_5_0 PeakCS();
    }
    pass Present < string Script = "Draw=Buffer;"; > {
        AlphaBlendEnable = FALSE;
        ZEnable = FALSE;
        VertexShader = compile vs_5_0 VS();
        PixelShader = compile ps_5_0 PS();
    }
}
