// ===========================================================================
// SM6.0 effect sample for MikuDanceStudio (DX12 + DXC)
// ===========================================================================
// Same structure as an MME effect: global parameters bound by semantic and
// annotation, techniques selected by MMDPass, uniform arguments in the
// compile statement.  Differences from SM2/SM3 effects:
//
//   * shader profiles are *_6_x (vs_6_0, ps_6_0, ... up to what the GPU reports);
//   * modern resource syntax: Texture2D + SamplerState and Tex.Sample(...)
//     (tex2D / sampler2D are not available in DXC);
//   * one constant buffer: plain globals, or a single cbuffer at b0;
//   * textures t0-t15 / samplers s0-s15 in the pixel shader (t0-t3 / s0-s3
//     in the vertex shader), register space 0, no UAVs;
//   * no AlphaTestEnable - use clip() instead.
//
// Both technique styles are accepted:
//     VertexShader = compile vs_6_0 VS();
//     SetVertexShader(CompileShader(vs_6_0, VS()));
// `MDS_SM6` is defined while this file is preprocessed.
// ===========================================================================

float4x4 WorldViewProjMatrix : WORLDVIEWPROJECTION;
float4x4 WorldMatrix         : WORLD;
float3   LightDirection      : DIRECTION < string Object = "Light"; >;
float3   CameraPosition      : POSITION  < string Object = "Camera"; >;
float4   MaterialDiffuse     : DIFFUSE   < string Object = "Geometry"; >;
float3   MaterialAmbient     : AMBIENT   < string Object = "Geometry"; >;
float4   MaterialSpecular    : SPECULAR  < string Object = "Geometry"; >;
float    SpecularPower       : SPECULARPOWER < string Object = "Geometry"; >;
float    AlphaClip = 0.01;

Texture2D<float4> ObjectTexture : MATERIALTEXTURE;
Texture2D<float4> ObjectToon    : MATERIALTOONTEXTURE;

SamplerState LinearWrap = sampler_state {
    Filter = MIN_MAG_MIP_LINEAR;
    AddressU = WRAP;
    AddressV = WRAP;
};
SamplerState LinearClamp = sampler_state {
    Filter = MIN_MAG_MIP_LINEAR;
    AddressU = CLAMP;
    AddressV = CLAMP;
};

struct VSIn {
    float4 pos    : POSITION;
    float3 normal : NORMAL;
    float2 uv     : TEXCOORD0;
};

struct VSOut {
    float4 pos    : SV_Position;
    float3 normal : TEXCOORD0;
    float3 eye    : TEXCOORD1;
    float2 uv     : TEXCOORD2;
};

VSOut Basic_VS(VSIn input) {
    VSOut o;
    o.pos = mul(input.pos, WorldViewProjMatrix);
    o.normal = normalize(mul(input.normal, (float3x3)WorldMatrix));
    o.eye = CameraPosition - mul(input.pos, WorldMatrix).xyz;
    o.uv = input.uv;
    return o;
}

float4 Basic_PS(VSOut input, uniform bool useTexture, uniform bool useToon) : SV_Target {
    float3 n = normalize(input.normal);
    float3 l = -LightDirection;
    float4 color = float4(saturate(MaterialAmbient + MaterialDiffuse.rgb), MaterialDiffuse.a);
    if (useTexture)
        color *= ObjectTexture.Sample(LinearWrap, input.uv);
    if (useToon) {
        const float lambert = saturate(dot(n, l) * 0.5 + 0.5);
        color.rgb *= ObjectToon.Sample(LinearClamp, float2(0.0, 1.0 - lambert)).rgb;
    }
    const float3 h = normalize(normalize(input.eye) + l);
    color.rgb += pow(saturate(dot(h, n)), SpecularPower) * MaterialSpecular.rgb;
    clip(color.a - AlphaClip); // replaces AlphaTestEnable
    return color;
}

technique MainTec0 < string MMDPass = "object"; bool UseTexture = false; bool UseToon = false; > {
    pass DrawObject {
        VertexShader = compile vs_6_0 Basic_VS();
        PixelShader  = compile ps_6_0 Basic_PS(false, false);
    }
}

technique MainTec1 < string MMDPass = "object"; bool UseTexture = true; bool UseToon = false; > {
    pass DrawObject {
        VertexShader = compile vs_6_0 Basic_VS();
        PixelShader  = compile ps_6_0 Basic_PS(true, false);
    }
}

technique MainTecToon < string MMDPass = "object"; bool UseTexture = true; bool UseToon = true; > {
    pass DrawObject {
        SetVertexShader(CompileShader(vs_6_0, Basic_VS()));
        SetPixelShader(CompileShader(ps_6_0, Basic_PS(true, true)));
    }
}
