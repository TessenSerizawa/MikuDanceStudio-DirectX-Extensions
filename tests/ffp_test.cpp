// Fixed-function emulation: generated HLSL for typical MikuMikuDance states.
#include <cstdio>
#include <string>

#include "../src/d3d9rhi/ffp.hpp"

using namespace mikudancestudio::d3d9rhi;

namespace {
int g_failures = 0;
void Check(bool condition, const std::string& what) {
    if (!condition) {
        std::printf("FAIL: %s\n", what.c_str());
        ++g_failures;
    }
}
bool Has(const std::string& s, const char* needle) {
    return s.find(needle) != std::string::npos;
}
} // namespace

int main() {
    // Lit model with one directional light, texture + sphere map (stage 1 generated coords).
    FfpVertexKey vk;
    vk.hasNormal = true;
    vk.texCoordSize[0] = 2;
    vk.lighting = true;
    vk.specularEnable = true;
    vk.colorVertex = false;
    vk.lightType[0] = 3;
    vk.stageCount = 2;
    vk.texCoordIndex[1] = 0x10000; // CAMERASPACENORMAL
    vk.textureTransform[1] = 2;    // COUNT2
    const std::string vs = BuildFfpVertexHlsl(vk);
    Check(Has(vs, "float4 pos : POSITION0;") && Has(vs, "float3 normal : NORMAL0;") &&
              Has(vs, "float4 tc0 : TEXCOORD0;"),
          "vertex inputs");
    Check(Has(vs, "o.pos.xy += c[276].xy * o.pos.w;"), "half-pixel offset");
    Check(Has(vs, "float3 L = -normalize(c[28].xyz);"), "directional light");
    Check(Has(vs, "float4 Md = c[16];"), "material diffuse without colour vertex");
    Check(Has(vs, "accSpecular +="), "specular");
    Check(Has(vs, "o.t0 = vin.tc0;") && Has(vs, "o.t1 = mul(float4(N, 1), float4x4(c[84]"),
          "texcoord passthrough + generated + transform");

    FfpVertexKey rhw;
    rhw.positionT = true;
    rhw.hasColor0 = true;
    rhw.texCoordSize[0] = 2;
    const std::string vs2 = BuildFfpVertexHlsl(rhw);
    Check(Has(vs2, "POSITIONT0") && Has(vs2, "vin.pos.x + 0.5 - vp.x") && Has(vs2, "o.d0 = vin.d0;"),
          "pre-transformed vertices");

    FfpPixelKey pk;
    pk.stages[0].colorOp = 4; // MODULATE texture * diffuse
    pk.stages[0].colorArg1 = 2;
    pk.stages[0].colorArg2 = 0;
    pk.stages[0].alphaOp = 4;
    pk.stages[0].alphaArg1 = 2;
    pk.stages[0].alphaArg2 = 0;
    pk.stages[0].textured = true;
    pk.stages[1].colorOp = 7; // ADD sphere map
    pk.stages[1].colorArg1 = 2;
    pk.stages[1].colorArg2 = 1;
    pk.stages[1].alphaOp = 1;
    pk.stages[1].textured = true;
    pk.specularEnable = true;
    const std::string ps = BuildFfpPixelHlsl(pk);
    Check(Has(ps, "float4 tex0 = t0.Sample(s0, input.t0.xy);"), "stage 0 sample");
    Check(Has(ps, "(tex0).rgb * (diffuse).rgb"), "modulate");
    Check(Has(ps, "(tex1).rgb + (current).rgb") && Has(ps, "float a = current.a;"),
          "add with alpha passthrough");
    Check(Has(ps, "current.rgb = saturate(current.rgb + specular.rgb);"), "specular add");
    Check(Has(ps, "if (!mdsPass) discard;"), "alpha test");

    FfpPixelKey untextured = pk;
    untextured.stages[0].textured = false;
    Check(Has(BuildFfpPixelHlsl(untextured), "float4 tex0 = float4(1, 1, 1, 1);"),
          "NULL texture is white");
    Check(pk.Serialize() != untextured.Serialize() && vk.Serialize() != rhw.Serialize(),
          "keys distinguish states");

    if (g_failures != 0) {
        std::printf("%s\n%s\n", vs.c_str(), ps.c_str());
        return 1;
    }
    std::printf("PASS\n");
    return 0;
}
