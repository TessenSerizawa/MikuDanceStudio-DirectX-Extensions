////////////////////////////////////////////////////////////////////////////////////////////////
//
//  sm5_adjacency_lines.fx - 隣接情報 (triangleadj) を使う輪郭線の例
//  (MikuDanceStudio DX11 / DX12, SM5.0)
//
//  モデルやアクセサリに割り当てる。ジオメトリシェーダーが隣の三角形を調べて、次の辺に線を引く。
//    * 輪郭   : こちらは表向き、隣は裏向きの辺
//    * 折り目 : 隣の面との角度が CreaseAngle より大きい辺
//    * 端     : 隣がない辺 (材質の境目も端になる。DrawBorder で切り替え)
//
//  カメラを離すと線は細く薄くなり、折り目と端の線は先に消える (輪郭は残る)。
//
//  線は奥行きを書き込まない (ZWriteEnable = FALSE)。半透明の線が奥行きを書くと、後から描く
//  材質がその画素を塗れず、背景の色が筋になって残る。
//
//  本体は triangleadj を書いたパスに、隣接付きのインデックスを自動で作って渡す
//  (辺は頂点位置で照合するので、UV の継ぎ目はつながる)。
//  MMD の輪郭パス (edge) の頂点は法線方向にふくらませてあるため、ここでは object パスで描く。
//
////////////////////////////////////////////////////////////////////////////////////////////////

#define LineWidth    2.0     // 線の太さの上限 (ピクセル)
#define LineWorld    0.06    // 線の太さ (MMD の単位)。離れるとこれに合わせて細くなる
#define DetailNear   40.0    // 折り目と端の線: 1 単位がこのピクセル数以上なら描き、
#define DetailFar    15.0    //                 このピクセル数以下なら描かない
#define DepthOffset  0.03    // 線を面より手前に出す量 (MMD の単位)
#define CreaseAngle  60.0    // 折り目とみなす角度 (度)
#define DrawCrease   1
#define DrawBorder   1
#define LineColor    float3(0.05, 0.05, 0.08)

float4x4 WorldMatrix    : WORLD;
float4x4 ViewProjMatrix : VIEWPROJECTION;
float4x4 ProjMatrix     : PROJECTION;
float3   CameraPosition : POSITION  < string Object = "Camera"; >;
float3   LightDirection : DIRECTION < string Object = "Light"; >;
float4   MaterialDiffuse  : DIFFUSE  < string Object = "Geometry"; >;
float3   MaterialAmbient  : AMBIENT  < string Object = "Geometry"; >;
float3   MaterialEmmisive : EMISSIVE < string Object = "Geometry"; >;
float3   LightDiffuse     : DIFFUSE  < string Object = "Light"; >;
float3   LightAmbient     : AMBIENT  < string Object = "Light"; >;
float2   ViewportSize     : VIEWPORTPIXELSIZE;

Texture2D<float4> ObjectTexture : MATERIALTEXTURE : register(t3);
SamplerState ObjSampler : register(s3) = sampler_state {
    texture = <ObjectTexture>;
    MINFILTER = LINEAR; MAGFILTER = LINEAR; MIPFILTER = LINEAR;
    ADDRESSU = WRAP; ADDRESSV = WRAP;
};

////////////////////////////////////////////////////////////////////////////////////////////////
// 1 パス目: 簡単な 2 階調の塗り

struct VS_OUT {
    float4 Pos    : SV_Position;
    float3 Normal : NORMAL;
    float2 Tex    : TEXCOORD0;
};

VS_OUT Paint_VS(float4 Pos : POSITION, float3 Normal : NORMAL, float2 Tex : TEXCOORD0)
{
    VS_OUT Out;
    Out.Pos    = mul(mul(float4(Pos.xyz, 1), WorldMatrix), ViewProjMatrix);
    Out.Normal = normalize(mul(Normal, (float3x3)WorldMatrix));
    Out.Tex    = Tex;
    return Out;
}

float4 Paint_PS(VS_OUT In, uniform bool useTexture) : SV_Target
{
    float lit = dot(normalize(In.Normal), -LightDirection) > 0.0 ? 1.0 : 0.6;
    float4 color;
    color.rgb = saturate(MaterialAmbient * LightAmbient + MaterialEmmisive + MaterialDiffuse.rgb * LightDiffuse);
    color.a   = MaterialDiffuse.a;
    if (useTexture)
        color *= ObjectTexture.Sample(ObjSampler, In.Tex);
    color.rgb *= lit;
    return color;
}

////////////////////////////////////////////////////////////////////////////////////////////////
// 2 パス目: 隣接情報から線を作る

struct VS_WORLD {
    float3 WorldPos : WORLDPOS;
};

VS_WORLD Line_VS(float4 Pos : POSITION)
{
    VS_WORLD Out;
    Out.WorldPos = mul(float4(Pos.xyz, 1), WorldMatrix).xyz;
    return Out;
}

struct LINE_OUT {
    float4 Pos   : SV_Position;
    float  Alpha : TEXCOORD0;
};

// 距離 w の位置で、MMD の 1 単位が画面の何ピクセルになるか
float PixelsPerUnit(float w)
{
    return abs(ProjMatrix._22) * ViewportSize.y * 0.5 / w;
}

// a-b の辺を四角形にする。detail = true は折り目と端 (離れると消す)
void EmitLine(float3 a, float3 b, bool detail, inout TriangleStream<LINE_OUT> Stream)
{
    // 面に埋もれないように、カメラの方へ一定の距離だけずらす
    a += normalize(CameraPosition - a) * DepthOffset;
    b += normalize(CameraPosition - b) * DepthOffset;
    float4 ca = mul(float4(a, 1), ViewProjMatrix);
    float4 cb = mul(float4(b, 1), ViewProjMatrix);
    if (ca.w <= 0.01 || cb.w <= 0.01)
        return;

    const float scale = PixelsPerUnit((ca.w + cb.w) * 0.5);
    const float width = min(LineWorld * scale, LineWidth);
    float alpha = clamp(width, 0.5, 1.0); // 1 ピクセルより細い線は薄くする (輪郭は半分まで)
    if (detail)
        alpha *= saturate((scale - DetailFar) / (DetailNear - DetailFar));
    if (alpha <= 0.02)
        return;

    float2 dir = (cb.xy / cb.w - ca.xy / ca.w) * ViewportSize;
    if (dot(dir, dir) < 1e-8)
        return;
    dir = normalize(dir);
    const float2 side = float2(-dir.y, dir.x) * max(width, 1.0) / ViewportSize; // 半分の太さ (NDC)

    LINE_OUT o;
    o.Alpha = alpha;
    o.Pos = ca + float4(side * ca.w, 0, 0); Stream.Append(o);
    o.Pos = ca - float4(side * ca.w, 0, 0); Stream.Append(o);
    o.Pos = cb + float4(side * cb.w, 0, 0); Stream.Append(o);
    o.Pos = cb - float4(side * cb.w, 0, 0); Stream.Append(o);
    Stream.RestartStrip();
}

// In[0], In[2], In[4] がこの三角形。In[1], In[3], In[5] は各辺の向こう側の頂点
[maxvertexcount(12)]
void Line_GS(triangleadj VS_WORLD In[6], inout TriangleStream<LINE_OUT> Stream)
{
    float3 normal = cross(In[2].WorldPos - In[0].WorldPos, In[4].WorldPos - In[0].WorldPos);
    if (dot(normal, CameraPosition - In[0].WorldPos) <= 0.0)
        return; // 裏向きの三角形からは線を出さない

    const float creaseCos = cos(radians(CreaseAngle));
    for (int e = 0; e < 3; ++e) {
        const float3 a     = In[e * 2].WorldPos;
        const float3 b     = In[(e * 2 + 2) % 6].WorldPos;
        const float3 other = In[e * 2 + 1].WorldPos;
        const float3 own   = In[(e * 2 + 4) % 6].WorldPos;
        bool draw = false;
        bool detail = false;
        if (all(other == own)) {       // 隣がない
            draw = DrawBorder;
            detail = true;
        } else {
            const float3 next = cross(a - b, other - b); // 隣の三角形 (b, a, other)
            const float len = length(next);
            if (len > 0.0) {
                if (dot(next, CameraPosition - b) <= 0.0)
                    draw = true;       // 輪郭
                else if (DrawCrease && dot(normalize(normal), next / len) < creaseCos)
                    draw = detail = true; // 折り目
            }
        }
        if (draw)
            EmitLine(a, b, detail, Stream);
    }
}

float4 Line_PS(LINE_OUT In) : SV_Target
{
    return float4(LineColor, MaterialDiffuse.a * In.Alpha);
}

////////////////////////////////////////////////////////////////////////////////////////////////

#define OBJECT_TECHNIQUE(name, mmdpass, tex)                                    \
    technique name < string MMDPass = mmdpass; bool UseTexture = tex; > {       \
        pass Paint {                                                            \
            VertexShader = compile vs_5_0 Paint_VS();                           \
            PixelShader  = compile ps_5_0 Paint_PS(tex);                        \
        }                                                                       \
        pass Lines {                                                            \
            CullMode = NONE;                                                    \
            ZWriteEnable = FALSE;                                               \
            AlphaBlendEnable = TRUE;                                            \
            SrcBlend = SRCALPHA;                                                \
            DestBlend = INVSRCALPHA;                                            \
            VertexShader   = compile vs_5_0 Line_VS();                          \
            GeometryShader = compile gs_5_0 Line_GS();                          \
            PixelShader    = compile ps_5_0 Line_PS();                          \
        }                                                                       \
    }

OBJECT_TECHNIQUE(MainTec0,   "object",    false)
OBJECT_TECHNIQUE(MainTec1,   "object",    true)
OBJECT_TECHNIQUE(MainTecSS0, "object_ss", false)
OBJECT_TECHNIQUE(MainTecSS1, "object_ss", true)

// MMD 標準の輪郭は描かない (二重線になるため)
float4 NoEdge_VS(float4 Pos : POSITION) : SV_Position { return float4(0, 0, 0, 0); }
float4 NoEdge_PS() : SV_Target { return 0; }

technique EdgeTec < string MMDPass = "edge"; > {
    pass DrawEdge {
        VertexShader = compile vs_5_0 NoEdge_VS();
        PixelShader  = compile ps_5_0 NoEdge_PS();
    }
}
