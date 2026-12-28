// Effect front end: parsing of MME-style (SM2/SM3) and SM6.0 effects.
// Pure C++ - runs without a GPU or the D3D compilers.
#include <algorithm>
#include <cstdio>
#include <string>

#include "mikudancestudio/effect/fx_document.hpp"

using namespace mikudancestudio::effect;

namespace {
int g_failures = 0;

void Check(bool condition, const char* what) {
    if (!condition) {
        std::printf("FAIL: %s\n", what);
        ++g_failures;
    }
}

bool Contains(const std::string& haystack, const char* needle) {
    return haystack.find(needle) != std::string::npos;
}

// Typical MME full.fx-style legacy effect (already preprocessed).
const char kLegacy[] = R"FX(
#line 1 "full.fx"
float4x4 WorldViewProjMatrix : WORLDVIEWPROJECTION;
float4x4 WorldMatrix         : WORLD;
float3   LightDirection      : DIRECTION < string Object = "Light"; >;
float4   MaterialDiffuse     : DIFFUSE  < string Object = "Geometry"; >;
shared float4 Shared         : CONTROLOBJECT < string name = "(self)"; >;
float    EdgeWidth = 0.5;
float4   Tint = float4(1, 0.5, 0.25, 1);
bool     use_texture;
static const float PI = 3.14159;

texture ObjectTexture: MATERIALTEXTURE;
sampler ObjTexSampler = sampler_state {
    texture = <ObjectTexture>;
    MINFILTER = LINEAR;
    MAGFILTER = LINEAR;
    AddressU  = CLAMP;
};

struct VS_OUTPUT {
    float4 Pos : POSITION;
    float2 Tex : TEXCOORD1;
};

VS_OUTPUT Basic_VS(float4 Pos : POSITION, float2 Tex : TEXCOORD0, uniform bool useTexture,
                   uniform bool useSphereMap = false)
{
    VS_OUTPUT Out = (VS_OUTPUT)0;
    Out.Pos = mul(Pos, WorldViewProjMatrix);
    Out.Tex = Tex;
    return Out;
}

float4 Basic_PS(VS_OUTPUT IN, uniform bool useTexture) : COLOR0
{
    float4 Color = MaterialDiffuse;
    if (useTexture) Color *= tex2D(ObjTexSampler, IN.Tex);
    return Color;
}

technique MainTec0 < string MMDPass = "object"; bool UseTexture = false; > {
    pass DrawObject {
        AlphaBlendEnable = TRUE;
        SrcBlend = SRCALPHA;
        CullMode = NONE;
        VertexShader = compile vs_3_0 Basic_VS(false);
        PixelShader  = compile ps_3_0 Basic_PS(false);
    }
}

technique EdgeTec < string MMDPass = "edge"; > { }
)FX";

const char kSm6[] = R"FX(
cbuffer Scene : register(b0) {
    float4x4 WorldViewProj : WORLDVIEWPROJECTION;
    float4   Diffuse : DIFFUSE < string Object = "Geometry"; >;
};
Texture2D<float4> ObjTex : MATERIALTEXTURE;
texture2D Legacy : MATERIALSPHEREMAP;
SamplerState LinearWrap = sampler_state { Filter = MIN_MAG_MIP_LINEAR; AddressU = WRAP; };
SamplerComparisonState ShadowCmp { ComparisonFunc = LESS_EQUAL; };

struct VSOut { float4 pos : SV_Position; float2 uv : TEXCOORD0; };

[shader("vertex")]
VSOut VS(float3 pos : POSITION, float2 uv : TEXCOORD0) {
    VSOut o; o.pos = mul(float4(pos, 1), WorldViewProj); o.uv = uv; return o;
}
float4 PS(VSOut i, uniform float scale) : SV_Target {
    return ObjTex.Sample(LinearWrap, i.uv) * Diffuse * scale;
}

technique11 Main < string MMDPass = "object"; > {
    pass P0 {
        SetVertexShader(CompileShader(vs_6_0, VS()));
        SetGeometryShader(NULL);
        SetPixelShader(CompileShader(ps_6_0, PS(2.0)));
    }
}
technique Alt { pass { ZEnable = FALSE; VertexShader = compile vs_6_0 VS(); PixelShader = compile ps_6_6 PS(0.5); } }
)FX";

void TestLegacy() {
    FxDocument doc;
    std::string error;
    Check(ParseFx(kLegacy, &doc, &error), ("legacy parse: " + error).c_str());

    const auto* wvp = doc.FindParameter("WorldViewProjMatrix");
    Check(wvp && wvp->semantic == "WORLDVIEWPROJECTION" && wvp->type == "float4x4", "WVP");
    const auto* light = doc.FindParameter("LightDirection");
    Check(light && light->annotations.size() == 1 && light->annotations[0].name == "Object" &&
              light->annotations[0].value == "Light",
          "annotation parsed");
    const auto* edge = doc.FindParameter("EdgeWidth");
    Check(edge && edge->defaultValue.size() == 1 && edge->defaultValue[0] == 0.5f, "scalar default");
    const auto* tint = doc.FindParameter("Tint");
    Check(tint && tint->defaultValue.size() == 4 && tint->defaultValue[2] == 0.25f, "vector default");
    const auto* pi = doc.FindParameter("PI");
    Check(pi && pi->isStatic, "static const recognised");
    const auto* tex = doc.FindParameter("ObjectTexture");
    Check(tex && tex->klass == FxParameterClass::Texture && tex->semantic == "MATERIALTEXTURE",
          "texture parameter");
    const auto* samp = doc.FindParameter("ObjTexSampler");
    Check(samp && samp->klass == FxParameterClass::Sampler && samp->samplerStates.size() == 4 &&
              samp->samplerStates[0].value == "<ObjectTexture>",
          "sampler_state parsed");

    Check(doc.techniques.size() == 2, "two techniques");
    if (doc.techniques.size() == 2) {
        const auto& t = doc.techniques[0];
        Check(t.name == "MainTec0" && t.annotations.size() == 2, "technique annotations");
        Check(t.passes.size() == 1 && t.passes[0].name == "DrawObject", "pass name");
        if (!t.passes.empty()) {
            const auto& p = t.passes[0];
            Check(p.states.size() == 3, "three render states");
            Check(p.vertexShader.profile == "vs_3_0" && p.vertexShader.function == "Basic_VS" &&
                      p.vertexShader.arguments.size() == 1,
                  "vertex shader call");
            std::string wrapper, entry;
            Check(BuildEntryWrapper(doc, p.vertexShader, "__mds_vs0", &wrapper, &entry, &error),
                  ("wrapper: " + error).c_str());
            Check(entry == "__mds_vs0" &&
                      Contains(wrapper, "VS_OUTPUT __mds_vs0(float4 Pos : POSITION, float2 Tex : "
                                        "TEXCOORD0)") &&
                      Contains(wrapper, "return Basic_VS(Pos, Tex, (false), (false));"),
                  ("wrapper text: " + wrapper).c_str());
            Check(BuildEntryWrapper(doc, p.pixelShader, "__mds_ps0", &wrapper, &entry, &error) &&
                      Contains(wrapper, ": COLOR0") &&
                      Contains(wrapper, "return Basic_PS(IN, (false));"),
                  ("ps wrapper: " + wrapper).c_str());
        }
        Check(doc.techniques[1].passes.empty(), "empty technique");
    }
    Check(!doc.UsesShaderModel6(), "legacy is not SM6");

    // Effect-only syntax removed, HLSL kept, line count preserved.
    const std::string& clean = doc.cleanSource;
    Check(!Contains(clean, "technique") && !Contains(clean, "sampler_state") &&
              !Contains(clean, "string Object") && !Contains(clean, "shared "),
          "effect syntax stripped");
    Check(Contains(clean, "sampler ObjTexSampler") && Contains(clean, "float4 Basic_PS(") &&
              Contains(clean, "float4   Tint = float4(1, 0.5, 0.25, 1);"),
          "HLSL kept");
    const auto lines = [](const std::string& s) {
        return std::count(s.begin(), s.end(), '\n');
    };
    Check(lines(clean) == lines(kLegacy), "line count preserved");
}

void TestSm6() {
    FxDocument doc;
    std::string error;
    Check(ParseFx(kSm6, &doc, &error), ("sm6 parse: " + error).c_str());
    Check(doc.UsesShaderModel6(), "SM6 detected");
    Check(SourceMentionsShaderModel6(kSm6) && !SourceMentionsShaderModel6(kLegacy),
          "raw SM6 scan");

    const auto* wvp = doc.FindParameter("WorldViewProj");
    Check(wvp && wvp->cbuffer == "Scene" && wvp->semantic == "WORLDVIEWPROJECTION", "cbuffer member");
    const auto* diffuse = doc.FindParameter("Diffuse");
    Check(diffuse && diffuse->annotations.size() == 1, "cbuffer member annotation");
    const auto* objTex = doc.FindParameter("ObjTex");
    Check(objTex && objTex->type == "Texture2D<float4>" && objTex->klass == FxParameterClass::Texture,
          "templated texture");
    const auto* linear = doc.FindParameter("LinearWrap");
    Check(linear && linear->samplerStates.size() == 2 && linear->samplerStates[0].name == "Filter",
          "SamplerState block");
    const auto* cmp = doc.FindParameter("ShadowCmp");
    Check(cmp && cmp->samplerStates.size() == 1, "D3D10-style sampler block without '='");

    Check(doc.techniques.size() == 2, "two SM6 techniques");
    if (doc.techniques.size() == 2 && doc.techniques[0].passes.size() == 1) {
        const auto& p = doc.techniques[0].passes[0];
        Check(p.vertexShader.profile == "vs_6_0" && p.vertexShader.function == "VS", "SetVertexShader");
        Check(p.pixelShader.profile == "ps_6_0" && p.pixelShader.arguments.size() == 1 &&
                  p.pixelShader.arguments[0] == "2.0",
              "SetPixelShader args");
        std::string wrapper, entry;
        Check(BuildEntryWrapper(doc, p.vertexShader, "__vs", &wrapper, &entry, &error) &&
                  entry == "VS" && wrapper.empty(),
              "no wrapper without uniforms");
        Check(BuildEntryWrapper(doc, p.pixelShader, "__ps", &wrapper, &entry, &error) &&
                  Contains(wrapper, "float4 __ps(VSOut i) : SV_Target { return PS(i, (2.0)); }"),
              ("sm6 wrapper: " + wrapper).c_str());
    }
    if (doc.techniques.size() == 2 && doc.techniques[1].passes.size() == 1) {
        const auto& p = doc.techniques[1].passes[0];
        Check(p.pixelShader.profile == "ps_6_6" && p.states.size() == 1, "classic pass with SM6");
    }

    const std::string modern = ModernizeTypeNames(doc.cleanSource);
    Check(Contains(modern, "Texture2D Legacy") && Contains(modern, "Texture2D<float4> ObjTex"),
          "texture2D modernised");
    Check(!Contains(doc.cleanSource, "Filter =") && !Contains(doc.cleanSource, "ComparisonFunc") &&
              Contains(doc.cleanSource, "SamplerComparisonState ShadowCmp"),
          "sampler blocks stripped");
}

// Post-effect constructs: render targets, script globals, pass scripts.
const char kPost[] = R"FX(
float Script : STANDARDSGLOBAL < string ScriptOutput = "color"; string ScriptClass = "scene";
    string ScriptOrder = "postprocess"; > = 0.8;
texture2D ScnMap : RENDERCOLORTARGET < float2 ViewPortRatio = {1.0, 1.0}; int MipLevels = 1;
    string Format = "A8R8G8B8"; >;
sampler2D ScnSamp = sampler_state { texture = <ScnMap>; MinFilter = POINT; AddressU = CLAMP; };
float4 PS_Copy(float2 uv : TEXCOORD0) : COLOR { return tex2D(ScnSamp, uv); }
technique Post < string Script = "RenderColorTarget0=ScnMap;" "ScriptExternal=Color;"; > {
    pass Copy < string Script = "RenderColorTarget0=;Draw=Buffer;"; > {
        ZEnable = false; ColorWriteEnable[0] = RED | GREEN;
        PixelShader = compile ps_2_0 PS_Copy();
    }
}
)FX";

void TestPost() {
    FxDocument doc;
    std::string error;
    Check(ParseFx(kPost, &doc, &error), ("post parse: " + error).c_str());
    const auto* script = doc.FindParameter("Script");
    Check(script && script->annotations.size() == 3 && script->defaultValue.size() == 1 &&
              script->defaultValue[0] == 0.8f,
          "STANDARDSGLOBAL with annotations and initializer");
    const auto* scn = doc.FindParameter("ScnMap");
    Check(scn && scn->annotations.size() == 3 && scn->annotations[0].value == "{1.0, 1.0}" &&
              scn->annotations[2].value == "A8R8G8B8",
          "render target annotations");
    Check(doc.techniques.size() == 1 &&
              doc.techniques[0].annotations[0].value == "RenderColorTarget0=ScnMap;ScriptExternal=Color;",
          "concatenated technique script");
    if (!doc.techniques.empty() && !doc.techniques[0].passes.empty()) {
        const auto& p = doc.techniques[0].passes[0];
        Check(p.annotations.size() == 1 && !p.vertexShader.present() &&
                  p.pixelShader.function == "PS_Copy",
              "pixel-only pass");
        Check(p.states.size() == 2 && p.states[1].index == "0" &&
                  p.states[1].value == "RED | GREEN",
              "indexed state");
    }
}

void TestErrors() {
    FxDocument doc;
    std::string error;
    Check(!ParseFx("technique T { pass P { VertexShader = asm { vs_1_1 }; } }", &doc, &error) &&
              error.find("line 1") != std::string::npos,
          "asm shader rejected with line number");
    Check(!ParseFx("float4 x : SEM <", &doc, &error), "unterminated annotation");
}
} // namespace

void TestExtraStages() {
    static const char kSource[] = R"FX(
float4 VS(float4 p : POSITION) : SV_Position { return p; }
[maxvertexcount(3)] void GS(triangle float4 i[3] : SV_Position, inout TriangleStream<float4> s) {}
float4 PS() : SV_Target { return 1; }
technique T { pass P {
    VertexShader = compile vs_5_0 VS();
    HullShader = compile hs_5_0 HS();
    DomainShader = compile ds_5_0 DS();
    GeometryShader = compile gs_5_0 GS();
    PixelShader = compile ps_5_0 PS();
} }
technique11 U { pass P {
    SetVertexShader(CompileShader(vs_5_0, VS()));
    SetGeometryShader(CompileShader(gs_5_0, GS()));
    SetPixelShader(CompileShader(ps_5_0, PS()));
} }
)FX";
    FxDocument doc;
    std::string error;
    Check(ParseFx(kSource, &doc, &error), ("extra stages parse: " + error).c_str());
    Check(doc.techniques.size() == 2, "extra stages: two techniques");
    if (doc.techniques.size() == 2) {
        const auto& p = doc.techniques[0].passes[0];
        Check(p.geometryShader.profile == "gs_5_0" && p.geometryShader.function == "GS", "GS assignment");
        Check(p.hullShader.profile == "hs_5_0" && p.hullShader.function == "HS", "HS assignment");
        Check(p.domainShader.profile == "ds_5_0" && p.domainShader.function == "DS", "DS assignment");
        const auto& q = doc.techniques[1].passes[0];
        Check(q.geometryShader.function == "GS" && !q.hullShader.present(), "SetGeometryShader");
    }
    Check(SourceMentionsShaderModel4Or5(kSource), "SM5 detected");
    // FXC's preprocessor leaves #line directives inside pass blocks.
    FxDocument lined;
    Check(ParseFx("float4 VS() : SV_Position { return 0; }\n"
                  "technique T { pass P {\n#line 197 \"a.fx\"\n"
                  "VertexShader = compile vs_5_0 VS(); } }\n",
                  &lined, &error),
          ("#line inside a pass: " + error).c_str());
    Check(!doc.UsesShaderModel6(), "not SM6");
}

void TestCompute() {
    const char* kSource =
        "Texture2D<float4> OutMap : RENDERCOLORTARGET;\n"
        "RWTexture2D<float4> OutUav : register(u0) < string Texture = \"OutMap\"; >;\n"
        "[numthreads(8, 8, 1)] void CS(uint3 id : SV_DispatchThreadID) { OutUav[id.xy] = 1; }\n"
        "technique T { pass Run < string Dispatch = \"4,2,1\"; > {\n"
        "  ComputeShader = compile cs_5_0 CS(); } }\n";
    FxDocument doc;
    std::string error;
    Check(ParseFx(kSource, &doc, &error), ("compute parse: " + error).c_str());
    if (doc.techniques.size() == 1 && doc.techniques[0].passes.size() == 1) {
        const auto& p = doc.techniques[0].passes[0];
        Check(p.computeShader.profile == "cs_5_0" && p.computeShader.function == "CS", "CS assignment");
        Check(!p.vertexShader.present() && !p.pixelShader.present(), "compute-only pass");
        Check(p.annotations.size() == 1 && p.annotations[0].value == "4,2,1", "Dispatch annotation");
    }
    const FxParameter* rw = doc.FindParameter("OutUav");
    Check(rw != nullptr && rw->klass == FxParameterClass::Other && rw->annotations.size() == 1 &&
              rw->annotations[0].value == "OutMap",
          "RWTexture2D parameter with Texture annotation");
    Check(doc.cleanSource.find("string Texture") == std::string::npos, "annotation stripped");
}

void TestStreamOutput() {
    const char* kSource =
        "struct V { float4 Pos : SV_Position; float2 Tex : TEXCOORD0; };\n"
        "V VS(V v) { return v; }\n"
        "[maxvertexcount(3)] void GS(triangle V v[3], inout TriangleStream<V> s) { s.Append(v[0]); }\n"
        "RWByteAddressBuffer Captured < int Size = 65536; >;\n"
        "technique T { pass P < string StreamOut = \"Captured\"; > {\n"
        "  VertexShader = compile vs_5_0 VS();\n"
        "  GeometryShader = ConstructGSWithSO(CompileShader(gs_5_0, GS()), \"SV_Position.xyzw; TEXCOORD0.xy\");\n"
        "} pass Q { SetGeometryShader(ConstructGSWithSO(compile gs_5_0 GS(), \"0:TEXCOORD0.xy\", NULL, NULL, NULL, 0)); } }\n";
    FxDocument doc;
    std::string error;
    Check(ParseFx(kSource, &doc, &error), ("SO parse: " + error).c_str());
    if (doc.techniques.size() == 1 && doc.techniques[0].passes.size() == 2) {
        const auto& p = doc.techniques[0].passes[0];
        Check(p.geometryShader.function == "GS" && p.geometryShader.profile == "gs_5_0", "SO shader");
        Check(p.geometryShader.streamOutput == "SV_Position.xyzw; TEXCOORD0.xy", "SO declaration");
        const auto& q = doc.techniques[0].passes[1];
        Check(q.geometryShader.function == "GS" && q.geometryShader.streamOutput == "0:TEXCOORD0.xy",
              "SetGeometryShader(ConstructGSWithSO(...))");
    }
}

// The alpha test wraps pixel shaders whose colour output 0 is recognised.
void TestAlphaTest() {
    const char source[] = R"FX(
struct Out { float4 Extra : SV_Target1; float4 Colour : SV_Target0; float Z : SV_Depth; };
float4 VS(float4 p : POSITION) : SV_Position { return p; }
float4 Plain_PS(float4 p : SV_Position) : SV_Target { return p; }
Out Struct_PS(float4 p : SV_Position, uniform float k) { Out o; o.Extra = 0; o.Colour = k; o.Z = 0; return o; }
void Void_PS(float4 p : SV_Position, out float4 c : SV_Target) { c = p; }
technique T {
    pass P0 { VertexShader = compile vs_5_0 VS(); PixelShader = compile ps_5_0 Plain_PS(); }
    pass P1 { VertexShader = compile vs_5_0 VS(); PixelShader = compile ps_5_0 Struct_PS(0.5); }
    pass P2 { VertexShader = compile vs_5_0 VS(); PixelShader = compile ps_5_0 Void_PS(); }
}
)FX";
    FxDocument doc;
    std::string error, wrapper, entry;
    Check(ParseFx(source, &doc, &error), "alpha test source parses");
    if (doc.techniques.empty() || doc.techniques[0].passes.size() != 3)
        return Check(false, "alpha test passes");
    const auto& passes = doc.techniques[0].passes;
    Check(BuildEntryWrapper(doc, passes[0].pixelShader, "w0", &wrapper, &entry, &error, true) && entry == "w0" &&
              Contains(wrapper, "__mds_alpha_test(__mds_out.a)"),
          "alpha test wraps a float4 pixel shader");
    Check(BuildEntryWrapper(doc, passes[1].pixelShader, "w1", &wrapper, &entry, &error, true) && entry == "w1" &&
              Contains(wrapper, "__mds_alpha_test(__mds_out.Colour.a)"),
          "alpha test finds colour 0 in an output struct");
    Check(BuildEntryWrapper(doc, passes[2].pixelShader, "w2", &wrapper, &entry, &error, true) &&
              entry == "Void_PS" && wrapper.empty(),
          "unrecognised outputs keep their entry point");
    Check(BuildEntryWrapper(doc, passes[0].pixelShader, "w3", &wrapper, &entry, &error) && entry == "Plain_PS",
          "no alpha test: no wrapper");
}

int main() {
    TestLegacy();
    TestCompute();
    TestAlphaTest();
    TestStreamOutput();
    TestSm6();
    TestPost();
    TestErrors();
    TestExtraStages();
    if (g_failures != 0) {
        std::printf("%d failure(s)\n", g_failures);
        return 1;
    }
    std::printf("PASS\n");
    return 0;
}
