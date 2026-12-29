////////////////////////////////////////////////////////////////////////////////////////////////
//
//  sm5_hair_highlight.fx - 髪の天使の輪 (異方性ハイライト)
//  (MikuDanceStudio DX11 / DX12, SM5.0)
//
//  本体が用意する _BONETANGENT (ボーンの向きを面に沿わせたもの) を毛の流れとして使う。
//  UV を使わないので、テクスチャの切れ目でもハイライトが途切れない。
//  髪の材質だけに割り当てる (MME の「サブセット展開」)。
//
//  髪のボーンが毛の流れに沿って並んでいるモデルに向く。
//
////////////////////////////////////////////////////////////////////////////////////////////////

#define HighlightColor  float3(1.0, 0.95, 0.85)
#define HighlightPower  0.55    // 明るさ
#define HighlightWidth  60.0    // 大きいほど細い
#define HighlightShift  0.15    // 輪の位置。正 = 根元側か毛先側へずれる (モデルによる)、0 = ずらさない
#define FollowLight     0.35    // 0 = 視線だけで決める (常に見える), 1 = 光の向きに合わせる

////////////////////////////////////////////////////////////////////////////////////////////////

float4x4 WorldMatrix      : WORLD;
float4x4 ViewProjMatrix   : VIEWPROJECTION;
float3   CameraPosition   : POSITION  < string Object = "Camera"; >;
float3   LightDirection   : DIRECTION < string Object = "Light"; >;
float4   MaterialDiffuse  : DIFFUSE  < string Object = "Geometry"; >;
float3   MaterialAmbient  : AMBIENT  < string Object = "Geometry"; >;
float3   MaterialEmmisive : EMISSIVE < string Object = "Geometry"; >;
float3   LightDiffuse     : DIFFUSE  < string Object = "Light"; >;
float3   LightAmbient     : AMBIENT  < string Object = "Light"; >;

Texture2D<float4> ObjectTexture : MATERIALTEXTURE : register(t3);
SamplerState ObjTexSampler : register(s3) = sampler_state {
    texture = <ObjectTexture>;
    MINFILTER = LINEAR; MAGFILTER = LINEAR; MIPFILTER = LINEAR;
    ADDRESSU = WRAP; ADDRESSV = WRAP;
};

struct VS_OUT {
    float4 Pos    : SV_Position;
    float2 Tex    : TEXCOORD0;
    float3 Normal : TEXCOORD1;
    float4 Strand : TEXCOORD2; // xyz: 毛の流れ, w: ボーンがどれだけ面に沿っているか (0～1)
    float3 Eye    : TEXCOORD3;
};

VS_OUT Hair_VS(float4 Pos : POSITION, float3 Normal : NORMAL, float2 Tex : TEXCOORD0,
               float4 Strand : _BONETANGENT)
{
    VS_OUT Out;
    const float3 world = mul(float4(Pos.xyz, 1), WorldMatrix).xyz;
    Out.Pos    = mul(float4(world, 1), ViewProjMatrix);
    Out.Tex    = Tex;
    Out.Normal = mul(Normal, (float3x3)WorldMatrix);
    // 頂点はボーンで動いた後の値なので、掛けるのはワールド行列だけでよい
    Out.Strand = float4(mul(Strand.xyz, (float3x3)WorldMatrix), Strand.w);
    Out.Eye    = CameraPosition - world;
    return Out;
}

float4 Hair_PS(VS_OUT In, uniform bool useTexture) : SV_Target
{
    const float3 n = normalize(In.Normal);
    const float  lambert = saturate(dot(n, -LightDirection));
    float4 color;
    color.rgb = saturate(MaterialAmbient * LightAmbient + MaterialEmmisive)
              + lambert * MaterialDiffuse.rgb * LightDiffuse;
    color.a   = MaterialDiffuse.a;
    if (useTexture)
        color *= ObjectTexture.Sample(ObjTexSampler, In.Tex);

    // 毛を細い円柱とみなした反射 (Kajiya-Kay): 流れと垂直な向きから見たところが光る
    const float3 eye = normalize(In.Eye);
    const float3 h = normalize(lerp(eye, normalize(eye - LightDirection), FollowLight));
    const float3 t = normalize(normalize(In.Strand.xyz) + n * HighlightShift);
    const float  along = dot(t, h);
    const float  ring = pow(saturate(sqrt(saturate(1.0 - along * along))), HighlightWidth);
    const float  facing = smoothstep(0.0, 0.5, dot(n, eye)); // 輪郭の近くでは消す
    // ボーンが面と垂直なところ (つむじなど) は流れが決まらないので消す
    color.rgb += HighlightColor * (HighlightPower * ring * facing * smoothstep(0.1, 0.5, In.Strand.w));
    return saturate(color);
}

#define HAIR_TECHNIQUE(name, mmdpass, textured)                                 \
    technique name < string MMDPass = mmdpass; bool UseTexture = textured; > {  \
        pass DrawObject {                                                       \
            VertexShader = compile vs_5_0 Hair_VS();                            \
            PixelShader  = compile ps_5_0 Hair_PS(textured);                    \
        }                                                                       \
    }

HAIR_TECHNIQUE(MainTec0,   "object",    false)
HAIR_TECHNIQUE(MainTec1,   "object",    true)
HAIR_TECHNIQUE(MainTecSS0, "object_ss", false)
HAIR_TECHNIQUE(MainTecSS1, "object_ss", true)

// 輪郭と影は MMD 標準のまま
