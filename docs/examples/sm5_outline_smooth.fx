////////////////////////////////////////////////////////////////////////////////////////////////
//
//  sm5_outline_smooth.fx  SM5.0 アウトラインシェーダー (頂点ごとの太さ + なめらかな法線)
//
//  本体の描画は full.fx (原作: 舞力介入P / 改変: beat32lop) を基にしている.
//
//  sm5_outline.fx の派生版. 輪郭線に次の 2 つを使う (MikuDanceStudio の DX11 / DX12 x64 版).
//    _EDGESCALE    : PMX の頂点ごとのエッジ倍率. 毛先を細くするなどのモデル側の設定が反映される.
//    _SMOOTHNORMAL : 同じ位置の頂点をまとめて本体が計算する法線. 法線が分かれた角でも線が途切れない.
//                    焼き込み用の追加UV やプラグインは要らない.
//  どちらも下の UseVertexEdgeScale / UseSmoothNormal を 0 にすると切れるので、見比べられる.
//
//  使い方: モデルに割り当てる. 太さは OutlineWidth (ピクセル) と OutlineController.x で調整する.
//  設定項目の意味は sm5_outline.fx と同じ.
//  動作条件: vs_5_0 / ps_5_0. DX9 では読み込めない. UTF-8 / CRLF で保存すること.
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

//------------------------------------------------------------------------------------------------
// 輪郭線の設定

// 輪郭の太さ (画面上のピクセル数. 1080p 基準ではなく実際の描画解像度のピクセル).
#define OutlineWidth            2.0

// PMX の材質のエッジ設定に従う: 1 = エッジがオフの材質には付けず、太さと色も材質の値を使う
//                                    (太さ = OutlineWidth x 材質のエッジサイズ x モデルのエッジの太さ).
//                                0 = すべての材質に OutlineWidth の太さで付ける.
#define OutlineUseMaterialEdge  1

// 距離で細くする: 0 = どの距離でも同じ太さ.
//                 1 = OutlineRefDistance より遠いと距離に反比例して細くする (近くは OutlineWidth のまま).
#define OutlineScaleByDistance  1
#define OutlineRefDistance      30.0    // MMD の長さの単位 (初音ミクの身長が約 20)

// テクスチャの色を輪郭色に混ぜる割合 (0 = 輪郭色のみ, 1 = テクスチャの色 x 輪郭色).
// 髪や服の色に合わせた「色付き輪郭」にしたいときは 0.5〜1 にする.
#define OutlineTextureTint      0.0
#define OutlineTintDarkness     0.45    // テクスチャ色を混ぜるときの暗さ (小さいほど暗い)

// 輪郭を奥へずらす量 (クリップ空間の z). 輪郭が手前の面にかぶるときに少し増やす.
#define OutlineDepthBias        0.00000

// 輪郭用の面を、線の太さの何倍ぶんカメラから遠ざけるか.
// 表裏の面を二重に作ってあるモデル (裏返しの面が重なっている髪など) で、輪郭色の塊が表に出るのを防ぐ.
// 塊が残るときは増やす. 体の内側の線 (腕と胴の境目など) が欠けるときは減らす. 0 で無効.
#define OutlinePushBack         4.0

// 半透明の材質 (材質の不透明度がこれ未満) には輪郭を付けない. 0 にするとすべてに付ける.
#define OutlineMinOpacity       0.98

// テクスチャのアルファがこの値未満のピクセルには輪郭を描かない.
// 髪のようにアルファ抜きテクスチャで形を作る材質では、透明な部分まで輪郭色で塗られるのを防ぐ.
// 0 にすると無効 (テクスチャのアルファを見ない).
#define OutlineAlphaCutoff      0.5

// 頂点ごとのエッジ倍率を使う (0 = 使わない). PMX / PMD モデルだけに効く.
#define UseVertexEdgeScale      1

// なめらかな法線で押し出す (0 = 頂点法線で押し出す).
#define UseSmoothNormal         1

// アクセサリにも輪郭を付ける (0 = モデルだけ).
#define OutlineOnAccessory      0

// MMD 自身の輪郭も描く (1 にすると二重になる. 比較用).
#define UseMmdEdge              0

////////////////////////////////////////////////////////////////////////////////////////////////
// パラメータ宣言

// 座標変換行列
float4x4 WorldViewProjMatrix      : WORLDVIEWPROJECTION;
float4x4 WorldMatrix              : WORLD;
float4x4 ViewMatrix               : VIEW;
float4x4 ProjMatrix               : PROJECTION;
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
float4   MaterialEdgeColor : MATERIALEDGECOLOR; // 材質のエッジ色
float4   MaterialEdge      : MATERIALEDGE;      // x: エッジの有無, y: エッジサイズ, z: モデルのエッジの太さ, w: 1 = 有効
float2   ViewportSize      : VIEWPORTPIXELSIZE;

// 輪郭の太さコントローラ (アクセサリ OutlineController.x の Tr / Si)
bool     OutlineCtrlExists : CONTROLOBJECT < string name = "OutlineController.x"; >;
float    OutlineCtrlTr     : CONTROLOBJECT < string name = "OutlineController.x"; string item = "Tr"; >;
float    OutlineCtrlSi     : CONTROLOBJECT < string name = "OutlineController.x"; string item = "Si"; >;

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
// MMD 自身の輪郭 (MMDPass = "edge")
//   MMD が押し出し済みの頂点で描くパス. 標準ではパス無しにして描かない (二重線防止).

#if UseMmdEdge
float4 ColorRender_VS(float4 Pos : POSITION) : SV_Position
{
    return mul( Pos, WorldViewProjMatrix );
}

float4 ColorRender_PS() : SV_Target
{
    return EdgeColor;
}

technique EdgeTec < string MMDPass = "edge"; > {
    pass DrawEdge {
        AlphaBlendEnable = TRUE;
        SrcBlend         = SRCALPHA;
        DestBlend        = INVSRCALPHA;
        VertexShader = compile vs_5_0 ColorRender_VS();
        PixelShader  = compile ps_5_0 ColorRender_PS();
    }
}
#else
// 何も描かないパス (頂点を w < 0 にしてすべてクリップする)
float4 NoEdge_VS(float4 Pos : POSITION) : SV_Position
{
    return float4(0, 0, 0, -1);
}

float4 NoEdge_PS() : SV_Target
{
    return float4(0, 0, 0, 0);
}

technique EdgeTec < string MMDPass = "edge"; > {
    pass DrawEdge {
        VertexShader = compile vs_5_0 NoEdge_VS();
        PixelShader  = compile ps_5_0 NoEdge_PS();
    }
}
#endif


////////////////////////////////////////////////////////////////////////////////////////////////
// 輪郭線 (オブジェクト描画の 1 パス目)
//   法線方向に「画面上で OutlineWidth ピクセル」押し出した裏面を輪郭色で描き、
//   2 パス目で通常どおりモデルを描く.

struct OUTLINE_OUTPUT {
    float4 Pos : SV_Position;
    float2 Tex : TEXCOORD0;
};

// 輪郭色と太さ. アクセサリなど、材質のエッジ設定が無いものは輪郭色 (EDGECOLOR) と等倍を使う.
float4 OutlineColor()
{
    return MaterialEdge.w > 0.0f ? MaterialEdgeColor : EdgeColor;
}

float OutlineMaterialScale()
{
#if OutlineUseMaterialEdge
    return MaterialEdge.w > 0.0f ? MaterialEdge.x * MaterialEdge.y * MaterialEdge.z : 1.0f;
#else
    return 1.0f;
#endif
}

bool OutlineHidden()
{
    return MaterialDiffuse.a < OutlineMinOpacity || OutlineColor().a <= 0.0f || OutlineMaterialScale() <= 0.0f;
}

float OutlineWidthScale()
{
    // コントローラ: Tr で 0〜1 倍、Si で 0〜10 倍 (MME の Si は表示値 x 10 で 1 = 等倍)
    return OutlineCtrlExists ? saturate(OutlineCtrlTr) * max(OutlineCtrlSi * 0.1f, 0.0f) : 1.0f;
}

OUTLINE_OUTPUT Outline_VS(float4 Pos : POSITION, float3 Normal : NORMAL, float2 Tex : TEXCOORD0
#ifdef _EDGESCALE
                          , float EdgeScale : _EDGESCALE
#endif
#ifdef _SMOOTHNORMAL
                          , float3 SmoothNormal : _SMOOTHNORMAL
#endif
                          )
{
    OUTLINE_OUTPUT Out = (OUTLINE_OUTPUT)0;
    Out.Tex = Tex;

    float3 N = Normal;
#if UseSmoothNormal && defined(_SMOOTHNORMAL)
    // 計算できない描画 (0 ベクトル) では頂点法線のまま
    if ( dot(SmoothNormal, SmoothNormal) > 1e-8f ) N = SmoothNormal;
#endif

    float4 ClipPos    = mul( Pos, WorldViewProjMatrix );
    float4 ClipNormal = mul( float4(normalize(N), 0.0f), WorldViewProjMatrix );

    // 法線の画面上の向き (ピクセル単位に直してから正規化 = 縦横比の影響を受けない)
    float2 Dir = ClipNormal.xy * ViewportSize;
    float  Len = length(Dir);
    Dir = Len > 1e-6f ? Dir / Len : float2(0, 0);

    float WidthPx = OutlineWidth * OutlineWidthScale() * OutlineMaterialScale();
#if OutlineScaleByDistance
    WidthPx *= min( 1.0f, OutlineRefDistance / max(ClipPos.w, 1e-3f) );
#endif
#if UseVertexEdgeScale && defined(_EDGESCALE)
    // モデル以外 (アクセサリ) には倍率が無く 0 が読まれるので、モデルのときだけ掛ける
    if ( MaterialEdge.w > 0.0f ) WidthPx *= EdgeScale;
#endif
    // 不透明度が低い材質・輪郭色が透明な材質は押し出さない (裏面はモデル本体に隠れる)
    if ( OutlineHidden() ) WidthPx = 0.0f;

    // ピクセル → NDC (2 / 画面サイズ). w を掛けて透視除算後に一定の太さにする.
    ClipPos.xy += Dir * WidthPx * (2.0f / ViewportSize) * ClipPos.w;
    // 画面上の位置は変えずに、奥行きだけを (太さ x OutlinePushBack) ぶん遠くの値にする.
    float Push = WidthPx * OutlinePushBack * (2.0f / ViewportSize.y) / ProjMatrix._22 * ClipPos.w;
    if ( ProjMatrix._34 != 0.0f ) {
        float FarZ = ClipPos.w + Push;                                              // 透視投影
        ClipPos.z = (FarZ * ProjMatrix._33 + ProjMatrix._43) / FarZ * ClipPos.w;
    } else {
        ClipPos.z += Push * ProjMatrix._33;                                         // 平行投影
    }
    ClipPos.z  += OutlineDepthBias * ClipPos.w;
    Out.Pos = ClipPos;
    return Out;
}

float4 Outline_PS(OUTLINE_OUTPUT IN, uniform bool useTexture) : SV_Target
{
    if ( OutlineHidden() ) discard;
    float4 Color = OutlineColor();
    if ( useTexture ) {
        float4 Tex = ObjectTexture.Sample( ObjTexSampler, IN.Tex );
        // アルファ抜きの透明部分は本体も描かれないので、輪郭も描かない
        // (描くと、手前の透明な面の裏側が輪郭色の塊になって見える)
        if ( OutlineAlphaCutoff > 0.0f && Tex.a * MaterialDiffuse.a < OutlineAlphaCutoff ) discard;
        if ( OutlineTextureTint > 0.0f ) {
            Color.rgb = lerp( Color.rgb, Tex.rgb * OutlineTintDarkness * max(OutlineColor().rgb, 0.25f),
                              OutlineTextureTint );
        }
    }
    return Color;
}

// 輪郭パス (テクニックの 1 パス目). 裏面だけを描く.
// 2 パス目 (DrawObject) はカリングを指定しないので、材質ごとの MMD の設定 (両面描画など) に戻る.
#define OUTLINE_PASS(tex) \
    pass DrawOutline { \
        CullMode         = CW; \
        AlphaBlendEnable = TRUE; \
        SrcBlend         = SRCALPHA; \
        DestBlend        = INVSRCALPHA; \
        VertexShader = compile vs_5_0 Outline_VS(); \
        PixelShader  = compile ps_5_0 Outline_PS(tex); \
    }

#if OutlineOnAccessory
#define ACCESSORY_OUTLINE_PASS(tex) OUTLINE_PASS(tex)
#else
#define ACCESSORY_OUTLINE_PASS(tex)
#endif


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
        VertexShader = compile vs_5_0 Shadow_VS();
        PixelShader  = compile ps_5_0 Shadow_PS();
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
    ACCESSORY_OUTLINE_PASS(false)
    pass DrawObject {
        VertexShader = compile vs_5_0 Basic_VS(false, false, false);
        PixelShader  = compile ps_5_0 Basic_PS(false, false, false);
    }
}

technique MainTec1 < string MMDPass = "object"; bool UseTexture = true; bool UseSphereMap = false; bool UseToon = false; > {
    ACCESSORY_OUTLINE_PASS(true)
    pass DrawObject {
        VertexShader = compile vs_5_0 Basic_VS(true, false, false);
        PixelShader  = compile ps_5_0 Basic_PS(true, false, false);
    }
}

technique MainTec2 < string MMDPass = "object"; bool UseTexture = false; bool UseSphereMap = true; bool UseToon = false; > {
    ACCESSORY_OUTLINE_PASS(false)
    pass DrawObject {
        VertexShader = compile vs_5_0 Basic_VS(false, true, false);
        PixelShader  = compile ps_5_0 Basic_PS(false, true, false);
    }
}

technique MainTec3 < string MMDPass = "object"; bool UseTexture = true; bool UseSphereMap = true; bool UseToon = false; > {
    ACCESSORY_OUTLINE_PASS(true)
    pass DrawObject {
        VertexShader = compile vs_5_0 Basic_VS(true, true, false);
        PixelShader  = compile ps_5_0 Basic_PS(true, true, false);
    }
}

// オブジェクト描画用テクニック（PMDモデル用）
technique MainTec4 < string MMDPass = "object"; bool UseTexture = false; bool UseSphereMap = false; bool UseToon = true; > {
    OUTLINE_PASS(false)
    pass DrawObject {
        VertexShader = compile vs_5_0 Basic_VS(false, false, true);
        PixelShader  = compile ps_5_0 Basic_PS(false, false, true);
    }
}

technique MainTec5 < string MMDPass = "object"; bool UseTexture = true; bool UseSphereMap = false; bool UseToon = true; > {
    OUTLINE_PASS(true)
    pass DrawObject {
        VertexShader = compile vs_5_0 Basic_VS(true, false, true);
        PixelShader  = compile ps_5_0 Basic_PS(true, false, true);
    }
}

technique MainTec6 < string MMDPass = "object"; bool UseTexture = false; bool UseSphereMap = true; bool UseToon = true; > {
    OUTLINE_PASS(false)
    pass DrawObject {
        VertexShader = compile vs_5_0 Basic_VS(false, true, true);
        PixelShader  = compile ps_5_0 Basic_PS(false, true, true);
    }
}

technique MainTec7 < string MMDPass = "object"; bool UseTexture = true; bool UseSphereMap = true; bool UseToon = true; > {
    OUTLINE_PASS(true)
    pass DrawObject {
        VertexShader = compile vs_5_0 Basic_VS(true, true, true);
        PixelShader  = compile ps_5_0 Basic_PS(true, true, true);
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
        VertexShader = compile vs_5_0 ZValuePlot_VS();
        PixelShader  = compile ps_5_0 ZValuePlot_PS();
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
    ACCESSORY_OUTLINE_PASS(false)
    pass DrawObject {
        VertexShader = compile vs_5_0 BufferShadow_VS(false, false, false);
        PixelShader  = compile ps_5_0 BufferShadow_PS(false, false, false);
    }
}

technique MainTecBS1  < string MMDPass = "object_ss"; bool UseTexture = true; bool UseSphereMap = false; bool UseToon = false; > {
    ACCESSORY_OUTLINE_PASS(true)
    pass DrawObject {
        VertexShader = compile vs_5_0 BufferShadow_VS(true, false, false);
        PixelShader  = compile ps_5_0 BufferShadow_PS(true, false, false);
    }
}

technique MainTecBS2  < string MMDPass = "object_ss"; bool UseTexture = false; bool UseSphereMap = true; bool UseToon = false; > {
    ACCESSORY_OUTLINE_PASS(false)
    pass DrawObject {
        VertexShader = compile vs_5_0 BufferShadow_VS(false, true, false);
        PixelShader  = compile ps_5_0 BufferShadow_PS(false, true, false);
    }
}

technique MainTecBS3  < string MMDPass = "object_ss"; bool UseTexture = true; bool UseSphereMap = true; bool UseToon = false; > {
    ACCESSORY_OUTLINE_PASS(true)
    pass DrawObject {
        VertexShader = compile vs_5_0 BufferShadow_VS(true, true, false);
        PixelShader  = compile ps_5_0 BufferShadow_PS(true, true, false);
    }
}

// オブジェクト描画用テクニック（PMDモデル用）
technique MainTecBS4  < string MMDPass = "object_ss"; bool UseTexture = false; bool UseSphereMap = false; bool UseToon = true; > {
    OUTLINE_PASS(false)
    pass DrawObject {
        VertexShader = compile vs_5_0 BufferShadow_VS(false, false, true);
        PixelShader  = compile ps_5_0 BufferShadow_PS(false, false, true);
    }
}

technique MainTecBS5  < string MMDPass = "object_ss"; bool UseTexture = true; bool UseSphereMap = false; bool UseToon = true; > {
    OUTLINE_PASS(true)
    pass DrawObject {
        VertexShader = compile vs_5_0 BufferShadow_VS(true, false, true);
        PixelShader  = compile ps_5_0 BufferShadow_PS(true, false, true);
    }
}

technique MainTecBS6  < string MMDPass = "object_ss"; bool UseTexture = false; bool UseSphereMap = true; bool UseToon = true; > {
    OUTLINE_PASS(false)
    pass DrawObject {
        VertexShader = compile vs_5_0 BufferShadow_VS(false, true, true);
        PixelShader  = compile ps_5_0 BufferShadow_PS(false, true, true);
    }
}

technique MainTecBS7  < string MMDPass = "object_ss"; bool UseTexture = true; bool UseSphereMap = true; bool UseToon = true; > {
    OUTLINE_PASS(true)
    pass DrawObject {
        VertexShader = compile vs_5_0 BufferShadow_VS(true, true, true);
        PixelShader  = compile ps_5_0 BufferShadow_PS(true, true, true);
    }
}


///////////////////////////////////////////////////////////////////////////////////////////////
