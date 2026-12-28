////////////////////////////////////////////////////////////////////////////////////////////////
//
//  sm5_tessellation_gs.fx - MikuDanceStudio のハル / ドメイン / ジオメトリシェーダーの例
//  (DX11 / DX12, SM5.0)
//
//  object / object_ss パス:
//    VS -> HS (三角形を TessFactor で分割) -> DS (Phong テッセレーションで丸める)
//       -> GS (面法線を付けて出力) -> PS (ランバート + テクスチャ)
//  edge パス:
//    VS -> GS (三角形を法線方向へ押し出す) -> PS. 表面をカリングして裏面だけを輪郭として描く.
//
//  コントローラ (アクセサリ) の Si でテッセレーション係数を変えられる (1 = 分割なし).
//  GS / HS / DS の関数には uniform 引数を付けられない (#define で切り替える).
//  PS / VS には付けられるので、テクスチャの有無は PS の uniform 引数で切り替えている.
//
////////////////////////////////////////////////////////////////////////////////////////////////

float4x4 WorldViewProjMatrix : WORLDVIEWPROJECTION;
float4x4 WorldMatrix         : WORLD;
float4x4 ViewProjMatrix      : VIEWPROJECTION;

float3   LightDirection      : DIRECTION < string Object = "Light"; >;
float4   MaterialDiffuse     : DIFFUSE  < string Object = "Geometry"; >;
float3   MaterialAmbient     : AMBIENT  < string Object = "Geometry"; >;
float3   MaterialEmmisive    : EMISSIVE < string Object = "Geometry"; >;
float3   LightDiffuse        : DIFFUSE  < string Object = "Light"; >;
float3   LightAmbient        : AMBIENT  < string Object = "Light"; >;
float4   EdgeColor           : EDGECOLOR;

// 分割数 (1..16). コントローラの Si で変える.
float    TessScale : CONTROLOBJECT < string name = "(self)"; string item = "Si"; >;
// Si が取れないとき (モデル) の分割数
#define  DefaultTess 4.0f
// Phong テッセレーションの強さ (0 = 平面のまま分割, 1 = 最大限丸める)
#define  PhongAlpha  0.75f
// 輪郭の太さ (ワールド単位)
#define  EdgeWidth   0.04f

Texture2D<float4> ObjectTexture : MATERIALTEXTURE : register(t3);
SamplerState ObjTexSampler : register(s3) = sampler_state {
    texture = <ObjectTexture>;
    MINFILTER = LINEAR;
    MAGFILTER = LINEAR;
    MIPFILTER = LINEAR;
    ADDRESSU  = WRAP;
    ADDRESSV  = WRAP;
};

////////////////////////////////////////////////////////////////////////////////////////////////
// 共通: 頂点シェーダー (ワールド空間で HS へ渡す)

struct VS_CONTROL {
    float3 WorldPos : WORLDPOS;
    float3 Normal   : NORMAL;
    float2 Tex      : TEXCOORD0;
};

VS_CONTROL Control_VS(float4 Pos : POSITION, float3 Normal : NORMAL, float2 Tex : TEXCOORD0)
{
    VS_CONTROL Out;
    Out.WorldPos = mul(float4(Pos.xyz, 1.0f), WorldMatrix).xyz;
    Out.Normal   = normalize(mul(Normal, (float3x3)WorldMatrix));
    Out.Tex      = Tex;
    return Out;
}

////////////////////////////////////////////////////////////////////////////////////////////////
// ハルシェーダー

struct HS_CONSTANT {
    float Edges[3] : SV_TessFactor;
    float Inside   : SV_InsideTessFactor;
};

HS_CONSTANT PatchConstant_HS(InputPatch<VS_CONTROL, 3> Patch)
{
    HS_CONSTANT Out;
    // アクセサリは Si (画面の値 1.0) x 4 分割 (MME の Si は画面の値の 10 倍). Si の無いモデルなどでは DefaultTess.
    float f = TessScale > 0.0f ? clamp(TessScale * 0.4f, 1.0f, 16.0f) : DefaultTess;
    Out.Edges[0] = f;
    Out.Edges[1] = f;
    Out.Edges[2] = f;
    Out.Inside   = f;
    return Out;
}

[domain("tri")]
[partitioning("fractional_odd")]
[outputtopology("triangle_cw")]
[outputcontrolpoints(3)]
[patchconstantfunc("PatchConstant_HS")]
VS_CONTROL Object_HS(InputPatch<VS_CONTROL, 3> Patch, uint Id : SV_OutputControlPointID)
{
    return Patch[Id];
}

////////////////////////////////////////////////////////////////////////////////////////////////
// ドメインシェーダー (Phong テッセレーション)

struct DS_OUTPUT {
    float4 Pos      : SV_Position;
    float3 WorldPos : WORLDPOS;
    float3 Normal   : NORMAL;
    float2 Tex      : TEXCOORD0;
};

float3 ProjectToPlane(float3 p, float3 planePos, float3 planeNormal)
{
    return p - dot(p - planePos, planeNormal) * planeNormal;
}

[domain("tri")]
DS_OUTPUT Object_DS(HS_CONSTANT Constant, float3 Bary : SV_DomainLocation,
                    const OutputPatch<VS_CONTROL, 3> Patch)
{
    DS_OUTPUT Out;
    float3 flat = Bary.x * Patch[0].WorldPos + Bary.y * Patch[1].WorldPos + Bary.z * Patch[2].WorldPos;
    float3 phong = Bary.x * ProjectToPlane(flat, Patch[0].WorldPos, Patch[0].Normal)
                 + Bary.y * ProjectToPlane(flat, Patch[1].WorldPos, Patch[1].Normal)
                 + Bary.z * ProjectToPlane(flat, Patch[2].WorldPos, Patch[2].Normal);
    Out.WorldPos = lerp(flat, phong, PhongAlpha);
    Out.Normal   = normalize(Bary.x * Patch[0].Normal + Bary.y * Patch[1].Normal + Bary.z * Patch[2].Normal);
    Out.Tex      = Bary.x * Patch[0].Tex + Bary.y * Patch[1].Tex + Bary.z * Patch[2].Tex;
    Out.Pos      = mul(float4(Out.WorldPos, 1.0f), ViewProjMatrix);
    return Out;
}

////////////////////////////////////////////////////////////////////////////////////////////////
// ジオメトリシェーダー (面法線を付けて通す)

struct GS_OUTPUT {
    float4 Pos        : SV_Position;
    float3 Normal     : NORMAL;
    float3 FaceNormal : TEXCOORD1;
    float2 Tex        : TEXCOORD0;
};

[maxvertexcount(3)]
void Object_GS(triangle DS_OUTPUT In[3], inout TriangleStream<GS_OUTPUT> Stream)
{
    float3 face = normalize(cross(In[1].WorldPos - In[0].WorldPos, In[2].WorldPos - In[0].WorldPos));
    for (int i = 0; i < 3; ++i) {
        GS_OUTPUT o;
        o.Pos        = In[i].Pos;
        o.Normal     = In[i].Normal;
        o.FaceNormal = face;
        o.Tex        = In[i].Tex;
        Stream.Append(o);
    }
}

////////////////////////////////////////////////////////////////////////////////////////////////
// ピクセルシェーダー

// useTexture: 材質にテクスチャがあるか (テクニックの UseTexture で切り替える).
// テクスチャの無い材質で Sample すると (0,0,0,0) が返り、透明になってしまう.
float4 Object_PS(GS_OUTPUT In, uniform bool useTexture) : SV_Target
{
    float3 n = normalize(In.Normal);
    float  lambert = saturate(dot(n, -LightDirection));
    float4 color;
    color.rgb = saturate(MaterialAmbient * LightAmbient + MaterialEmmisive)
              + lambert * MaterialDiffuse.rgb * LightDiffuse;
    color.a   = MaterialDiffuse.a;
    if (useTexture)
        color *= ObjectTexture.Sample(ObjTexSampler, In.Tex);
    return saturate(color);
}

technique MainTec0 < string MMDPass = "object"; bool UseTexture = false; > {
    pass DrawObject {
        VertexShader   = compile vs_5_0 Control_VS();
        HullShader     = compile hs_5_0 Object_HS();
        DomainShader   = compile ds_5_0 Object_DS();
        GeometryShader = compile gs_5_0 Object_GS();
        PixelShader    = compile ps_5_0 Object_PS(false);
    }
}

technique MainTec1 < string MMDPass = "object"; bool UseTexture = true; > {
    pass DrawObject {
        VertexShader   = compile vs_5_0 Control_VS();
        HullShader     = compile hs_5_0 Object_HS();
        DomainShader   = compile ds_5_0 Object_DS();
        GeometryShader = compile gs_5_0 Object_GS();
        PixelShader    = compile ps_5_0 Object_PS(true);
    }
}

technique MainTecSS0 < string MMDPass = "object_ss"; bool UseTexture = false; > {
    pass DrawObject {
        VertexShader   = compile vs_5_0 Control_VS();
        HullShader     = compile hs_5_0 Object_HS();
        DomainShader   = compile ds_5_0 Object_DS();
        GeometryShader = compile gs_5_0 Object_GS();
        PixelShader    = compile ps_5_0 Object_PS(false);
    }
}

technique MainTecSS1 < string MMDPass = "object_ss"; bool UseTexture = true; > {
    pass DrawObject {
        VertexShader   = compile vs_5_0 Control_VS();
        HullShader     = compile hs_5_0 Object_HS();
        DomainShader   = compile ds_5_0 Object_DS();
        GeometryShader = compile gs_5_0 Object_GS();
        PixelShader    = compile ps_5_0 Object_PS(true);
    }
}

////////////////////////////////////////////////////////////////////////////////////////////////
// 輪郭: GS で三角形を法線方向へ押し出し、表面をカリングして裏面だけを描く

struct EDGE_VS {
    float3 WorldPos : WORLDPOS;
    float3 Normal   : NORMAL;
};

EDGE_VS Edge_VS(float4 Pos : POSITION, float3 Normal : NORMAL)
{
    EDGE_VS Out;
    Out.WorldPos = mul(float4(Pos.xyz, 1.0f), WorldMatrix).xyz;
    Out.Normal   = normalize(mul(Normal, (float3x3)WorldMatrix));
    return Out;
}

struct EDGE_OUT {
    float4 Pos : SV_Position;
};

[maxvertexcount(3)]
void Edge_GS(triangle EDGE_VS In[3], inout TriangleStream<EDGE_OUT> Stream)
{
    for (int i = 0; i < 3; ++i) {
        EDGE_OUT o;
        o.Pos = mul(float4(In[i].WorldPos + In[i].Normal * EdgeWidth, 1.0f), ViewProjMatrix);
        Stream.Append(o);
    }
}

float4 Edge_PS(float4 Pos : SV_Position) : SV_Target
{
    return EdgeColor;
}

technique EdgeTec < string MMDPass = "edge"; > {
    pass DrawEdge {
        CullMode         = CW;          // 表面を捨てて押し出した裏面だけを残す
        AlphaBlendEnable = TRUE;
        SrcBlend         = SRCALPHA;
        DestBlend        = INVSRCALPHA;
        VertexShader   = compile vs_5_0 Edge_VS();
        GeometryShader = compile gs_5_0 Edge_GS();
        PixelShader    = compile ps_5_0 Edge_PS();
    }
}

////////////////////////////////////////////////////////////////////////////////////////////////
// 影 / Z プロットは MMD 標準のまま (テクニックを書かなければ標準描画)
