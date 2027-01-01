// ===========================================================================
// sm5_indirect_snow.fx - コンピュートシェーダー + 間接描画の例 (DX11 / DX12)
// ===========================================================================
// ポストエフェクト (アクセサリ .x に割り当てる)。雪を降らせる。
//   1. Cull  : コンピュートシェーダーが時刻から雪の位置を求め、画面に入るものだけを
//              AppendStructuredBuffer に追加する。
//   2. CopyCount で追加した個数を描画引数のインスタンス数に写す。
//   3. Flakes: DrawIndirect でその個数だけ板ポリゴンを描く。モデルより奥の雪は隠れる。
// 位置は時刻だけで決まるので、フレームを戻しても同じ絵になる。
// アクセサリの Tr で濃さ、Si で粒の大きさを変える。
// 背景が白いと雪は見えないので、ステージや暗い背景と一緒に使う。
// ===========================================================================

#define FLAKE_GROUPS  64              // x 64 = 雪の最大数
#define AREA          float3(60.0, 40.0, 60.0)   // 降らせる範囲 (MMD の単位)
#define FALL_SPEED    2.5
#define FLAKE_SIZE    0.12
#define FLAKE_COLOR   float3(0.92, 0.95, 1.0)

float Script : STANDARDSGLOBAL <
    string ScriptOutput = "color";
    string ScriptClass = "scene";
    string ScriptOrder = "postprocess";
> = 0.8;

float Opacity : CONTROLOBJECT < string name = "(self)"; string item = "Tr"; >;
float Scale   : CONTROLOBJECT < string name = "(self)"; string item = "Si"; >;
// MME の Si は画面の値の 10 倍が渡る (Si 1.0 -> 10)
float Time    : TIME;

float4x4 ViewMatrix     : VIEW;
float4x4 ProjMatrix     : PROJECTION;
float4x4 ViewProjMatrix : VIEWPROJECTION;

float4 ClearColor = {1, 1, 1, 0};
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

struct Flake {
    float3 pos;
    float  size;
};

// 描画引数: 頂点数, インスタンス数, 開始頂点, 開始インスタンス
RWByteAddressBuffer DrawArgs : register(u0) < int Size = 16; >;
AppendStructuredBuffer<Flake> Alive : register(u1) < int Count = FLAKE_GROUPS * 64; >;
StructuredBuffer<Flake> AliveRead < string Resource = "Alive"; >;

float3 Hash3(uint n)
{
    uint3 v = uint3(n, n * 7919u + 17u, n * 104729u + 101u);
    v = v * 1664525u + 1013904223u;
    v.x += v.y * v.z; v.y += v.z * v.x; v.z += v.x * v.y;
    v ^= v >> 16;
    v.x += v.y * v.z; v.y += v.z * v.x; v.z += v.x * v.y;
    return float3(v >> 8) / 16777216.0;
}

[numthreads(64, 1, 1)]
void Cull_CS(uint3 id : SV_DispatchThreadID)
{
    if (id.x == 0) {
        DrawArgs.Store(0, 6);            // 1 粒 = 三角形 2 枚
        DrawArgs.Store2(8, uint2(0, 0));
    }
    const float3 r = Hash3(id.x);
    Flake f;
    f.pos.y = frac(r.y - Time * FALL_SPEED * (0.7 + 0.6 * r.x) / AREA.y) * AREA.y;
    f.pos.x = (r.x - 0.5) * AREA.x + sin(Time * 0.9 + r.z * 6.28) * 0.6;
    f.pos.z = (r.z - 0.5) * AREA.z + cos(Time * 0.7 + r.y * 6.28) * 0.6;
    f.size  = FLAKE_SIZE * (0.5 + Hash3(id.x + 4096u).x) * (Scale > 0.0 ? Scale * 0.1 : 1.0);

    const float4 clip = mul(float4(f.pos, 1), ViewProjMatrix);
    if (clip.w > 0.5 && abs(clip.x) < clip.w * 1.05 && abs(clip.y) < clip.w * 1.05)
        Alive.Append(f);
}

struct FLAKE_OUT {
    float4 Pos    : SV_Position;
    float2 Corner : TEXCOORD0;
};

FLAKE_OUT Flake_VS(uint vertex : SV_VertexID, uint instance : SV_InstanceID)
{
    static const float2 corners[6] = {
        float2(-1, 1), float2(1, 1), float2(-1, -1), float2(-1, -1), float2(1, 1), float2(1, -1)};
    const Flake f = AliveRead[instance];
    float4 view = mul(float4(f.pos, 1), ViewMatrix);
    view.xy += corners[vertex] * f.size;
    FLAKE_OUT Out;
    Out.Pos = mul(view, ProjMatrix);
    Out.Corner = corners[vertex];
    return Out;
}

float4 Flake_PS(FLAKE_OUT In) : SV_Target
{
    const float a = saturate(1.0 - length(In.Corner));
    return float4(FLAKE_COLOR, saturate(a * 2.0) * Opacity);
}

// The picture does not start at pixel 0 of the window when there are black bars
// beside it, so the pixel comes from the position in the picture, not SV_Position.
struct SCREEN {
    float4 pos : SV_Position;
    float2 uv : TEXCOORD0;
};
SCREEN Present_VS(float4 pos : POSITION) {
    SCREEN o;
    o.pos = pos;
    o.uv = pos.xy * float2(0.5, -0.5) + 0.5;
    return o;
}
float4 Present_PS(SCREEN In) : SV_Target {
    uint width, height;
    ScnMap.GetDimensions(width, height);
    return ScnMap.Load(int3(In.uv * float2(width, height), 0));
}

technique Snow <
    string Script =
        "RenderColorTarget0=ScnMap;"
        "RenderDepthStencilTarget=DepthBuffer;"
        "ClearSetColor=ClearColor;"
        "ClearSetDepth=ClearDepth;"
        "Clear=Color;"
        "Clear=Depth;"
        "ScriptExternal=Color;"
        "Pass=Cull;"
        "Pass=Flakes;"
        "RenderColorTarget0=;"
        "RenderDepthStencilTarget=;"
        "Pass=Present;";
> {
    pass Cull <
        string Script = "Draw=Buffer;";
        string Dispatch = "64,1,1";          // FLAKE_GROUPS
        string ResetCounter = "Alive";
        string CopyCount = "Alive,DrawArgs,4";
    > {
        ComputeShader = compile cs_5_0 Cull_CS();
    }
    pass Flakes <
        string Script = "Draw=Buffer;";
        string DrawIndirect = "DrawArgs";
        string Topology = "TriangleList";
    > {
        ZEnable = TRUE;
        ZWriteEnable = FALSE;
        CullMode = NONE;
        AlphaBlendEnable = TRUE;
        SrcBlend = SRCALPHA;
        DestBlend = INVSRCALPHA;
        VertexShader = compile vs_5_0 Flake_VS();
        PixelShader  = compile ps_5_0 Flake_PS();
    }
    pass Present < string Script = "Draw=Buffer;"; > {
        ZEnable = FALSE;
        AlphaBlendEnable = FALSE;
        VertexShader = compile vs_5_0 Present_VS();
        PixelShader  = compile ps_5_0 Present_PS();
    }
}
