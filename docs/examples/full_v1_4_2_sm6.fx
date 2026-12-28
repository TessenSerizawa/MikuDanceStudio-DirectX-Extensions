////////////////////////////////////////////////////////////////////////////////////////////////
//
//  full.fx ver1.4_2 SM6.0 版 (MikuDanceStudio DX12 専用)
//  原作: 舞力介入P  /  MMEスレの情報をもとに beat32lop が改変 (ver1.4_1)
//  ver1.4_2 : ver1.4_1 の不具合修正版
//  SM6.0 版 : ver1.4_2 を Shader Model 6.0 (DXC) 向けに書き換えたもの
//
//  動作条件:
//    MikuDanceStudio を DX12 (--renderer=dx12 か、ファイル → 描画API → DirectX 12) で起動し、
//    dxcompiler.dll / dxil.dll を配置しておくこと. DX9 / DX11 では読み込めない.
//
//  ver1.4_2 からの変更点 (描画結果は同じになるようにしている):
//    [S-01] シェーダプロファイルを vs_6_0 / ps_6_0 に変更.
//    [S-02] texture/sampler + tex2D を Texture2D + SamplerState + .Sample() に変更.
//           (DXC には tex2D / sampler2D が無い)
//    [S-03] POSITION / COLOR 出力を SV_Position / SV_Target に変更.
//    [S-04] セルフシャドウのシャドウバッファは "register(t0)/register(s0)" で宣言し、
//           MMD が s0 に入れたものをそのまま使う (MME の DefSampler : register(s0) と同じ).
//    [S-05] MMDSamp0-2 の宣言は不要 (エフェクトが使わないスロットは MMD の設定が残る).
//    [S-06] static グローバルの色計算はマクロに置き換え (定数バッファ 1 つの制約のため).
//    [S-07] 輪郭パスの AlphaTestEnable は DX12 に無いので削除 (元から FALSE).
//
//  ファイルは UTF-8 / CRLF で保存すること (DXC は UTF-8 を前提にしている).
//  修正一覧 [B-01] - [B-15] は ver1.4_2 のコメントをそのまま残している.
//
////////////////////////////////////////////////////////////////////////////////////////////////
// 動作設定 (必要に応じて 0/1 を切り替える)

// [B-07] スペキュラの裏面漏れを抑える.
//        1 にすると、ライトに背を向けた面にはスペキュラを乗せない.
//        0 は MMD 標準と同じ挙動 (暗部にもハイライトが乗る).
#define FixSpecularLeak     0

// [B-09] PMX 材質モーフ (テクスチャ加算/乗算) に対応する.
//        MME の仕様上 MMDPass="object_ss" でしか正しい値が取れないため、
//        セルフシャドウ OFF 時は反映されない.
#define UseMaterialMorph    1

// [B-10] PMX のサブテクスチャ (スフィアモード=サブテクスチャ) に対応する.
//        追加UV1 でサンプリングして乗算する.
//        追加UV を持たないモデルでは追加UV1 は 0 として読まれる.
#define UseSubTexture       1

////////////////////////////////////////////////////////////////////////////////////////////////
// パラメータ宣言

// 座標変換行列
float4x4 WorldViewProjMatrix      : WORLDVIEWPROJECTION;
float4x4 WorldMatrix              : WORLD;
float4x4 ViewMatrix               : VIEW;
float4x4 LightWorldViewProjMatrix : WORLDVIEWPROJECTION < string Object = "Light"; >;

float3   LightDirection    : DIRECTION < string Object = "Light"; >;
float3   CameraPosition    : POSITION  < string Object = "Camera"; >;

// マテリアル色
float4   MaterialDiffuse   : DIFFUSE  < string Object = "Geometry"; >;
float3   MaterialAmbient   : AMBIENT  < string Object = "Geometry"; >;
float3   MaterialEmmisive  : EMISSIVE < string Object = "Geometry"; >;
float3   MaterialSpecular  : SPECULAR < string Object = "Geometry"; >;
float    SpecularPower     : SPECULARPOWER < string Object = "Geometry"; >;
float3   MaterialToon      : TOONCOLOR;
float4   EdgeColor         : EDGECOLOR;

//  [B-08] 地面影の色 (MME Ver0.33 以降の GROUNDSHADOWCOLOR)
float4   GroundShadowColor : GROUNDSHADOWCOLOR;

//  [B-09] PMX 材質モーフ用. MMDPass="object_ss" でのみ有効.
//         アクセサリでは 加算=0 / 乗算=1 (中立値) が入る.
float4   TextureAddValue   : ADDINGTEXTURE;
float4   TextureMulValue   : MULTIPLYINGTEXTURE;
float4   SphereAddValue    : ADDINGSPHERETEXTURE;
float4   SphereMulValue    : MULTIPLYINGSPHERETEXTURE;

// ライト色
float3   LightDiffuse      : DIFFUSE   < string Object = "Light"; >;
float3   LightAmbient      : AMBIENT   < string Object = "Light"; >;
float3   LightSpecular     : SPECULAR  < string Object = "Light"; >;

//  [S-06] ver1.4_2 の static float4 DiffuseColor 等と同じ値
#define DiffuseColor   (MaterialDiffuse * float4(LightDiffuse, 1.0f))
#define AmbientColor   saturate(MaterialAmbient * LightAmbient + MaterialEmmisive)
#define SpecularColor  (MaterialSpecular * LightSpecular)

//  [B-01] ver1.4_1 の未初期化グローバル EgColor は削除済み (AmbientColor を使う)

bool     parthf;         // パースペクティブフラグ (セルフシャドウ mode1/mode2)
bool     transp;         // 半透明フラグ
bool     spadd;          // スフィアマップ加算合成フラグ
bool     use_subtexture; // PMX サブテクスチャ使用フラグ

#define SKII1    1500
#define SKII2    8000
#define Toon     3

// オブジェクトのテクスチャ
Texture2D<float4> ObjectTexture : MATERIALTEXTURE : register(t3);
SamplerState ObjTexSampler : register(s3) = sampler_state {
    texture = <ObjectTexture>;
    MINFILTER = LINEAR;
    MAGFILTER = LINEAR;
    MIPFILTER = LINEAR;
    ADDRESSU  = WRAP;
    ADDRESSV  = WRAP;
};

// スフィアマップのテクスチャ
Texture2D<float4> ObjectSphereMap : MATERIALSPHEREMAP : register(t4);
SamplerState ObjSphareSampler : register(s4) = sampler_state {
    texture = <ObjectSphereMap>;
    MINFILTER = LINEAR;
    MAGFILTER = LINEAR;
    MIPFILTER = LINEAR;
    ADDRESSU  = WRAP;
    ADDRESSV  = WRAP;
};

//  [B-02] トゥーンは MATERIALTOONTEXTURE から正規に取得する.
Texture2D<float4> ObjectToonTexture : MATERIALTOONTEXTURE : register(t5);
SamplerState ObjToonSampler : register(s5) = sampler_state {
    texture = <ObjectToonTexture>;
    MINFILTER = LINEAR;
    MAGFILTER = LINEAR;
    MIPFILTER = NONE;
    ADDRESSU  = CLAMP;
    ADDRESSV  = CLAMP;
};

//  [S-04] セルフシャドウのシャドウバッファ. MMD が s0 に設定したものを使う.
//         セマンティクス無し + register 指定 = MMD 側のスロットを引き継ぐ.
Texture2D<float4> ShadowBuffer  : register(t0);
SamplerState      ShadowSampler : register(s0);


////////////////////////////////////////////////////////////////////////////////////////////////
// 共通処理

//  [B-06] pow(0, 0) の未定義動作を避けるため、底と指数の両方を下限で押さえる.
float3 CalcSpecular(float3 Normal, float3 Eye)
{
    float3 HalfVector = normalize( normalize(Eye) + -LightDirection );
    float  NH = max( dot( HalfVector, Normal ), 1e-5f );
    float3 Spec = pow( NH, max( SpecularPower, 1e-5f ) ) * SpecularColor;

#if FixSpecularLeak
    //  [B-07] ライトに背を向けた面のハイライトを落とす
    Spec *= step( 0.0f, dot( Normal, -LightDirection ) );
#endif

    return Spec;
}

//  スフィアマップ / サブテクスチャの適用
//   [B-10] サブテクスチャは追加UV1 でサンプリングして乗算する.
float3 ApplySphere(float3 Color, float2 SpTex, float2 SubTex, float4 SphMul, float4 SphAdd)
{
#if UseSubTexture
    float4 TexColor = use_subtexture ? ObjectSphereMap.Sample(ObjSphareSampler, SubTex)
                                     : ObjectSphereMap.Sample(ObjSphareSampler, SpTex);
    bool   bAdd     = spadd && !use_subtexture;
#else
    float4 TexColor = ObjectSphereMap.Sample(ObjSphareSampler, SpTex);
    bool   bAdd     = spadd;
#endif

#if UseMaterialMorph
    TexColor.rgb = TexColor.rgb * SphMul.rgb + SphAdd.rgb;
#endif

    if ( bAdd ) return Color + TexColor.rgb;
    else        return Color * TexColor.rgb;
}


////////////////////////////////////////////////////////////////////////////////////////////////
// 輪郭描画

// 頂点シェーダ
float4 ColorRender_VS(float4 Pos : POSITION) : SV_Position
{
    // カメラ視点のワールドビュー射影変換
    return mul( Pos, WorldViewProjMatrix );
}

// ピクセルシェーダ
float4 ColorRender_PS() : SV_Target
{
    // 輪郭色で塗りつぶし
    return EdgeColor;
}

// 輪郭描画用テクニック
technique EdgeTec < string MMDPass = "edge"; > {
    pass DrawEdge {
        //  [B-11] EDGECOLOR のアルファを効かせる
        //  [S-07] AlphaTestEnable = FALSE は DX12 に無いので削除
        AlphaBlendEnable = TRUE;
        SrcBlend         = SRCALPHA;
        DestBlend        = INVSRCALPHA;

        VertexShader = compile vs_6_0 ColorRender_VS();
        PixelShader  = compile ps_6_0 ColorRender_PS();
    }
}


///////////////////////////////////////////////////////////////////////////////////////////////
// 影（非セルフシャドウ）描画

// 頂点シェーダ
float4 Shadow_VS(float4 Pos : POSITION) : SV_Position
{
    // カメラ視点のワールドビュー射影変換
    return mul( Pos, WorldViewProjMatrix );
}

// ピクセルシェーダ
float4 Shadow_PS() : SV_Target
{
    //  [B-08] 地面影色セマンティクスをそのまま使う
    return GroundShadowColor;
}

// 影描画用テクニック
technique ShadowTec < string MMDPass = "shadow"; > {
    pass DrawShadow {
        VertexShader = compile vs_6_0 Shadow_VS();
        PixelShader  = compile ps_6_0 Shadow_PS();
    }
}


///////////////////////////////////////////////////////////////////////////////////////////////
// オブジェクト描画（セルフシャドウOFF）

//  [B-05] スペキュラはピクセルシェーダで計算する.
//  [B-12] ディフューズ色は TEXCOORD で渡して補間精度を確保する.
struct VS_OUTPUT {
    float4 Pos        : SV_Position; // 射影変換座標
    float2 Tex        : TEXCOORD1;   // テクスチャ
    float3 Normal     : TEXCOORD2;   // 法線
    float3 Eye        : TEXCOORD3;   // カメラとの相対位置
    float2 SpTex      : TEXCOORD4;   // スフィアマップテクスチャ座標
    float2 SubTex     : TEXCOORD5;   // サブテクスチャ座標（追加UV1）
    float4 Color      : TEXCOORD6;   // ディフューズ色
};

// 頂点シェーダ
VS_OUTPUT Basic_VS(float4 Pos : POSITION, float3 Normal : NORMAL, float2 Tex : TEXCOORD0,
                   float2 AddUV1 : TEXCOORD1,
                   uniform bool useTexture, uniform bool useSphereMap, uniform bool useToon)
{
    VS_OUTPUT Out = (VS_OUTPUT)0;

    // カメラ視点のワールドビュー射影変換
    Out.Pos = mul( Pos, WorldViewProjMatrix );

    //  [B-13] .xyz を明示的に取る
    float3 PosWorld = mul( float4(Pos.xyz, 1.0f), WorldMatrix ).xyz;
    Out.Eye = CameraPosition - PosWorld;

    // 頂点法線
    Out.Normal = normalize( mul( Normal, (float3x3)WorldMatrix ) );

    // ディフューズ色＋アンビエント色 計算
    Out.Color.rgb = AmbientColor;
    if ( !useToon ) {
        Out.Color.rgb += max(0,dot( Out.Normal, -LightDirection )) * DiffuseColor.rgb;
    }
    Out.Color.a = DiffuseColor.a;
    Out.Color = saturate( Out.Color );

    // テクスチャ座標
    Out.Tex    = Tex;
    Out.SubTex = AddUV1;

    if ( useSphereMap ) {
        //  [B-14] float3 → float2 の切り捨てを明示
        float3 NormalWV = mul( Out.Normal, (float3x3)ViewMatrix );
        Out.SpTex.x = NormalWV.x *  0.5f + 0.5f;
        Out.SpTex.y = NormalWV.y * -0.5f + 0.5f;
    }

    return Out;
}

// ピクセルシェーダ
float4 Basic_PS(VS_OUTPUT IN, uniform bool useTexture, uniform bool useSphereMap, uniform bool useToon) : SV_Target
{
    //  [B-04] 補間された法線を正規化する
    float3 Normal = normalize(IN.Normal);

    float4 Color = IN.Color;
    if ( useTexture ) {
        // テクスチャ適用
        Color *= ObjectTexture.Sample( ObjTexSampler, IN.Tex );
    }
    if ( useSphereMap ) {
        // スフィアマップ適用（材質モーフ値は object パスでは中立値を使う）
        Color.rgb = ApplySphere( Color.rgb, IN.SpTex, IN.SubTex,
                                 float4(1,1,1,1), float4(0,0,0,0) );
    }

    if ( useToon ) {
        //  [B-02] トゥーン適用. MATERIALTOONTEXTURE から引く.
        float LightNormal = dot( Normal, -LightDirection );
        Color.rgb *= ObjectToonTexture.Sample( ObjToonSampler, float2(0, 0.5 - LightNormal * 0.5) ).rgb;
    }

    // スペキュラ適用
    Color.rgb += CalcSpecular( Normal, IN.Eye );

    //  [B-03] 半透明フラグ
    if ( transp ) Color.a *= 0.5f;

    return Color;
}

// オブジェクト描画用テクニック（アクセサリ用）
// 不要なものは削除可
technique MainTec0 < string MMDPass = "object"; bool UseTexture = false; bool UseSphereMap = false; bool UseToon = false; > {
    pass DrawObject {
        VertexShader = compile vs_6_0 Basic_VS(false, false, false);
        PixelShader  = compile ps_6_0 Basic_PS(false, false, false);
    }
}

technique MainTec1 < string MMDPass = "object"; bool UseTexture = true; bool UseSphereMap = false; bool UseToon = false; > {
    pass DrawObject {
        VertexShader = compile vs_6_0 Basic_VS(true, false, false);
        PixelShader  = compile ps_6_0 Basic_PS(true, false, false);
    }
}

technique MainTec2 < string MMDPass = "object"; bool UseTexture = false; bool UseSphereMap = true; bool UseToon = false; > {
    pass DrawObject {
        VertexShader = compile vs_6_0 Basic_VS(false, true, false);
        PixelShader  = compile ps_6_0 Basic_PS(false, true, false);
    }
}

technique MainTec3 < string MMDPass = "object"; bool UseTexture = true; bool UseSphereMap = true; bool UseToon = false; > {
    pass DrawObject {
        VertexShader = compile vs_6_0 Basic_VS(true, true, false);
        PixelShader  = compile ps_6_0 Basic_PS(true, true, false);
    }
}

// オブジェクト描画用テクニック（PMDモデル用）
technique MainTec4 < string MMDPass = "object"; bool UseTexture = false; bool UseSphereMap = false; bool UseToon = true; > {
    pass DrawObject {
        VertexShader = compile vs_6_0 Basic_VS(false, false, true);
        PixelShader  = compile ps_6_0 Basic_PS(false, false, true);
    }
}

technique MainTec5 < string MMDPass = "object"; bool UseTexture = true; bool UseSphereMap = false; bool UseToon = true; > {
    pass DrawObject {
        VertexShader = compile vs_6_0 Basic_VS(true, false, true);
        PixelShader  = compile ps_6_0 Basic_PS(true, false, true);
    }
}

technique MainTec6 < string MMDPass = "object"; bool UseTexture = false; bool UseSphereMap = true; bool UseToon = true; > {
    pass DrawObject {
        VertexShader = compile vs_6_0 Basic_VS(false, true, true);
        PixelShader  = compile ps_6_0 Basic_PS(false, true, true);
    }
}

technique MainTec7 < string MMDPass = "object"; bool UseTexture = true; bool UseSphereMap = true; bool UseToon = true; > {
    pass DrawObject {
        VertexShader = compile vs_6_0 Basic_VS(true, true, true);
        PixelShader  = compile ps_6_0 Basic_PS(true, true, true);
    }
}


///////////////////////////////////////////////////////////////////////////////////////////////
// セルフシャドウ用Z値プロット

struct VS_ZValuePlot_OUTPUT {
    float4 Pos : SV_Position;           // 射影変換座標
    float4 ShadowMapTex : TEXCOORD0;    // Zバッファテクスチャ
};

// 頂点シェーダ
VS_ZValuePlot_OUTPUT ZValuePlot_VS( float4 Pos : POSITION )
{
    VS_ZValuePlot_OUTPUT Out = (VS_ZValuePlot_OUTPUT)0;

    // ライトの目線によるワールドビュー射影変換をする
    Out.Pos = mul( Pos, LightWorldViewProjMatrix );

    // テクスチャ座標を頂点に合わせる
    Out.ShadowMapTex = Out.Pos;

    return Out;
}

// ピクセルシェーダ
float4 ZValuePlot_PS( VS_ZValuePlot_OUTPUT IN ) : SV_Target
{
    // R色成分にZ値を記録する
    return float4(IN.ShadowMapTex.z/IN.ShadowMapTex.w,0,0,1);
}

// Z値プロット用テクニック
technique ZplotTec < string MMDPass = "zplot"; > {
    pass ZValuePlot {
        AlphaBlendEnable = FALSE;
        VertexShader = compile vs_6_0 ZValuePlot_VS();
        PixelShader  = compile ps_6_0 ZValuePlot_PS();
    }
}


///////////////////////////////////////////////////////////////////////////////////////////////
// オブジェクト描画（セルフシャドウON）

struct BufferShadow_OUTPUT {
    float4 Pos      : SV_Position;  // 射影変換座標
    float4 ZCalcTex : TEXCOORD0;    // Z値
    float2 Tex      : TEXCOORD1;    // テクスチャ
    float3 Normal   : TEXCOORD2;    // 法線
    float3 Eye      : TEXCOORD3;    // カメラとの相対位置
    float2 SpTex    : TEXCOORD4;    // スフィアマップテクスチャ座標
    float2 SubTex   : TEXCOORD5;    // サブテクスチャ座標（追加UV1）
    float4 Color    : TEXCOORD6;    // ディフューズ色
};

// 頂点シェーダ
BufferShadow_OUTPUT BufferShadow_VS(float4 Pos : POSITION, float3 Normal : NORMAL, float2 Tex : TEXCOORD0,
                                    float2 AddUV1 : TEXCOORD1,
                                    uniform bool useTexture, uniform bool useSphereMap, uniform bool useToon)
{
    BufferShadow_OUTPUT Out = (BufferShadow_OUTPUT)0;

    // カメラ視点のワールドビュー射影変換
    Out.Pos = mul( Pos, WorldViewProjMatrix );

    // カメラとの相対位置
    float3 PosWorld = mul( float4(Pos.xyz, 1.0f), WorldMatrix ).xyz;
    Out.Eye = CameraPosition - PosWorld;

    // 頂点法線
    Out.Normal = normalize( mul( Normal, (float3x3)WorldMatrix ) );

    // ライト視点によるワールドビュー射影変換
    Out.ZCalcTex = mul( Pos, LightWorldViewProjMatrix );

    //  [B-01] AmbientColor を使う
    Out.Color.rgb = AmbientColor;
    if ( !useToon ) {
        Out.Color.rgb += max(0,dot( Out.Normal, -LightDirection )) * DiffuseColor.rgb;
    }
    Out.Color.a = DiffuseColor.a;
    Out.Color = saturate( Out.Color );

    // テクスチャ座標
    Out.Tex    = Tex;
    Out.SubTex = AddUV1;

    if ( useSphereMap ) {
        // スフィアマップテクスチャ座標
        float3 NormalWV = mul( Out.Normal, (float3x3)ViewMatrix );
        Out.SpTex.x = NormalWV.x *  0.5f + 0.5f;
        Out.SpTex.y = NormalWV.y * -0.5f + 0.5f;
    }

    return Out;
}

// ピクセルシェーダ
float4 BufferShadow_PS(BufferShadow_OUTPUT IN, uniform bool useTexture, uniform bool useSphereMap, uniform bool useToon) : SV_Target
{
    //  [B-04] 補間法線の正規化
    float3 Normal = normalize(IN.Normal);

    float4 Color = IN.Color;
    float4 ShadowColor = float4(AmbientColor, Color.a);  // 影の色

    if ( useTexture ) {
        // テクスチャ適用
        float4 TexColor = ObjectTexture.Sample( ObjTexSampler, IN.Tex );
#if UseMaterialMorph
        //  [B-09] PMX 材質モーフ（テクスチャ乗算/加算）
        TexColor = TexColor * TextureMulValue + TextureAddValue;
#endif
        Color *= TexColor;
        ShadowColor *= TexColor;
    }
    if ( useSphereMap ) {
        // スフィアマップ／サブテクスチャ適用
        Color.rgb       = ApplySphere( Color.rgb,       IN.SpTex, IN.SubTex, SphereMulValue, SphereAddValue );
        ShadowColor.rgb = ApplySphere( ShadowColor.rgb, IN.SpTex, IN.SubTex, SphereMulValue, SphereAddValue );
    }

    // スペキュラ適用
    Color.rgb += CalcSpecular( Normal, IN.Eye );

    // テクスチャ座標に変換
    float4 ZCalcTex = IN.ZCalcTex / IN.ZCalcTex.w;
    float2 TransTexCoord;
    TransTexCoord.x = (1.0f + ZCalcTex.x)*0.5f;
    TransTexCoord.y = (1.0f - ZCalcTex.y)*0.5f;

    float4 ans;
    if( any( saturate(TransTexCoord) != TransTexCoord ) ) {
        // シャドウバッファ外
        ans = Color;
    } else {
        //  [S-04] MMD のシャドウバッファ (s0) を参照する.
        //         分岐内なので勾配に頼らない SampleLevel を使う.
        float depth = ShadowBuffer.SampleLevel( ShadowSampler, TransTexCoord, 0 ).r;
        float comp;
        if(parthf) {
            // セルフシャドウ mode2
            comp=1-saturate(max(ZCalcTex.z-depth , 0.0f)*SKII2*TransTexCoord.y-0.3f);
        } else {
            // セルフシャドウ mode1
            comp=1-saturate(max(ZCalcTex.z-depth , 0.0f)*SKII1-0.3f);
        }
        if ( useToon ) {
            // トゥーン適用
            comp = min(saturate(dot(Normal,-LightDirection)*Toon),comp);
            ShadowColor.rgb *= MaterialToon;
        }

        ans = lerp(ShadowColor, Color, comp);
    }

    //  [B-03] 半透明フラグは分岐の外で乗算する
    if( transp ) ans.a *= 0.5f;

    return ans;
}

// オブジェクト描画用テクニック（アクセサリ用）
technique MainTecBS0  < string MMDPass = "object_ss"; bool UseTexture = false; bool UseSphereMap = false; bool UseToon = false; > {
    pass DrawObject {
        VertexShader = compile vs_6_0 BufferShadow_VS(false, false, false);
        PixelShader  = compile ps_6_0 BufferShadow_PS(false, false, false);
    }
}

technique MainTecBS1  < string MMDPass = "object_ss"; bool UseTexture = true; bool UseSphereMap = false; bool UseToon = false; > {
    pass DrawObject {
        VertexShader = compile vs_6_0 BufferShadow_VS(true, false, false);
        PixelShader  = compile ps_6_0 BufferShadow_PS(true, false, false);
    }
}

technique MainTecBS2  < string MMDPass = "object_ss"; bool UseTexture = false; bool UseSphereMap = true; bool UseToon = false; > {
    pass DrawObject {
        VertexShader = compile vs_6_0 BufferShadow_VS(false, true, false);
        PixelShader  = compile ps_6_0 BufferShadow_PS(false, true, false);
    }
}

technique MainTecBS3  < string MMDPass = "object_ss"; bool UseTexture = true; bool UseSphereMap = true; bool UseToon = false; > {
    pass DrawObject {
        VertexShader = compile vs_6_0 BufferShadow_VS(true, true, false);
        PixelShader  = compile ps_6_0 BufferShadow_PS(true, true, false);
    }
}

// オブジェクト描画用テクニック（PMDモデル用）
technique MainTecBS4  < string MMDPass = "object_ss"; bool UseTexture = false; bool UseSphereMap = false; bool UseToon = true; > {
    pass DrawObject {
        VertexShader = compile vs_6_0 BufferShadow_VS(false, false, true);
        PixelShader  = compile ps_6_0 BufferShadow_PS(false, false, true);
    }
}

technique MainTecBS5  < string MMDPass = "object_ss"; bool UseTexture = true; bool UseSphereMap = false; bool UseToon = true; > {
    pass DrawObject {
        VertexShader = compile vs_6_0 BufferShadow_VS(true, false, true);
        PixelShader  = compile ps_6_0 BufferShadow_PS(true, false, true);
    }
}

technique MainTecBS6  < string MMDPass = "object_ss"; bool UseTexture = false; bool UseSphereMap = true; bool UseToon = true; > {
    pass DrawObject {
        VertexShader = compile vs_6_0 BufferShadow_VS(false, true, true);
        PixelShader  = compile ps_6_0 BufferShadow_PS(false, true, true);
    }
}

technique MainTecBS7  < string MMDPass = "object_ss"; bool UseTexture = true; bool UseSphereMap = true; bool UseToon = true; > {
    pass DrawObject {
        VertexShader = compile vs_6_0 BufferShadow_VS(true, true, true);
        PixelShader  = compile ps_6_0 BufferShadow_PS(true, true, true);
    }
}


///////////////////////////////////////////////////////////////////////////////////////////////
