// ===========================================================================
// sm5_compute_softfocus.fx - compute shader sample (DX11 / DX12)
// ===========================================================================
// Post effect: the scene is drawn into ScnMap, a compute shader (cs_5_0)
// writes a soft-focus version into OutMap through RWTexture2D, and a last
// pass copies OutMap to the screen.  Load it on an accessory (.x) as a post
// effect; the accessory's Tr sets the strength (1 = full, 0 = off).
//
// How compute passes work in MikuDanceStudio:
//   * `ComputeShader = compile cs_5_0 CS();` in a pass runs the shader once
//     when the pass begins (before anything the pass draws).  A pass with
//     only a compute shader draws nothing ("Draw=Buffer" is skipped).
//   * Outputs are RWTexture2D declarations whose `Texture` annotation names a
//     RENDERCOLORTARGET texture of the effect (any single-sample format;
//     a cube is written with RWTexture2DArray).  RW declarations without it
//     are buffers / textures owned by the effect (see sm5_compute_histogram.fx).
//   * Thread groups: ceil(output size / numthreads) by default, or the pass
//     annotation  string Dispatch = "x,y,z";
//   * Inputs: textures / samplers / constants like in any SM5 shader.
// Use cs_6_0 (DX12 only) in SM6 effects.
// ===========================================================================

float Script : STANDARDSGLOBAL <
    string ScriptOutput = "color";
    string ScriptClass = "scene";
    string ScriptOrder = "postprocess";
> = 0.8;

float Strength : CONTROLOBJECT < string name = "(self)"; string item = "Tr"; >;

float4 ClearColor = {1, 1, 1, 0};   // background; {0, 0, 0, 0} for a black one
float ClearDepth = 1.0;

Texture2D DepthBuffer : RENDERDEPTHSTENCILTARGET <
    float2 ViewPortRatio = {1.0, 1.0};
    string Format = "D24S8";
>;

// The scene (read by the compute shader).
Texture2D<float4> ScnMap : RENDERCOLORTARGET <
    float2 ViewPortRatio = {1.0, 1.0};
    int MipLevels = 1;
    string Format = "A8R8G8B8";
>;

// Written by the compute shader.
Texture2D<float4> OutMap : RENDERCOLORTARGET <
    float2 ViewPortRatio = {1.0, 1.0};
    int MipLevels = 1;
    string Format = "A16B16G16R16F";
>;
RWTexture2D<float4> OutUav : register(u0) < string Texture = "OutMap"; >;

// ---- compute: 16x16 tiles with a 2-pixel border in group-shared memory -----
#define TILE 16
#define RADIUS 2
#define SIDE (TILE + 2 * RADIUS)
groupshared float3 g_tile[SIDE * SIDE];

[numthreads(TILE, TILE, 1)]
void CS(uint3 group : SV_GroupID, uint3 local : SV_GroupThreadID, uint3 id : SV_DispatchThreadID) {
    uint width, height;
    ScnMap.GetDimensions(width, height);
    const int2 origin = int2(group.xy * TILE) - RADIUS;
    // Each thread loads up to two texels of the (TILE + border)^2 block.
    for (uint i = local.y * TILE + local.x; i < SIDE * SIDE; i += TILE * TILE) {
        const int2 p = clamp(origin + int2(i % SIDE, i / SIDE), int2(0, 0), int2(width - 1, height - 1));
        g_tile[i] = ScnMap.Load(int3(p, 0)).rgb;
    }
    GroupMemoryBarrierWithGroupSync();
    if (id.x >= width || id.y >= height)
        return;

    // 5x5 Gaussian (1 4 6 4 1) from shared memory.
    static const float w[5] = {1, 4, 6, 4, 1};
    float3 blur = 0;
    [unroll] for (int y = 0; y < 5; ++y)
        [unroll] for (int x = 0; x < 5; ++x)
            blur += g_tile[(local.y + y) * SIDE + local.x + x] * (w[x] * w[y]);
    blur /= 256.0;

    const float4 scene = ScnMap.Load(int3(id.xy, 0));
    // Soft focus: screen-blend the blurred highlights over the sharp image.
    const float3 glow = blur * blur;
    const float3 soft = 1 - (1 - scene.rgb) * (1 - glow * 0.6);
    OutUav[id.xy] = float4(lerp(scene.rgb, soft, saturate(Strength)), scene.a);
}

// ---- copy OutMap to the screen ---------------------------------------------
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
    OutMap.GetDimensions(width, height);
    return float4(OutMap.Load(int3(In.uv * float2(width, height), 0)).rgb, 1);
}

technique SoftFocus <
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
        "Pass=Filter;"
        "Pass=Present;";
> {
    pass Filter < string Script = "Draw=Buffer;"; > {
        ComputeShader = compile cs_5_0 CS();
    }
    pass Present < string Script = "Draw=Buffer;"; > {
        AlphaBlendEnable = FALSE;
        ZEnable = FALSE;
        VertexShader = compile vs_5_0 VS();
        PixelShader = compile ps_5_0 PS();
    }
}
