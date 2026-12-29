////////////////////////////////////////////////////////////////////////////////////////////////
//
//  sm5_tangent_check.fx - 接線 (TANGENT0) と法線マップを確かめる
//  (MikuDanceStudio DX11 / DX12, SM5.0)
//
//  モデルに割り当て、下の ViewMode を書き換えて保存すると表示が変わる。
//  法線マップの陰影がおかしいとき、原因が接線・法線マップ・モデルの法線のどれなのかを見分ける。
//
//    0  凹凸テスト : 法線マップの代わりに、半球の出っ張りを計算で並べる。
//                    どこを見ても「光の側が明るい出っ張り」なら、接線は正しい。
//    1  接線       : U の増える向き (赤 = X, 緑 = Y, 青 = Z。モデル座標で、0.5 が 0)
//    2  従法線     : V の増える向き (色は 1 と同じ)
//    3  w の符号   : 水色 = +1, 橙 = -1。左右反転した UV のモデルでは、中心線で色が
//                    くっきり分かれるのが正しい
//    4  ずれ       : 面の UV から求めた向きとの角度。黒 = 0 度、黄 = 45 度、赤 = 90 度以上。
//                    紫 = 裏返し (w が UV の向きと逆)。灰色 = UV に面積がなく、比べられない
//    5  法線マップ : NormalMapFile を使って照らす。0 が正しいのにここで凹凸が逆に見えるなら、
//                    法線マップの Y の向きが違う。FlipNormalMapY を 1 にして確かめる
//    6  骨の向き   : UV を使わない _BONETANGENT。赤 = 左右, 緑 = 上下, 青 = 前後 に向いている。
//                    面がボーンと垂直に近く、向きが決まらないところは暗くなる
//
//  接線は法線と同じく頂点から面の中へなめらかに補間されるので、丸みの強いところや、粗い
//  ポリゴンでは 4 が少し黄色くなる。モデルの接線は初期ポーズで求めてボーンで回すので、関節を
//  曲げたところや、頂点モーフで大きく動いたところも同じ。それだけなら異常ではない。
//
////////////////////////////////////////////////////////////////////////////////////////////////

#define ViewMode        0

#define BumpCount       24.0    // 0 のとき: UV の 0～1 に並べる出っ張りの数
#define NormalMapFile   "normal.png"    // 5 のとき: このファイルからの相対パス
#define FlipNormalMapY  0       // 0 = DirectX 形式 (緑は下向き), 1 = OpenGL 形式 (緑は上向き)

////////////////////////////////////////////////////////////////////////////////////////////////

float4x4 WorldMatrix    : WORLD;
float4x4 ViewProjMatrix : VIEWPROJECTION;
float3   LightDirection : DIRECTION < string Object = "Light"; >;
float4   MaterialDiffuse : DIFFUSE < string Object = "Geometry"; >;

#if ViewMode == 5
Texture2D<float4> NormalMap < string ResourceName = NormalMapFile; >;
SamplerState NormalSampler = sampler_state {
    texture = <NormalMap>;
    MINFILTER = LINEAR; MAGFILTER = LINEAR; MIPFILTER = LINEAR;
    ADDRESSU = WRAP; ADDRESSV = WRAP;
};
#endif

struct VS_OUT {
    float4 Pos     : SV_Position;
    float2 Tex     : TEXCOORD0;
    float3 Normal  : TEXCOORD1; // 1～4 の色と比較に使う、モデル座標のままの値
    float4 Tangent : TEXCOORD2;
    float3 Local   : TEXCOORD3;
#if ViewMode == 6
    float4 Bone    : TEXCOORD4;
#endif
};

VS_OUT Check_VS(float4 Pos : POSITION, float3 Normal : NORMAL, float2 Tex : TEXCOORD0,
                float4 Tangent : TANGENT0
#if ViewMode == 6
                , float4 Bone : _BONETANGENT
#endif
                )
{
    VS_OUT Out;
    Out.Pos     = mul(mul(float4(Pos.xyz, 1), WorldMatrix), ViewProjMatrix);
    Out.Tex     = Tex;
    Out.Normal  = Normal;
    Out.Tangent = Tangent;
    Out.Local   = Pos.xyz;
#if ViewMode == 6
    Out.Bone    = Bone;
#endif
    return Out;
}

float3 Axis(float3 v)
{
    return normalize(v) * 0.5 + 0.5;
}

// 接線空間の法線 (x = U の向き, y = V の向き) で照らす。MikkTSpace に合わせ、補間した
// 接線と法線は正規化も直交化もせずに使い、従法線はピクセルごとに作る
float3 Lit(VS_OUT In, float3 n)
{
    const float3 bitangent = cross(In.Normal, In.Tangent.xyz) * In.Tangent.w;
    const float3 local = n.x * In.Tangent.xyz + n.y * bitangent + n.z * In.Normal;
    const float3 world = normalize(mul(local, (float3x3)WorldMatrix));
    return 0.12 + 0.8 * saturate(dot(world, -LightDirection) * 0.6 + 0.4);
}

float4 Check_PS(VS_OUT In) : SV_Target
{
    float3 color = 0;
    // 接線がないとき (値が 0) は、紫の縞で知らせる
    if (dot(In.Tangent.xyz, In.Tangent.xyz) < 1e-6) {
        color = frac((In.Pos.x + In.Pos.y) / 16.0) < 0.5 ? float3(1, 0, 1) : float3(0.1, 0, 0.1);
        return float4(color, 1);
    }

#if ViewMode == 0
    const float2 cell = frac(In.Tex * BumpCount) * 2.0 - 1.0;
    const float r = length(cell) / 0.8;
    float3 n = float3(0, 0, 1);
    if (r < 1.0) // 半球の法線。中心から外へ傾く
        n = normalize(float3(cell / 0.8, sqrt(1.0 - r * r) + 0.3));
    color = Lit(In, n);
#elif ViewMode == 1
    color = Axis(In.Tangent.xyz);
#elif ViewMode == 2
    color = Axis(cross(In.Normal, In.Tangent.xyz) * In.Tangent.w);
#elif ViewMode == 3
    color = In.Tangent.w > 0.0 ? float3(0.25, 0.65, 0.95) : float3(0.95, 0.55, 0.15);
    color *= 0.6 + 0.4 * Lit(In, float3(0, 0, 1));
#elif ViewMode == 4
    const float3 px = ddx(In.Local), py = ddy(In.Local);
    const float2 ux = ddx(In.Tex), uy = ddy(In.Tex);
    const float det = ux.x * uy.y - uy.x * ux.y;
    if (abs(det) < 1e-14) {
        color = 0.5;
    } else {
        const float3 n = normalize(In.Normal);
        float3 u = (px * uy.y - py * ux.y) * sign(det); // U の増える向き
        float3 v = (py * ux.x - px * uy.x) * sign(det); // V の増える向き
        u = normalize(u - n * dot(n, u));
        const float3 t = normalize(In.Tangent.xyz);
        const float angle = degrees(acos(clamp(dot(u, t), -1.0, 1.0)));
        color = angle < 45.0 ? lerp(float3(0, 0, 0), float3(1, 1, 0), angle / 45.0)
                             : lerp(float3(1, 1, 0), float3(1, 0, 0), saturate((angle - 45.0) / 45.0));
        if (dot(cross(n, t) * In.Tangent.w, v) < 0.0)
            color = float3(0.7, 0, 1);
    }
#elif ViewMode == 6
    color = abs(normalize(In.Bone.xyz)) * In.Bone.w;
#elif ViewMode == 5
    float3 n = NormalMap.Sample(NormalSampler, In.Tex).xyz * 2.0 - 1.0;
    n.z = sqrt(saturate(1.0 - dot(n.xy, n.xy))); // 青がない形式 (BC5) でも同じになる
    if (FlipNormalMapY)
        n.y = -n.y;
    color = Lit(In, n);
#endif
    return float4(color, MaterialDiffuse.a);
}

////////////////////////////////////////////////////////////////////////////////////////////////

#define CHECK_TECHNIQUE(name, mmdpass)                                          \
    technique name < string MMDPass = mmdpass; > {                              \
        pass Check {                                                            \
            VertexShader = compile vs_5_0 Check_VS();                           \
            PixelShader  = compile ps_5_0 Check_PS();                           \
        }                                                                       \
    }

CHECK_TECHNIQUE(MainTec,   "object")
CHECK_TECHNIQUE(MainTecSS, "object_ss")

// MMD 標準の輪郭と地面の影は描かない
float4 None_VS(float4 Pos : POSITION) : SV_Position { return float4(0, 0, 0, 0); }
float4 None_PS() : SV_Target { return 0; }

technique EdgeTec < string MMDPass = "edge"; > {
    pass DrawEdge {
        VertexShader = compile vs_5_0 None_VS();
        PixelShader  = compile ps_5_0 None_PS();
    }
}
technique ShadowTec < string MMDPass = "shadow"; > {
    pass DrawShadow {
        VertexShader = compile vs_5_0 None_VS();
        PixelShader  = compile ps_5_0 None_PS();
    }
}
