// ===========================================================================
// MikuDanceStudio D3D9 emulation - D3D9 shader bytecode -> HLSL (SM5)
// ===========================================================================
// Translates vs_1_1 / vs_2_x / vs_3_0 / ps_1_x / ps_2_x / ps_3_0 token streams (what
// D3DX effects and D3DXCompileShader produce) into HLSL that FXC compiles to
// vs_5_0 / ps_5_0.  Pure C++ with no Windows dependency (unit tested on any
// platform).
//
// Conventions shared with the fixed-function emulation (d3d9rhi_ffp.cpp):
//   * constants: one cbuffer at b0, `float4 c[304]` - c0..c255 float,
//     c256..c271 int4 i0..i15 (asint), c272..c275 bool b0..b15 (asuint, 4 per
//     register), c276 = D3D9 half-pixel offset (xy) for vertex outputs,
//     c277 = alpha test (enable, func, ref) applied after pixel shaders,
//     c288..c291 = fog (colour; start, end, density, 1/(end-start); enable,
//     table mode, w-fog, vertex mode; range fog), c292..c297 = user clip
//     planes in clip space (disabled planes are zero);
//   * one canonical interpolant struct (MDS_VARYING) so any translated or
//     emulated vertex shader links with any pixel shader, like D3D9 usage
//     matching;
//   * `def`/`defi`/`defb` constants are returned to the device, which
//     overlays them on the uploaded constants (D3D9 precedence rules).
// ===========================================================================
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace mikudancestudio::d3d9rhi {

constexpr int kConstIntBase = 256;
constexpr int kConstBoolBase = 272;
constexpr int kConstHalfPixel = 276;
constexpr int kConstAlphaTest = 277;
constexpr int kConstFfpBase = 278; // first register used by the FFP emulation
constexpr int kConstFogColor = 288;
constexpr int kConstFogParams = 289; // start, end, density, 1 / (end - start)
constexpr int kConstFogMode = 290;   // enable, D3DRS_FOGTABLEMODE, use w, D3DRS_FOGVERTEXMODE
constexpr int kConstFogRange = 291;  // D3DRS_RANGEFOGENABLE
constexpr int kConstClipPlanes = 292; // 6 registers
constexpr int kConstBumpEnv = 298;    // stages 0..3: BUMPENVMAT00, 01, 10, 11 (ps_1_x)
constexpr int kConstBumpLScale = 302; // stages 0..3 in x..w
constexpr int kConstBumpLOffset = 303;

enum class ShaderKind { Vertex, Pixel };

// D3DDECLUSAGE values
enum DeclUsage : std::uint8_t {
    UsagePosition = 0, UsageBlendWeight, UsageBlendIndices, UsageNormal, UsagePSize,
    UsageTexCoord, UsageTangent, UsageBinormal, UsageTessFactor, UsagePositionT, UsageColor,
    UsageFog, UsageDepth, UsageSample,
};

// How a vertex input arrives from the vertex declaration.
// Missing: the vertex declaration has no element for this input (D3D9 reads
// a default; D3D11/12 would reject the input layout).
enum class InputKind : std::uint8_t { Float = 0, SInt, UInt, Missing };

struct ShaderInput {
    std::uint8_t usage = 0;
    std::uint8_t usageIndex = 0;
    std::uint32_t reg = 0;
};

struct FloatDef {
    std::uint32_t reg;
    float value[4];
};
struct IntDef {
    std::uint32_t reg;
    std::int32_t value[4];
};
struct BoolDef {
    std::uint32_t reg;
    bool value;
};

enum class SamplerType : std::uint8_t { None = 0, Tex2D = 2, Cube = 3, Volume = 4 };

struct TranslatedShader {
    ShaderKind kind = ShaderKind::Vertex;
    int major = 0, minor = 0;
    std::vector<ShaderInput> inputs; // vertex shaders: dcl'd v registers
    SamplerType samplers[16] = {};
    std::vector<FloatDef> floatDefs;
    std::vector<IntDef> intDefs;
    std::vector<BoolDef> boolDefs;
    int colorOutputs = 1; // pixel shaders: number of oC registers written
    bool writesDepth = false;
    std::string body; // everything except the VS input struct (see BuildHlsl)
    std::vector<std::string> warnings;
};

bool TranslateD3D9Shader(const std::uint32_t* tokens, std::size_t tokenCount,
                         TranslatedShader* out, std::string* error);

// Complete HLSL source.  `inputKinds` (vertex shaders) gives the type the
// vertex declaration delivers per input register (missing = Float).
std::string BuildHlsl(const TranslatedShader& shader,
                      const std::vector<InputKind>& inputKinds = {});

// Shared interpolant struct and helpers (also used by the FFP emulation).
const char* VaryingStructHlsl();
// D3D9 fog and user clip planes (needs the `c` constant array declared):
//   float3 mds_fog(float3 colour, float4 svPosition, float vertexFog)
//   void mds_clip(inout MDS_VARYING o)   (call before the half-pixel offset)
const char* FixedFunctionHelpersHlsl();
// Field of MDS_VARYING for a D3D9 usage, "" when it has no slot.
std::string VaryingField(std::uint8_t usage, std::uint8_t usageIndex);
// HLSL semantic for a vertex input of the given usage.
std::string InputSemantic(std::uint8_t usage, std::uint8_t usageIndex);

} // namespace mikudancestudio::d3d9rhi
