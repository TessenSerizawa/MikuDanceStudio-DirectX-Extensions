// ===========================================================================
// MikuDanceStudio effect front end - pass / sampler state translation
// ===========================================================================
// Turns effect state assignments into RHI state.  Accepts the D3D9 names
// MME effects use (AlphaBlendEnable, SrcBlend = SRCALPHA, MinFilter = LINEAR,
// ...) and the D3D10/11 sampler names SM6 effects tend to use
// (Filter = MIN_MAG_MIP_LINEAR, ComparisonFunc = LESS_EQUAL, ...).
// ===========================================================================
#pragma once

#include <string>
#include <vector>

#include "mikudancestudio/effect/fx_document.hpp"
#include "mikudancestudio/rhi/rhi.hpp"

namespace mikudancestudio::effect {

// State that has no RHI pipeline equivalent and is handled by the runtime.
struct FxPassExtras {
    bool alphaTestEnable = false;
    rhi::Compare alphaFunc = rhi::Compare::Always;
    float alphaRef = 0.0f; // 0..1
    bool hasStencilRef = false;
    std::uint32_t stencilRef = 0;
    bool hasBlendFactor = false;
    float blendFactor[4] = {0, 0, 0, 0};
};

// Applies `states` on top of `desc` (which holds the host's current state,
// like the device state an ID3DXEffect pass inherits).  Unknown or
// unsupported states are reported in `warnings` and otherwise ignored.
void ApplyPassStates(const std::vector<FxStateAssignment>& states, rhi::PipelineDesc* desc,
                     FxPassExtras* extras, std::vector<std::string>* warnings);

// Builds a sampler from a sampler_state block.  `textureName` receives the
// parameter named by `Texture = <Name>` ("" when absent).
void BuildSamplerDesc(const std::vector<FxStateAssignment>& states, rhi::SamplerDesc* desc,
                      std::string* textureName, std::vector<std::string>* warnings);

} // namespace mikudancestudio::effect
