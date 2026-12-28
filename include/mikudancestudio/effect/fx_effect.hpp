// ===========================================================================
// MikuDanceStudio effect runtime (ID3DXEffect replacement for DX11 / DX12)
// ===========================================================================
// Loads an .fx effect, compiles every pass and drives it through the RHI:
//
//   * SM2..SM5 profiles (vs_2_0 .. ps_5_0, i.e. existing MME effects) are
//     compiled with FXC to SM5 in backwards-compatibility mode - DX11 and DX12;
//   * SM6 profiles (vs_6_0 .. ps_6_8) are compiled with DXC to DXIL - DX12
//     only, on devices reporting shader model >= the profile.
//   * Passes may add geometry / hull / domain shaders (gs_ / hs_ / ds_ 5_0
//     or 6_x); hull + domain draw MMD's triangles as 3-point patches.
//   * Passes may run a compute shader (cs_5_0 / cs_6_x) when they begin,
//     writing render-target textures through RWTexture2D.
//
// Parameters are addressed by name or semantic like ID3DXEffect, values are
// written at the offsets the compiler chose (reflection), so neither effect
// family needs register(c#) annotations.  Matrices are passed row-major
// (D3DX convention) and transposed for column-major cbuffer packing.
//
// This class is the replacement target for the ID3DXEffect calls inside
// third_party/mmeffect (phase 3 in docs/DX11_DX12_PORTING.md).
// ===========================================================================
#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "mikudancestudio/effect/fx_document.hpp"
#include "mikudancestudio/effect/fx_states.hpp"
#include "mikudancestudio/rhi/rhi.hpp"

namespace mikudancestudio::effect {

struct FxEffectOptions {
    std::vector<rhi::ShaderDefine> defines; // MDS_EFFECT=1 (and MDS_SM6=1) are added
    int hlslVersion = 0;                    // DXC -HV for SM6 passes, 0 = DXC default
};

class FxEffect {
public:
    static std::unique_ptr<FxEffect> LoadFromFile(rhi::Device& device, const std::string& path,
                                                  const FxEffectOptions& options,
                                                  std::string* error);
    static std::unique_ptr<FxEffect> LoadFromMemory(rhi::Device& device, const std::string& source,
                                                    const std::string& sourceName,
                                                    const FxEffectOptions& options,
                                                    std::string* error);
    ~FxEffect();

    const FxDocument& Document() const;
    bool UsesShaderModel6() const;
    // Compiler / state warnings collected while loading.
    const std::vector<std::string>& Warnings() const;

    // ---- parameters (index into Document().parameters, -1 when absent) ----
    int FindParameter(const std::string& name) const;
    int FindParameterBySemantic(const std::string& semantic) const; // case-insensitive
    bool SetFloats(int parameter, const float* values, std::uint32_t count);
    bool SetInts(int parameter, const std::int32_t* values, std::uint32_t count);
    bool SetBool(int parameter, bool value);
    bool SetMatrix(int parameter, const float rowMajor4x4[16]);
    bool SetMatrixArray(int parameter, const float* rowMajor4x4, std::uint32_t count);
    bool SetTexture(int parameter, rhi::Texture* texture);
    bool GetFloats(int parameter, float* values, std::uint32_t count) const;

    // ---- techniques / passes -------------------------------------------------
    std::uint32_t TechniqueCount() const;
    int FindTechnique(const std::string& name) const;
    std::uint32_t PassCount(std::uint32_t technique) const;
    // Vertex inputs (semantic, index) of a pass's vertex shader; system values
    // (SV_VertexID ...) are left out.  Empty without a vertex shader.
    std::vector<std::pair<std::string, std::uint32_t>> PassVertexInputs(std::uint32_t technique,
                                                                       std::uint32_t pass) const;
    // Component type of a vertex input (0 float, 1 uint, 2 int), -1 when the
    // pass's vertex shader does not read it.  The semantic ignores case.
    int PassInputType(std::uint32_t technique, std::uint32_t pass, const char* semantic,
                      std::uint32_t index) const;

    // Whether a pass has a shader of this stage.
    bool PassHasStage(std::uint32_t technique, std::uint32_t pass, rhi::ShaderStage stage) const;

    // Vertex layout of the geometry the next passes draw (D3DVERTEXELEMENT9
    // equivalent).  Pipelines are cached per pass and layout.
    void SetVertexLayout(const std::vector<rhi::VertexElement>& layout);

    // The device's alpha test (D3DRS_ALPHATESTENABLE / ALPHAFUNC / ALPHAREF),
    // inherited by passes that do not set AlphaTestEnable themselves.
    // `reference` is 0..1.  Off until it is called.
    void SetHostAlphaTest(bool enable, rhi::Compare function, float reference);

    // Compute passes (`ComputeShader = compile cs_5_0 CS();`): DispatchPass
    // runs the shader once - call it when the pass begins, before its draws.
    // Outputs are the texture parameters its RWTexture2D declarations name
    // (`< string Texture = "OutMap"; >`).  A pass with only a compute shader
    // draws nothing (ApplyPass returns false with an empty error).
    bool PassHasCompute(std::uint32_t technique, std::uint32_t pass) const;
    std::vector<int> PassComputeOutputs(std::uint32_t technique, std::uint32_t pass) const;
    bool DispatchPass(rhi::Context& context, std::uint32_t technique, std::uint32_t pass,
                      std::string* error, const rhi::HostSlots* host = nullptr);

    // Effect resources: RW declarations without a `Texture` annotation are
    // owned by the effect (RWStructuredBuffer < int Count >, RWByteAddressBuffer
    // < int Size >, RWTexture2D / RWTexture3D < int Width, Height[, Depth];
    // string Format >); any shader reads them through a declaration with
    // `< string Resource = "Name"; >`.  They live as long as the effect.
    //
    // Stream output (GeometryShader = ConstructGSWithSO(..., "decl")) writes
    // the RWByteAddressBuffer named by the pass annotation `string StreamOut`.
    // Call BeginStreamOutput when such a pass begins (its first draw writes
    // from byte 0, later draws append) and bind nullptr with
    // Context::SetStreamOutput when it ends.
    bool PassHasStreamOutput(std::uint32_t technique, std::uint32_t pass) const;
    // What the pass needs of the host's draws: triangle adjacency (triangleadj
    // geometry shader) and the hull shader's InputPatch size (0: none).
    bool PassNeedsAdjacency(std::uint32_t technique, std::uint32_t pass) const;
    std::uint32_t PassPatchPoints(std::uint32_t technique, std::uint32_t pass) const;
    void BeginStreamOutput();

    // Binds pipeline, shaders, constants, textures and samplers of a pass.
    // `hostState` is the state the pass inherits (blend/raster/depth/topology),
    // like the device state under ID3DXEffect::BeginPass.  Call again after
    // changing parameters (CommitChanges).
    bool ApplyPass(rhi::Context& context, std::uint32_t technique, std::uint32_t pass,
                   const rhi::PipelineDesc& hostState, std::string* error);

private:
    struct Impl;
    explicit FxEffect(std::unique_ptr<Impl> impl);
    std::unique_ptr<Impl> impl_;
};

} // namespace mikudancestudio::effect
