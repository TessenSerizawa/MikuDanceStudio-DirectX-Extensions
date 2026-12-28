// ===========================================================================
// MikuDanceStudio effect front end - parsed .fx document
// ===========================================================================
// Not part of the original MikuMikuDance binary.  ParseFx() reads a
// *preprocessed* effect (MME style: global parameters with semantics and
// annotations, sampler_state blocks, technique/pass blocks with state
// assignments and "compile <profile> Func(args)") and produces:
//
//   * cleanSource - plain HLSL without effect-only syntax (annotations,
//     sampler_state initialisers, technique blocks, `shared`), which FXC
//     (SM2-5 profiles) and DXC (SM6 profiles) both accept;
//   * the metadata the effect runtime needs (parameters, techniques, passes,
//     state assignments, function signatures for uniform-argument wrappers).
//
// The parser is pure C++ (no Windows / D3D dependency) so it is unit tested
// on any platform.
// ===========================================================================
#pragma once

#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace mikudancestudio::effect {

struct FxAnnotation {
    std::string type;  // "string", "float", "int", "bool", "float2", ...
    std::string name;
    std::string value; // raw text: string contents without quotes, or the expression
};

struct FxStateAssignment {
    std::string name;  // "AlphaBlendEnable", "MinFilter", "Texture", ...
    std::string index; // "[0]" style index text without brackets ("" when absent)
    std::string value; // raw value text ("TRUE", "SRCALPHA", "<ObjTexture>", ...)
};

enum class FxParameterClass : int {
    Value = 0, // scalar / vector / matrix / struct / array
    Texture,   // texture, texture2D, Texture2D<...>, TextureCube, ...
    Sampler,   // sampler, sampler2D, SamplerState, SamplerComparisonState, ...
    Other,
};

struct FxParameter {
    std::string type;     // as written ("float4x4", "Texture2D<float4>", "sampler2D")
    std::string name;
    std::string arraySuffix; // "[4]" or ""
    std::string semantic;    // upper-cased as written ("WORLDVIEWPROJECTION"), "" if none
    std::string registerHint; // "c5", "s0", "t1", "b0" ("" when absent)
    std::vector<FxAnnotation> annotations;
    std::string initializer;  // raw initializer expression ("" when absent)
    std::vector<float> defaultValue; // numeric literals of the initializer, if simple
    std::vector<FxStateAssignment> samplerStates; // from `= sampler_state { ... }`
    std::string cbuffer;      // enclosing cbuffer name, "" for globals
    FxParameterClass klass = FxParameterClass::Value;
    bool isStatic = false;    // static / const globals are not parameters
    bool isShared = false;    // `shared`: the value lives in the effect pool
};

struct FxShaderCall {
    std::string profile;   // "vs_3_0", "ps_6_0", ...
    std::string function;  // entry function name
    std::vector<std::string> arguments; // uniform arguments as written
    // ConstructGSWithSO(<shader>, "SV_POSITION.xyzw; TEXCOORD0.xy"): the
    // stream-output declaration of stream 0 ("" when the shader has none).
    std::string streamOutput;
    std::vector<std::string> extraStreamOutputs; // buffer slots 1..3
    int rasterizedStream = 0;
    bool present() const { return !function.empty(); }
};

struct FxPass {
    std::string name;
    std::vector<FxAnnotation> annotations;
    std::vector<FxStateAssignment> states; // every assignment except the shaders
    FxShaderCall vertexShader;
    FxShaderCall pixelShader;
    FxShaderCall geometryShader; // gs_4_0+ (SM4 / SM5 / SM6 effects)
    FxShaderCall hullShader;     // hs_5_0+, with domainShader: tessellation
    FxShaderCall domainShader;   // ds_5_0+
    FxShaderCall computeShader;  // cs_5_0+: dispatched at BeginPass (before the pass draws)
};

struct FxTechnique {
    std::string name;
    std::vector<FxAnnotation> annotations;
    std::vector<FxPass> passes;
};

struct FxFunctionParameter {
    std::string text;     // full declaration ("float4 Pos : POSITION", "uniform bool useTex")
    std::string name;
    std::string defaultValue; // "= expr" default, "" when absent
    bool isUniform = false;
};

struct FxFunction {
    std::string returnType; // "VS_OUTPUT", "float4", "void"
    std::string name;
    std::string returnSemantic; // "COLOR0", "SV_Target" ("" when absent)
    std::vector<FxFunctionParameter> parameters;
    std::string attributes; // "[maxvertexcount(3)]" ...
    std::string body;       // "{ ... }" ("" for a prototype)
};

struct FxDocument {
    std::string cleanSource;
    std::vector<FxParameter> parameters;
    std::vector<FxTechnique> techniques;
    std::vector<FxFunction> functions;
    std::vector<std::string> warnings;
    bool hasConstantBuffer = false; // the source declares cbuffer blocks

    const FxParameter* FindParameter(const std::string& name) const;
    const FxFunction* FindFunction(const std::string& name) const;
    // True when any pass compiles with an SM6 profile.
    bool UsesShaderModel6() const;
};

// Parses preprocessed effect source.  Returns false and fills `error`
// (with a 1-based line number) on malformed input.
bool ParseFx(const std::string& preprocessed, FxDocument* document, std::string* error);

// Cheap scan of *raw* (not yet preprocessed) source for "compile xs_6_*",
// used to pick the DXC preprocessor before ParseFx runs.
bool SourceMentionsShaderModel6(const std::string& rawSource);
// Same for "compile xs_4_*" / "xs_5_*" (SM4 / SM5 effects: FXC, DX11 and DX12).
bool SourceMentionsShaderModel4Or5(const std::string& rawSource);

// Builds a wrapper entry point that forwards to `call.function` with the
// uniform arguments bound (MME's `compile vs_3_0 VS(true, false)` idiom).
// Returns the HLSL text to append to cleanSource and the wrapper name in
// `entryPoint`; when no arguments are bound the function itself is the
// entry point and the returned text is empty.
// With `alphaTest` a pixel shader is always wrapped (when its colour output is
// recognised) and passes the alpha of colour 0 to `__mds_alpha_test`, which
// the caller must have declared (kAlphaTestSource).
bool BuildEntryWrapper(const FxDocument& document, const FxShaderCall& call,
                       const std::string& wrapperName, std::string* wrapperSource,
                       std::string* entryPoint, std::string* error, bool alphaTest = false);

// D3D9 alpha test for SM4-SM6 pixel shaders: x = enabled, y = D3DCMPFUNC,
// z = reference (0..1).  Written by the runtime at every draw.
extern const char kAlphaTestVariable[];
extern const char kAlphaTestSource[];

// For SM6 (DXC) sources: rewrites legacy effect type names that DXC does not
// know (`texture`, `texture2D`, `textureCUBE`, `texture3D`) into Texture2D /
// TextureCube / Texture3D.
std::string ModernizeTypeNames(const std::string& source);

} // namespace mikudancestudio::effect
