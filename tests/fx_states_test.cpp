// Effect state translation: D3D9 render states and D3D9/D3D11 sampler states.
// Pure C++ (RHI types only) - runs without a GPU.
#include <cstdio>
#include <string>

#include "mikudancestudio/effect/fx_states.hpp"

using namespace mikudancestudio;
using namespace mikudancestudio::effect;

namespace {
int g_failures = 0;
void Check(bool condition, const char* what) {
    if (!condition) {
        std::printf("FAIL: %s\n", what);
        ++g_failures;
    }
}
} // namespace

int main() {
    rhi::PipelineDesc desc; // host state the pass inherits
    desc.raster.cull = rhi::Cull::None;
    FxPassExtras extras;
    std::vector<std::string> warnings;
    ApplyPassStates({{"AlphaBlendEnable", "", "TRUE"},
                     {"SrcBlend", "", "SRCALPHA"},
                     {"DestBlend", "", "D3DBLEND_INVSRCALPHA"},
                     {"ZWriteEnable", "", "false"},
                     {"ZFunc", "", "LESS"},
                     {"CullMode", "", "CCW"},
                     {"ColorWriteEnable", "", "RED | GREEN | BLUE"},
                     {"StencilEnable", "", "TRUE"},
                     {"StencilRef", "", "0x80"},
                     {"StencilPass", "", "REPLACE"},
                     {"AlphaTestEnable", "", "TRUE"},
                     {"AlphaRef", "", "128"},
                     {"AlphaFunc", "", "GREATEREQUAL"},
                     {"FogEnable", "", "FALSE"},
                     {"PointSize", "", "4"}},
                    &desc, &extras, &warnings);
    Check(desc.blend.enable && desc.blend.src == rhi::Blend::SrcAlpha &&
              desc.blend.dst == rhi::Blend::InvSrcAlpha,
          "blend");
    Check(!desc.depthStencil.depthWrite && desc.depthStencil.depthFunc == rhi::Compare::Less,
          "depth");
    Check(desc.raster.cull == rhi::Cull::CounterClockwise, "cull");
    Check(desc.blend.writeMask == 0x7, "write mask");
    Check(desc.depthStencil.stencilEnable && extras.hasStencilRef && extras.stencilRef == 0x80 &&
              desc.depthStencil.stencilPass == rhi::StencilOp::Replace,
          "stencil");
    Check(extras.alphaTestEnable && extras.alphaFunc == rhi::Compare::GreaterEqual &&
              extras.alphaRef > 0.5f && extras.alphaRef < 0.51f,
          "alpha test extras");
    Check(warnings.size() == 1 && warnings[0].find("PointSize") == 0, "one unsupported state");

    rhi::SamplerDesc s9;
    std::string texture;
    warnings.clear();
    BuildSamplerDesc({{"texture", "", "<ObjectTexture>"},
                      {"MINFILTER", "", "LINEAR"},
                      {"MAGFILTER", "", "LINEAR"},
                      {"MIPFILTER", "", "NONE"},
                      {"ADDRESSU", "", "CLAMP"},
                      {"AddressV", "", "D3DTADDRESS_BORDER"},
                      {"BorderColor", "", "0xFF0000FF"}},
                     &s9, &texture, &warnings);
    Check(texture == "ObjectTexture", "texture binding");
    Check(s9.minFilter == rhi::Filter::Linear && s9.magFilter == rhi::Filter::Linear && !s9.mipmaps,
          "d3d9 filters");
    Check(s9.addressU == rhi::Address::Clamp && s9.addressV == rhi::Address::Border, "address");
    Check(s9.borderColor[2] == 1.0f && s9.borderColor[3] == 1.0f && s9.borderColor[0] == 0.0f,
          "ARGB border color");
    Check(warnings.empty(), "no sampler warnings");

    rhi::SamplerDesc s11;
    BuildSamplerDesc({{"Filter", "", "COMPARISON_MIN_MAG_LINEAR_MIP_POINT"},
                      {"ComparisonFunc", "", "LESS_EQUAL"},
                      {"AddressU", "", "MIRROR_ONCE"},
                      {"BorderColor", "", "float4(0.25, 0.5, 0.75, 1)"}},
                     &s11, &texture, &warnings);
    Check(s11.comparisonEnable && s11.comparison == rhi::Compare::LessEqual, "comparison sampler");
    Check(s11.minFilter == rhi::Filter::Linear && s11.magFilter == rhi::Filter::Linear &&
              s11.mipFilter == rhi::Filter::Point && s11.mipmaps,
          "d3d11 filter split");
    Check(s11.addressU == rhi::Address::MirrorOnce, "mirror once");
    Check(s11.borderColor[0] == 0.25f && s11.borderColor[2] == 0.75f, "float4 border color");

    rhi::SamplerDesc aniso;
    BuildSamplerDesc({{"Filter", "", "ANISOTROPIC"}, {"MaxAnisotropy", "", "8"}}, &aniso, &texture,
                     &warnings);
    Check(aniso.minFilter == rhi::Filter::Anisotropic && aniso.maxAnisotropy == 8, "anisotropic");

    if (g_failures != 0) {
        std::printf("%d failure(s)\n", g_failures);
        return 1;
    }
    std::printf("PASS\n");
    return 0;
}
