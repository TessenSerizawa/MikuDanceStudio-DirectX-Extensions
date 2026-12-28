// ===========================================================================
// sm5_layered_viewports.fx - キューブ一括描画と複数ビューポートの例 (DX11 / DX12)
// ===========================================================================
// ポストエフェクト (アクセサリ .x に割り当てる)。画面を 4 分割して見比べる。
//   左上 : 元の画
//   右上 : モノクロ
//   左下 : 色の反転
//   右下 : 背景を空のキューブマップに置き換えたもの
//
//   * Sky     : パスの注釈 LayeredTarget で、キューブの 6 面を 1 回の描画で作る
//               (ジオメトリシェーダーが SV_RenderTargetArrayIndex で面を選ぶ)。
//   * Compare : パスの注釈 Viewports で、1 回の描画を 4 つの区画に分ける
//               (SV_ViewportArrayIndex)。
// ===========================================================================

float Script : STANDARDSGLOBAL <
    string ScriptOutput = "color";
    string ScriptClass = "scene";
    string ScriptOrder = "postprocess";
> = 0.8;

float4x4 ViewProjInverse : VIEWPROJECTIONINVERSE;
float3   CameraPosition  : POSITION < string Object = "Camera"; >;

float4 ClearColor = {1, 1, 1, 0};   // アルファ 0 = 何も描かれていない場所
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
TextureCube<float4> SkyCube : RENDERCOLORTARGET <
    int Width = 256;
    int Height = 256;
    string Format = "A8R8G8B8";
>;
SamplerState LinearClamp {
    Filter = MIN_MAG_MIP_LINEAR;
    AddressU = CLAMP;
    AddressV = CLAMP;
    AddressW = CLAMP;
};

struct QUAD { float2 ndc : NDC; };

QUAD Quad_VS(float4 pos : POSITION) { QUAD o; o.ndc = pos.xy; return o; }

// ---- 空: 6 面を一度に描く ---------------------------------------------------
struct FACE {
    float4 pos  : SV_Position;
    float3 dir  : DIRECTION;
    uint   face : SV_RenderTargetArrayIndex;
};

float3 FaceDirection(uint face, float2 p)
{
    switch (face) {
    case 0:  return float3( 1, p.y, -p.x);
    case 1:  return float3(-1, p.y,  p.x);
    case 2:  return float3(p.x,  1, -p.y);
    case 3:  return float3(p.x, -1,  p.y);
    case 4:  return float3(p.x, p.y,  1);
    default: return float3(-p.x, p.y, -1);
    }
}

[maxvertexcount(18)]
void Sky_GS(triangle QUAD In[3], inout TriangleStream<FACE> Stream)
{
    for (uint face = 0; face < 6; ++face) {
        for (int i = 0; i < 3; ++i) {
            FACE o;
            o.pos  = float4(In[i].ndc, 0, 1);
            o.dir  = FaceDirection(face, In[i].ndc);
            o.face = face;
            Stream.Append(o);
        }
        Stream.RestartStrip();
    }
}

float4 Sky_PS(FACE In) : SV_Target
{
    const float3 d = normalize(In.dir);
    float3 color = lerp(float3(0.75, 0.85, 0.95), float3(0.15, 0.3, 0.65), saturate(d.y * 1.5));
    if (d.y < 0)
        color = lerp(float3(0.55, 0.5, 0.45), float3(0.2, 0.18, 0.16), saturate(-d.y * 3));
    // 方角の目印になる経線
    const float a = atan2(d.x, d.z) * (12.0 / 6.2831853);
    color += 0.12 * (1.0 - smoothstep(0.0, 0.04, abs(frac(a) - 0.5))) * (1.0 - abs(d.y));
    return float4(color, 1);
}

// ---- 4 分割 -----------------------------------------------------------------
struct SPLIT {
    float4 pos  : SV_Position;
    float2 ndc  : NDC;
    nointerpolation uint mode : MODE;
    uint   view : SV_ViewportArrayIndex;
};

[maxvertexcount(12)]
void Split_GS(triangle QUAD In[3], inout TriangleStream<SPLIT> Stream)
{
    for (uint view = 0; view < 4; ++view) {
        for (int i = 0; i < 3; ++i) {
            SPLIT o;
            o.pos  = float4(In[i].ndc, 0, 1);
            o.ndc  = In[i].ndc;
            o.mode = view;
            o.view = view;
            Stream.Append(o);
        }
        Stream.RestartStrip();
    }
}

float4 Split_PS(SPLIT In) : SV_Target
{
    const float2 uv = In.ndc * float2(0.5, -0.5) + 0.5;
    const float4 scene = ScnMap.Sample(LinearClamp, uv);
    float3 color = scene.rgb;
    if (In.mode == 1) {
        color = dot(color, float3(0.299, 0.587, 0.114)).xxx;
    } else if (In.mode == 2) {
        color = 1.0 - color;
    } else if (In.mode == 3) {
        const float4 far = mul(float4(In.ndc, 1, 1), ViewProjInverse);
        const float3 dir = far.xyz / far.w - CameraPosition;
        color = lerp(SkyCube.Sample(LinearClamp, dir).rgb, scene.rgb, scene.a);
    }
    return float4(color, 1);
}

technique LayeredViewports <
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
        "Pass=Sky;"
        "Pass=Compare;";
> {
    pass Sky <
        string Script = "Draw=Buffer;";
        string LayeredTarget = "SkyCube";
        bool LayeredClear = true;
    > {
        ZEnable = FALSE;
        CullMode = NONE;
        AlphaBlendEnable = FALSE;
        VertexShader   = compile vs_5_0 Quad_VS();
        GeometryShader = compile gs_5_0 Sky_GS();
        PixelShader    = compile ps_5_0 Sky_PS();
    }
    pass Compare <
        string Script = "Draw=Buffer;";
        string Viewports = "0,0,0.5,0.5; 0.5,0,0.5,0.5; 0,0.5,0.5,0.5; 0.5,0.5,0.5,0.5";
    > {
        ZEnable = FALSE;
        CullMode = NONE;
        AlphaBlendEnable = FALSE;
        VertexShader   = compile vs_5_0 Quad_VS();
        GeometryShader = compile gs_5_0 Split_GS();
        PixelShader    = compile ps_5_0 Split_PS();
    }
}
